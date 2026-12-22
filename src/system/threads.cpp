// Guest threads on host fibers, interrupt entry, and the SDK bindings (DESIGN.txt sections 2 and 3).
//
// The SDK's threads switch by saving a whole register context and loading another (OS_SaveContext, OS_LoadContext, and the IRQ handler's
// own epilogue), which native call stacks cannot follow: each guest thread runs on a host fiber of its own and the switch is a fiber switch.
// One fiber per CPU runs at a time; the registers stay in the CPU's Context, which the SDK's code loads before the switch, so the fiber that
// resumes finds the registers of its thread.
//
// A thread's fiber is parked in one of two places (ParkedThread::Kind):
//   * in_context_load: inside the binding of OS_LoadContext, called by the SDK's thread_switch right after OS_SaveContext. When the thread
//     is loaded again the binding returns to its call site, whose code (knowledge/hints/bindings.tsv) is the epilogue the original reaches
//     when OS_SaveContext returns a second time.
//   * in_irq_return: inside irq_service, where the IRQ handler's epilogue switched to another thread. When it is loaded again the
//     interrupt is over and irq_service returns to the interrupted function.
// A thread that has never run starts on a new fiber at the address the loaded context says.

#include <algorithm>

#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/stop.h"
#include "system/boot.h"
#include "system/machine.h"

namespace ndogs {

namespace {

constexpr u32 kBiosIrqReturn = 0xFFFF0050;  // where the handler returns to: inside the BIOS's address range, never executed
constexpr size_t kThreadStack = 1u << 20;

u32 read32(int cpu, u32 address) {
    u32 v;
    std::memcpy(&v, arena_ptr(cpu == 0 ? Cpu::arm9 : Cpu::arm7, address), 4);
    return v;
}

[[noreturn]] void thread_fault(Machine& m, int cpu, const char* text, u32 pc) {
    StopDetail d;
    d.pc = pc;
    d.value = m.cpu[cpu].running_key;
    d.text = text;
    guest_stop(*m.ctx[cpu], StopReason::ThreadFault, d);
}

struct StartInfo {
    int cpu;
    u32 target;
    u32 exit_target;   // the loaded context's LR: where the thread's function returns to, the SDK's thread exit routine
};

// A thread's first run. The one return that is not a mismatch is the thread's function returning to the address its context was made with (the LR the context loaded:
// the SDK's thread exit routine): that routine runs next and does not come back (it switches away for good). Any other address, or the exit routine returning, stops.
void thread_entry(void* argument) {
    StartInfo* info = static_cast<StartInfo*>(argument);
    const int cpu = info->cpu;
    const u32 target = info->target, exit_target = info->exit_target;
    delete info;
    Machine& m = *machine();
    Context& c = *m.ctx[cpu];
    c.frames = nullptr;   // a new thread has no native frame behind it
    const u32 back = dispatch_call(c, target, 0);
    if (!thread_return_is_exit(back, exit_target)) {
        StopDetail d;
        d.pc = target;
        d.address = back;
        d.extra = exit_target;
        d.text = "a thread's function returned to the address in address, not to its context's exit routine (extra)";
        guest_stop(c, StopReason::ReturnMismatch, d);
    }
    const u32 after = dispatch_call(c, back, 0);
    StopDetail d;
    d.pc = back;
    d.address = after;
    d.text = "the SDK's thread exit routine returned: a thread that ends switches away for good";
    guest_stop(c, StopReason::ReturnMismatch, d);
}

Fiber* new_thread_fiber(Machine& m, int cpu, u32 target) {
    Fiber* f = fiber_create(kThreadStack, thread_entry, new StartInfo{cpu, target, m.ctx[cpu]->r[14]});
    if (!f) thread_fault(m, cpu, "the host could not create a fiber for a new guest thread", target);
    ++m.cpu[cpu].fibers_created;
    return f;
}

// Whether the SDK's thread structure at `thread` says that the thread has ended (knowledge/hints/thread_switch.tsv, state_offset and state_ended).
bool thread_ended(const Machine::ThreadPair& pair, int cpu, u32 thread) { return pair.state_offset && read32(cpu, thread + pair.state_offset) == pair.state_ended; }

// Parks the running thread under `leaving` and runs `next` (a parked thread, or a new one starting at `fresh_target`); returns when something
// loads the leaving thread again, which never happens to a thread that ended.
//
// The resume is checked against what the SDK saved (knowledge/hints/thread_switch.tsv): a thread parked in an OS_LoadContext call must be loaded from a
// context OS_SaveContext made (it resumes at the save routine's return site, in a mode the table lists, in ARM state) and must have called OS_LoadContext
// from the paired call site; a thread parked in an interrupt must be loaded back to the address it was interrupted at, with the same Thumb bit. Anything
// else (a context edited by hand, a longjmp) stops with both addresses.
void switch_thread(Machine& m, int cpu, ParkedThread::Kind kind, u32 leaving, u32 interrupted_pc, u32 next, u32 fresh_target, u32 caller) {
    CpuRun& s = m.cpu[cpu];
    Fiber* self = fiber_current();
    Fiber* target = nullptr;
    const Machine::ThreadPair& pair = m.thread_pair[cpu];
    for (auto it = s.parked.begin(); it != s.parked.end(); ++it)
        if (it->key == next) {
            if (const char* why = thread_resume_fault(pair, it->kind, fresh_target, m.ctx[cpu]->cpsr, it->interrupted_pc)) {
                StopDetail d;
                d.pc = it->interrupted_pc;
                d.address = fresh_target;
                d.extra = it->kind == ParkedThread::Kind::in_irq_return ? it->interrupted_pc : pair.save_resume;
                d.value = m.ctx[cpu]->cpsr;
                d.text = why;
                guest_stop(*m.ctx[cpu], StopReason::ThreadFault, d);
            }
            target = it->fiber;
            s.parked.erase(it);
            break;
        }
    if (leaving && kind == ParkedThread::Kind::in_context_load) {
        if (const char* why = thread_park_fault(pair, caller)) {
            StopDetail d;
            d.pc = caller;
            d.address = caller;
            d.extra = pair.load_return;
            d.value = leaving;
            d.text = why;
            guest_stop(*m.ctx[cpu], StopReason::ThreadFault, d);
        }
    }
    if (leaving)
        for (const ParkedThread& p : s.parked)
            if (p.key == leaving) thread_fault(m, cpu, "a thread is parked twice: the SDK's current-thread record and the contexts disagree", fresh_target);
    // A thread that ended is saved like any other (OS_Rescheduler calls OS_SaveContext without looking at its state), so its state word tells, not a missing save. Its
    // context is never loaded again, and the next thread made in the same structure has the same key: the fiber must not stay parked under it.
    if (leaving && !thread_ended(pair, cpu, leaving)) s.parked.push_back({leaving, self, kind, interrupted_pc});
    else s.graveyard.push_back(self);  // destroyed once nothing runs on it
    if (!target) target = new_thread_fiber(m, cpu, fresh_target);
    s.running_key = next;
    m.ctx[cpu]->thread = next;  // stop reports name the thread
    s.fiber = target;
    ++s.thread_switches;
    ReturnFrame* const frames = m.ctx[cpu]->frames;   // this thread's native frames: the context's head belongs to whichever thread runs
    fiber_switch(target);
    // Resumed: whoever switched to us made this fiber the CPU's running one and left our registers in the context.
    s.fiber = self;
    m.ctx[cpu]->frames = frames;
}

}  // namespace

bool thread_return_is_exit(u32 back, u32 exit_target) { return exit_target != 0 && back == exit_target; }

// What switch_thread checks (see its comment), as plain functions of the saved pair so that the selftests can try each case: null when the resume is right,
// else why it is not. `target` is the address the context load returns to (with the Thumb bit), `cpsr` the loaded context's.
const char* thread_resume_fault(const Machine::ThreadPair& pair, ParkedThread::Kind kind, u32 target, u32 cpsr, u32 interrupted_pc) {
    if (kind == ParkedThread::Kind::in_irq_return)
        return target == interrupted_pc ? nullptr : "a thread interrupted at the address in extra is loaded back to the address in address (with the Thumb bit): the context was changed";
    if (!pair.load_return) return nullptr;
    const u32 mode = cpsr & kModeMask;
    if ((target & 1) || (cpsr & 0x20) || (target & ~1u) != pair.save_resume || !((pair.modes >> (mode & 31)) & 1))
        return "a thread parked in OS_LoadContext is loaded to the address in address, not to where OS_SaveContext's contexts resume (extra), in Thumb state or in a mode (value) the table does not list";
    return nullptr;
}

const char* thread_park_fault(const Machine::ThreadPair& pair, u32 caller) {
    if (!pair.load_return || caller == pair.load_return) return nullptr;
    return "a thread called OS_LoadContext from the address in address, not from the paired call site in extra";
}

// The fiber entry of a CPU's first thread.
void run_cpu_entry(void* argument) {
    const int cpu = static_cast<int>(reinterpret_cast<intptr_t>(argument));
    Machine& m = *machine();
    Context& c = *m.ctx[cpu];
    c.frames = nullptr;
    u32 target = m.entry_point[cpu];
    for (;;) {
        const u32 back = dispatch_call(c, target, 0);
        // The start-up code never returns: the program ended by returning into the BIOS.
        StopDetail d;
        d.pc = target;
        d.address = back;
        d.text = "the CPU's first function returned (to the BIOS?): a guest program does not end";
        guest_stop(c, StopReason::ReturnMismatch, d);
    }
}

// ---- interrupts ------------------------------------------------------------------------------------------------------------------------

void machine_irq_service(Machine& m, Context& c, u32 pc_t) {
    if (!c.pending) return;
    const int cpu = Machine::index_of(c);
    if (c.cpsr & kCpsrI) {
        c.pending = 0;
        return;
    }
    CpuRun& s = m.cpu[cpu];
    ++s.irqs_taken;
    const u32 resume = pc_t & ~1u;
    const bool thumb = (pc_t & 1) != 0;
    const u32 thread_var = m.state_of("thread_current", cpu);
    const u32 thread_before = read32(cpu, thread_var);

    // The BIOS's IRQ entry (GBATEK, BIOS RAM Usage and the exception vectors): IRQ mode, SPSR the interrupted CPSR, LR the return address plus 4,
    // r0-r3, r12 and LR pushed on the IRQ stack, then a jump to the handler the game stored.
    const u32 interrupted = c.flags | c.cpsr | (thumb ? kCpsrT : 0);
    bank_switch(c, kModeIrq);
    c.spsr = interrupted;
    c.cpsr |= kCpsrI;
    c.r[14] = resume + 4;
    u32 sp = c.r[13] - 24;
    {
        u32* frame = reinterpret_cast<u32*>(arena_ptr(cpu == 0 ? Cpu::arm9 : Cpu::arm7, sp));
        frame[0] = c.r[0];
        frame[1] = c.r[1];
        frame[2] = c.r[2];
        frame[3] = c.r[3];
        frame[4] = c.r[12];
        frame[5] = c.r[14];
    }
    c.r[13] = sp;
    c.r[0] = 0x04000000;
    const u32 pointer = cpu == 0 ? (c.cp15.dtcm & 0xFFFFF000u) + m.state_of("irq_handler_pointer", 0) : m.state_of("irq_handler_pointer", 1);
    const u32 handler = read32(cpu, pointer);
    m.irq_recompute(cpu);
    c.r[14] = kBiosIrqReturn;
    // The handler's frame: the guest code called from here comes back to the BIOS's return address, or a listed call inside it unwinds to this frame (cpu/runtime.h unwind_return).
    ReturnFrame frame{c.frames, kBiosIrqReturn};
    c.frames = &frame;
    const u32 back = dispatch_call(c, handler, resume);
    c.frames = frame.outer;
    if ((back & ~1u) != kBiosIrqReturn) stop_return_mismatch(c, back, kBiosIrqReturn, resume);

    // The BIOS's epilogue: LDMFD sp!, {r0-r3, r12, lr}; SUBS pc, lr, #4. The handler may have switched threads by rewriting the frame.
    sp = c.r[13];
    {
        const u32* frame = reinterpret_cast<const u32*>(arena_ptr(cpu == 0 ? Cpu::arm9 : Cpu::arm7, sp));
        c.r[0] = frame[0];
        c.r[1] = frame[1];
        c.r[2] = frame[2];
        c.r[3] = frame[3];
        c.r[12] = frame[4];
        c.r[14] = frame[5];
    }
    c.r[13] = sp + 24;
    const u32 target = exception_return(c, c.r[14] - 4, resume);
    const u32 thread_after = read32(cpu, thread_var);

    if (thread_after == thread_before) {
        if ((target & ~1u) != resume || ((target & 1) != 0) != thumb) {
            StopDetail d;
            d.pc = resume;
            d.address = target;
            d.text = "an interrupt returned somewhere else without the SDK changing its current thread";
            guest_stop(c, StopReason::ThreadFault, d);
        }
        return;
    }
    // The handler's epilogue switched threads: this fiber (the interrupted thread) waits where the interrupt left it.
    switch_thread(m, cpu, ParkedThread::Kind::in_irq_return, thread_before, resume | (thumb ? 1u : 0u), thread_after, target, 0);
}

}  // namespace ndogs

// The generated code declares and calls these at global scope (emit_function.cpp): bind_<function>(Context&, GuestFn translated).
using namespace ndogs;

// ---- the bindings (knowledge/hints/bindings.tsv) --------------------------------------------------------------------------------------------

// OS_SaveContext(context): the translated body saves the context and returns 0; the SDK's second return is the fiber switch below.
static u32 bind_save_context(Context& c, GuestFn translated) {
    Machine* machine_ptr = machine();
    if (!machine_ptr) return translated(c);  // the CPU checks run the translated body alone
    Machine& m = *machine_ptr;
    CpuRun& s = m.cpu[Machine::index_of(c)];
    if (Machine::BindingRow* b = m.binding("thread_context_save", Machine::index_of(c))) ++b->calls, ++b->matched;
    s.saved_key = c.r[0];
    s.have_saved = true;
    s.running_key = c.r[0];
    c.thread = c.r[0];
    return translated(c);
}

// OS_LoadContext(context): the translated body loads the registers and returns the address the context resumes at. The binding switches to
// the fiber of the thread the context belongs to; when this thread is loaded again it returns to the call site.
static u32 bind_load_context(Context& c, GuestFn translated) {
    Machine* machine_ptr = machine();
    if (!machine_ptr) return translated(c);
    Machine& m = *machine_ptr;
    const int cpu = Machine::index_of(c);
    CpuRun& s = m.cpu[cpu];
    if (Machine::BindingRow* b = m.binding("thread_context_load", cpu)) ++b->calls, ++b->matched;
    const u32 caller = c.r[14];
    const u32 next = c.r[0];
    const u32 target = translated(c);
    const u32 leaving = s.have_saved ? s.saved_key : 0;
    s.have_saved = false;
    switch_thread(m, cpu, ParkedThread::Kind::in_context_load, leaving, 0, next, target, caller);
    return caller;
}

// The bindings (bindings.tsv) are called by the translated code: the setup build exports them to the game module (NDOGS_API).
NDOGS_API u32 bind_a9_0207fb00(Context& c, GuestFn translated) { return bind_save_context(c, translated); }
NDOGS_API u32 bind_a9_0207fb4c(Context& c, GuestFn translated) { return bind_load_context(c, translated); }
NDOGS_API u32 bind_a7_037fc3fc(Context& c, GuestFn translated) { return bind_save_context(c, translated); }
NDOGS_API u32 bind_a7_037fc430(Context& c, GuestFn translated) { return bind_load_context(c, translated); }

// FS_StartOverlay(info): the overlay's bytes are in RAM, to be decompressed and initialised. The overlay is resident from here: its static
// initialisers (run inside) call into the overlay region.
// Every load must be image-checked: the check runs in the cache routine's binding below, before the overlay's initialisers; a start that returns without it stops the run.
NDOGS_API u32 bind_a9_020888e0(Context& c, GuestFn translated) {
    Machine* machine_ptr = machine();
    if (!machine_ptr) return translated(c);
    Machine& m = *machine_ptr;
    Machine::BindingRow* row = m.binding("overlay_start", 0);
    if (row) ++row->calls, ++row->matched;
    const u32 info = c.r[0];
    const u32 id = read32(0, info);
    const u32 entry = row ? row->address : 0;
    if (id >= static_cast<u32>(layout::kOverlayCount)) {
        StopDetail d;
        d.pc = entry;
        d.value = id;
        d.text = "FS_StartOverlay was given an overlay id outside 0..29";
        guest_stop(c, StopReason::OverlayMismatch, d);
    }
    m.pending_overlay = static_cast<s32>(id);
    m.pending_overlay_info = info;
    set_resident_overlay(id);
    m.overlay_loads.push_back(id);
    m.overlay_load_frames.push_back(m.frames);
    m.overlay_checked.push_back(0);
    const u32 result = translated(c);
    if (m.pending_overlay >= 0) {
        static std::string keep;
        keep = std::format("overlay {} was started without its image check: the cache routine's binding did not act at the call site named in bindings.tsv", id);
        StopDetail d;
        d.pc = entry;
        d.value = id;
        d.text = keep.c_str();
        guest_stop(c, StopReason::OverlayMismatch, d);
    }
    return result;
}

// The SDK's cache routine (invalidate and clean a range, 21 callers). FS_StartOverlay calls it at 0x0208898c, after decompressing the overlay and
// before running its initialisers, with the overlay's address and size: that call is where the loaded bytes are checked against the extracted image.
// The call site is data (bindings.tsv, `call_site`: the address of the bl): the return address a generated call leaves in LR is the site plus 4.
NDOGS_API u32 bind_a9_0208022c(Context& c, GuestFn translated) {
    Machine* machine_ptr = machine();
    if (!machine_ptr) return translated(c);
    Machine& m = *machine_ptr;
    Machine::BindingRow* row = m.binding("cache_flush_range", 0);
    if (row) {
        ++row->calls;
        if (const u32 site = row->call_site_of(c.r[14]); site && m.pending_overlay >= 0) {
            ++row->matched;
            check_overlay_image(m, c, static_cast<u32>(m.pending_overlay), c.r[0], c.r[1], site);
            m.pending_overlay = -1;
        }
    }
    return translated(c);
}

// cpu_copy32(source, destination, bytes): a word copy. The SDK's cartridge-module code copies 156 bytes out of the ARM9 BIOS ROM at 0xFFFF0020 (the
// logo the BIOS keeps to compare with a GBA cartridge's). The BIOS is never dumped: those 156 bytes are the cartridge header's logo, which GBATEK says is the
// same as the GBA header's. Every other read of the BIOS ROM stops, as any unmapped address does.
NDOGS_API u32 bind_a9_0206cc0c(Context& c, GuestFn translated) {
    Machine* m = machine();
    if (!m) return translated(c);
    Machine::BindingRow* row = m->binding("bios_logo_window", 0);
    if (row) ++row->calls;
    if (!row || c.r[0] < 0xFFFF0000u) return translated(c);
    ++row->matched;
    const u32 base = m->bios_window_base, window = static_cast<u32>(m->bios_window.size());
    const u32 source = c.r[0], destination = c.r[1], size = c.r[2];
    if (source < base || (source & 3) || (size & 3) || static_cast<u64>(source - base) + size > window) {
        StopDetail d;
        d.pc = row->address;
        d.address = source;
        d.width = size;
        d.text = "a read of the ARM9 BIOS ROM outside the logo window named in bindings.tsv: the BIOS is not dumped";
        guest_stop(c, StopReason::UnmappedAccess, d);
    }
    if (size) std::memcpy(arena_ptr(Cpu::arm9, destination), m->bios_window.data() + (source - base), size);
    c.r[0] = source + size;  // the registers the translated loop would leave: both pointers advanced, r12 the end, r2 the last word
    c.r[1] = destination + size;
    c.r[12] = destination + size;
    if (size) std::memcpy(&c.r[2], m->bios_window.data() + (source - base) + size - 4, 4);
    return c.r[14];
}

// OS_SpinWait(cycles): subs r0,r0,#4; bhs; bx lr (bindings.tsv spin_wait). Translated code counts no cycles, so the bare loop took no virtual time, and a caller that
// polls between spins never let the ARM7 or an interrupt change what it polls: the sound library's wait for the ARM7's reply (0x020c593c) spun forever when every
// command buffer was in flight (the Bubble Blower's load, 2026-12-18). The body runs as translated (its r0 and flags), then the CPU waits the loop's time on the
// virtual clock: r0 / 4 + 1 iterations of 4 ARM9 cycles, 2 master cycles each.
NDOGS_API u32 bind_a9_02080c98(Context& c, GuestFn translated) {
    const u64 iterations = static_cast<u64>(c.r[0] / 4) + 1;
    const u32 result = translated(c);
    if (Machine* m = machine()) {
        if (Machine::BindingRow* b = m->binding("spin_wait", 0)) ++b->calls, ++b->matched;
        m->cpu_wait_cycles(0, iterations * 2);
    }
    return result;
}

// The body of PM_SetLCDPower (bindings.tsv lcd_power). It refuses to turn the LCD on, and returns 0, until eight VBlanks have passed since it went off, and the closed-lid loop
// (0x020d5430) asks again at once until it agrees. That loop takes no virtual time by itself, so no VBlank came and it never ended. A refusal therefore waits, as a
// polling loop's back edge does, until something changed; every other call is the translated body alone.
NDOGS_API u32 bind_a9_0200236c(Context& c, GuestFn translated) {
    const u32 result = translated(c);
    Machine* m = machine();
    Machine::BindingRow* row = m ? m->binding("lcd_power", 0) : nullptr;
    if (!row) return result;
    ++row->calls;
    if (c.r[0] == 0) {
        ++row->matched;
        poll_wait(c, static_cast<u32>(PollKind::memory), row->number("waits"), row->address);
    }
    return result;
}

// RTC_GetDateTime (bindings.tsv clock_read). It returns 1, "busy", at once while another clock read is under way, and its callers ask again at once until it returns 0. The game
// starts a read of its own every frame, whose answer the ARM7 brings only when it gets to run, so asking again must let time pass, as a polling loop's back edge does.
NDOGS_API u32 bind_a9_0206da50(Context& c, GuestFn translated) {
    const u32 result = translated(c);
    Machine* m = machine();
    Machine::BindingRow* row = m ? m->binding("clock_read", 0) : nullptr;
    if (!row) return result;
    ++row->calls;
    if (c.r[0] == 1) {
        ++row->matched;
        poll_wait(c, static_cast<u32>(PollKind::memory), row->number("waits"), row->address);
    }
    return result;
}

// The end of each CPU's start-up code: the RAM must now equal the extracted images.
NDOGS_API u32 bind_a9_02000b24(Context& c, GuestFn translated) {
    if (Machine* m = machine()) {
        if (Machine::BindingRow* b = m->binding("startup_done", 0)) ++b->calls;
        check_startup_images(*m, c);
    }
    return translated(c);
}

NDOGS_API u32 bind_a7_037f846c(Context& c, GuestFn translated) {
    if (Machine* m = machine()) {
        if (Machine::BindingRow* b = m->binding("startup_done", 1)) ++b->calls;
        check_startup_images(*m, c);
    }
    return translated(c);
}

