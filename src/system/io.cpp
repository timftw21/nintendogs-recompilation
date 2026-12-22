// The I/O register table and its dispatch (DESIGN.txt section 3).
//
// Every register the game touches either has a handler here or stops the run: the report names the address, width, value, CPU, guest PC
// and thread (stop.cpp), and the register joins the frontier (Machine::frontier) that the tools rank by device. A narrower access to a
// register stops too, unless the register is plain bits (`subword`); a wider one is the hardware's own split into the registers it covers.
// Registers whose behaviour is intentionally ignored are marked `ignored` and recorded with their evidence in knowledge/platform-bindings.tsv.

#include <algorithm>
#ifdef _WIN32
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include "cpu/stop.h"
#include "system/devices.h"
#include "system/video_system.h"
#include "system/hardware_names.h"
#include "system/io.h"
#include "system/machine.h"

namespace ndogs {

const char* io_device_of(int cpu, u32 a) {
    const bool arm7 = cpu == 1;
    if (a >= 0x04800000) return "wireless";
    if (a >= 0x04100000) return a == 0x04100000 ? "ipc" : "card";
    if (a < 0x04000060) return "display";
    if (a < 0x04000064 && !arm7) return "geometry";
    if (a < 0x040000B0) return "display";
    if (a < 0x04000100) return "dma";
    if (a < 0x04000120) return "timers";
    if (a < 0x04000130) return "serial";
    if (a < 0x04000138) return "input";
    if (a < 0x04000140) return "rtc";
    if (a < 0x04000180) return "dma";  // DMA fill registers 0x040000E0 are caught above; the gap up to 0x04000180 is unused
    if (a < 0x04000190) return "ipc";
    if (a < 0x040001A0) return "card";
    if (a < 0x040001B8) return "card";
    if (a < 0x040001C0) return "card";
    if (a < 0x040001C4) return "spi";
    if (a < 0x04000204) return "system";
    if (a < 0x04000208) return "system";
    if (a < 0x04000240) return "interrupts";
    if (a < 0x0400024A) return "memory control";
    if (a < 0x04000280) return "system";
    if (a < 0x040002C0) return "math";
    if (a < 0x04000300) return "system";
    if (a < 0x04000320) return "system";
    if (a < 0x04000400) return arm7 ? "sound" : "geometry";
    if (a < 0x04000520) return arm7 ? "sound" : "geometry";
    if (a < 0x04000700) return "geometry";
    if (a < 0x04001000) return "system";
    if (a < 0x04001070) return "display";
    return "system";
}

namespace {

constexpr u32 mask_of(u32 width) { return width >= 4 ? 0xFFFFFFFFu : (1u << (width * 8)) - 1; }

bool covers(const IoReg& r, int cpu, u32 a) { return (r.cpus & (1u << cpu)) && a >= r.address && a < r.address + r.width; }

}  // namespace

const IoReg* Machine::find_reg(int cpu, u32 a) const {
    if (a - 0x04000000u < kIoFastBytes && !io_fast[cpu].empty()) {
        const u16 i = io_fast[cpu][a - 0x04000000u];
        return i ? &regs[i - 1u] : nullptr;
    }
    // The table is sorted by address; registers of different CPUs may share an address, and widths differ, so look at the neighbours.
    auto it = std::upper_bound(regs.begin(), regs.end(), a, [](u32 v, const IoReg& r) { return v < r.address; });
    for (size_t back = 0; back < 4 && it != regs.begin(); ++back) {
        --it;
        if (covers(*it, cpu, a)) return &*it;
        if (a - it->address > 4) break;
    }
    return nullptr;
}

namespace {

[[noreturn]] void stop_io(Context& c, Machine& m, StopReason reason, u32 address, u32 width, bool write, u32 value, u32 pc, const char* text) {
    (void)m;
    StopDetail d;
    d.pc = pc;
    d.address = address;
    d.width = width;
    d.value = value;
    d.text = text ? text : (write ? "write" : "read");
    guest_stop(c, reason, d);
}

// A register nothing implements: it joins the frontier, then the run stops (or, in a survey run, goes on with a zero and an ignored write).
u32 unimplemented(Context& c, Machine& m, u32 address, u32 width, bool write, u32 value, u32 pc, const char* text, StopReason reason) {
    const int cpu = Machine::index_of(c);
    FrontierEntry f;
    f.cpu = cpu;
    f.address = address;
    f.width = width;
    f.write = write;
    f.value = value;
    f.pc = pc;
    f.thread = c.thread;
    f.what = io_register_label(cpu == 0 ? Cpu::arm9 : Cpu::arm7, address);
    f.device = io_device_of(cpu, address);
    if (text) f.what += std::string(" (") + text + ")";
    m.note_frontier(f);
    if (m.options.survey) return 0;
    stop_io(c, m, reason, address, width, write, value, pc, text);
}

}  // namespace

namespace {

// Remembers the guest instruction an access belongs to, so that a stop a device handler raises names it (a DMA's own accesses keep the instruction that started it).
struct IoSite {
    u32& slot;
    u32 previous;
    IoSite(u32& s, u32 pc) : slot(s), previous(s) {
        if (pc) slot = pc;
    }
    ~IoSite() { slot = previous; }
};

}  // namespace

u32 Machine::io_read(Context& c, u32 address, u32 width, u32 pc) {
    const int cpu = index_of(c);
    const IoSite site(io_pc[cpu], pc);
    const u64 profile_begin = options.profile ? __rdtsc() : 0;
    struct Timed {
        Machine& m;
        u64 begin;
        ~Timed() {
            if (m.options.profile) m.prof.io_ticks += __rdtsc() - begin, ++m.prof.io_calls;
        }
    } timed{*this, profile_begin};
    if (address >= 0x04800000 && address < 0x04810000) {
        u32 v = 0;
        if (wifi_access(*this, cpu, false, address, width, v)) return v;
    }
    u32 value = 0, done = 0;
    while (done < width) {
        const u32 a = address + done;
        const IoReg* r = find_reg(cpu, a);
        if (!r || !r->read) return unimplemented(c, *this, address, width, false, 0, pc, r ? "the register has no read handler" : nullptr, StopReason::UnimplementedIo);
        IoReg& reg = const_cast<IoReg&>(*r);
        ++reg.reads[cpu];
        const u32 offset = a - r->address;
        if (offset == 0 && width - done >= r->width) {
            value |= (r->read(*this, cpu, r->address) & mask_of(r->width)) << (done * 8);
            done += r->width;
        } else {
            if (!r->subword) return unimplemented(c, *this, address, width, false, 0, pc, "a read narrower than the register", StopReason::UnimplementedRegisterBit);
            const u32 whole = r->read(*this, cpu, r->address);
            const u32 n = std::min(width - done, r->width - offset);
            value |= ((whole >> (offset * 8)) & mask_of(n)) << (done * 8);
            done += n;
        }
    }
    return value;
}

void Machine::io_write(Context& c, u32 address, u32 width, u32 value, u32 pc) {
    const int cpu = index_of(c);
    const IoSite site(io_pc[cpu], pc);
    const u64 profile_begin = options.profile ? __rdtsc() : 0;
    struct Timed {
        Machine& m;
        u64 begin;
        ~Timed() {
            if (m.options.profile) m.prof.io_ticks += __rdtsc() - begin, ++m.prof.io_calls;
        }
    } timed{*this, profile_begin};
    if (address >= 0x04800000 && address < 0x04810000) {
        u32 v = value;
        if (wifi_access(*this, cpu, true, address, width, v)) {
            note_change();
            return;
        }
    }
    if (cpu == 1 && address >= 0x04000400 && address < 0x04000520 && snd->log) sound_log_access(*this, address, width, value);
    u32 done = 0;
    note_change();
    while (done < width) {
        const u32 a = address + done;
        const IoReg* r = find_reg(cpu, a);
        if (!r || !r->write) {
            unimplemented(c, *this, address, width, true, value, pc, r ? "the register has no write handler" : nullptr, StopReason::UnimplementedIo);
            return;
        }
        IoReg& reg = const_cast<IoReg&>(*r);
        ++reg.writes[cpu];
        const u32 offset = a - r->address;
        const u32 piece = value >> (done * 8);
        if (offset == 0 && width - done >= r->width) {
            r->write(*this, cpu, r->address, piece & mask_of(r->width));
            done += r->width;
        } else {
            const u32 n = std::min(width - done, r->width - offset);
            if (r->write_partial) {
                r->write_partial(*this, a, static_cast<int>(n), piece & mask_of(n));
                done += n;
                continue;
            }
            if (!r->subword || !r->read) {
                unimplemented(c, *this, address, width, true, value, pc, "a write narrower than the register", StopReason::UnimplementedRegisterBit);
                return;
            }
            const u32 m = mask_of(n) << (offset * 8);
            const u32 merged = ((r->w1c ? 0 : r->read(*this, cpu, r->address)) & ~m) | ((piece << (offset * 8)) & m);
            r->write(*this, cpu, r->address, merged & mask_of(r->width));
            done += n;
        }
    }
}

// The runtime's entry points (cpu/runtime.h): with a machine installed they dispatch to its table, without one they stop, unless the CPU checks set a handler.
static IoHandler* g_io_without_machine = nullptr;
void io_set_handler(IoHandler* handler) { g_io_without_machine = handler; }

u32 io_read(Context& c, u32 address, u32 width, u32 pc) {
    if (Machine* m = machine()) return m->io_read(c, address, width, pc);
    if (g_io_without_machine) return g_io_without_machine->read(address, width);
    io_unhandled(c, address, width, false, 0, pc);
}

void io_write(Context& c, u32 address, u32 width, u32 value, u32 pc) {
    if (Machine* m = machine()) return m->io_write(c, address, width, value, pc);
    if (g_io_without_machine) return g_io_without_machine->write(address, width, value);
    io_unhandled(c, address, width, true, value, pc);
}

// ---- the registers --------------------------------------------------------------------------------------------------------------------

namespace {

constexpr u8 kBoth = 3, kArm9 = 1, kArm7 = 2;

IoReg reg(u32 address, u8 width, u8 cpus, const char* name, const char* device, IoReadFn read, IoWriteFn write, bool subword = false, bool ignored = false) {
    IoReg r;
    r.address = address;
    r.width = width;
    r.cpus = cpus;
    r.name = name;
    r.device = device;
    r.read = read;
    r.write = write;
    r.subword = subword;
    r.ignored = ignored;
    return r;
}

}  // namespace

void register_ipc(std::vector<IoReg>& regs);
void register_dma(std::vector<IoReg>& regs);
void register_timers(std::vector<IoReg>& regs);
void register_math(std::vector<IoReg>& regs);
void register_arm7_devices(std::vector<IoReg>& regs);
void register_card(std::vector<IoReg>& regs);
void register_video(std::vector<IoReg>& regs);
void register_geometry(std::vector<IoReg>& regs);

std::vector<IoReg> make_io_table() {
    std::vector<IoReg> regs;
    register_ipc(regs);
    register_dma(regs);
    register_timers(regs);
    register_math(regs);
    register_arm7_devices(regs);
    register_card(regs);
    register_video(regs);
    register_geometry(regs);
    // ---- interrupt controller: IME, IE, IF on both CPUs (GBATEK, DS Interrupts)
    regs.push_back(reg(0x04000208, 4, kBoth, "IME", "interrupts", [](Machine& m, int c, u32) -> u32 { return m.ime[c]; },
                       [](Machine& m, int c, u32, u32 v) { m.ime[c] = v & 1; m.irq_recompute(c); }, true));
    regs.push_back(reg(0x04000210, 4, kBoth, "IE", "interrupts", [](Machine& m, int c, u32) -> u32 { return m.ie[c]; },
                       [](Machine& m, int c, u32, u32 v) { m.ie[c] = v; m.irq_recompute(c); }, true));
    regs.push_back(reg(0x04000214, 4, kBoth, "IF", "interrupts", [](Machine& m, int c, u32) -> u32 { return m.ifl[c]; },
                       [](Machine& m, int c, u32, u32 v) {
                           m.ifl[c] &= ~v;
                           if (c == 0) geometry_irq_hold(m);  // GBATEK: the geometry FIFO's bit stays set while its condition holds
                           m.irq_recompute(c);
                       },
                       true));
    regs.back().w1c = true;

    // ---- display timing
    regs.push_back(reg(0x04000004, 2, kBoth, "DISPSTAT", "display", [](Machine& m, int c, u32) -> u32 { return m.dispstat_read(c); },
                       [](Machine& m, int c, u32, u32 v) {
                           m.dispstat_enable[c] = static_cast<u16>(v & 0x38);
                           m.vcount_target[c] = static_cast<u16>(((v >> 8) & 0xFF) | ((v & 0x80) << 1));
                       }));
    regs.push_back(reg(0x04000006, 2, kBoth, "VCOUNT", "display", [](Machine& m, int, u32) -> u32 { return m.video_line(); }, [](Machine& m, int c, u32, u32 v) { m.vcount_write(c, v & 0x1FF); }));

    // ---- boot and power flags
    regs.push_back(reg(0x04000300, 1, kBoth, "POSTFLG", "system", [](Machine& m, int c, u32) -> u32 { return m.postflg[c]; },
                       [](Machine& m, int c, u32, u32 v) { m.postflg[c] = static_cast<u16>(v & 3); }, false, true));
    // The byte after POSTFLG: the ARM9 has no register there (it reads 0), the ARM7's is HALTCNT, write only (GBATEK, DS System Control: 4000301h NDS7).
    regs.push_back(reg(0x04000301, 1, kArm9, "POSTFLG+1", "system", [](Machine&, int, u32) -> u32 { return 0; }, nullptr, false, true));
    regs.push_back(reg(0x04000301, 1, kArm7, "HALTCNT", "system", [](Machine&, int, u32) -> u32 { return 0; },
                       [](Machine& m, int, u32, u32 v) {
                           const u32 mode = (v >> 6) & 3;  // 0 nothing, 1 GBA mode, 2 halt, 3 sleep
                           if (mode == 1) {
                               StopDetail d;
                               d.address = 0x04000301;
                               d.width = 1;
                               d.value = v;
                               d.text = "HALTCNT selects GBA mode: not supported";
                               guest_stop(*m.ctx[1], StopReason::UnimplementedRegisterBit, d);
                           }
                           if (mode >= 2 && m.current_cpu == 1) m.cpu_halt(1);  // halt and sleep end when IE & IF is nonzero (GBATEK, BIOS Halt Functions)
                       }));
    regs.push_back(reg(0x04000204, 2, kArm9, "EXMEMCNT", "system", [](Machine& m, int, u32) -> u32 { return m.exmemcnt; },
                       [](Machine& m, int, u32, u32 v) { m.exmemcnt = static_cast<u16>(v); }, false, true));

    // ---- memory control: WRAMCNT, VRAMCNT_A-I (ARM9), WRAMSTAT and VRAMSTAT (ARM7)
    regs.push_back(reg(0x04000247, 1, kArm9, "WRAMCNT", "memory control", [](Machine& m, int, u32) -> u32 { return m.wramcnt; },
                       [](Machine& m, int, u32, u32 v) {
                           m.wramcnt = v & 3;
                           if (const std::string e = m.remap_all(); !e.empty()) m.remap_failed(e);
                       }));
    static const struct { u32 address; int bank; const char* name; } banks[] = {
        {0x04000240, 0, "VRAMCNT_A"}, {0x04000241, 1, "VRAMCNT_B"}, {0x04000242, 2, "VRAMCNT_C"}, {0x04000243, 3, "VRAMCNT_D"}, {0x04000244, 4, "VRAMCNT_E"},
        {0x04000245, 5, "VRAMCNT_F"}, {0x04000246, 6, "VRAMCNT_G"}, {0x04000248, 7, "VRAMCNT_H"}, {0x04000249, 8, "VRAMCNT_I"}};
    for (const auto& b : banks) {
        // Each register is one byte: bits 0-2 MST (bit 2 unused on A and B), bits 3-4 OFS (unused on E, H and I), bit 7 enable.
        static IoReadFn readers[9] = {
            [](Machine& m, int, u32) -> u32 { return m.vramcnt[0]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[1]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[2]; },
            [](Machine& m, int, u32) -> u32 { return m.vramcnt[3]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[4]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[5]; },
            [](Machine& m, int, u32) -> u32 { return m.vramcnt[6]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[7]; }, [](Machine& m, int, u32) -> u32 { return m.vramcnt[8]; }};
        static IoWriteFn writers[9] = {
            [](Machine& m, int, u32, u32 v) { m.set_vramcnt(0, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(1, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(2, v); },
            [](Machine& m, int, u32, u32 v) { m.set_vramcnt(3, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(4, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(5, v); },
            [](Machine& m, int, u32, u32 v) { m.set_vramcnt(6, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(7, v); }, [](Machine& m, int, u32, u32 v) { m.set_vramcnt(8, v); }};
        regs.push_back(reg(b.address, 1, kArm9, b.name, "memory control", readers[b.bank], writers[b.bank]));
    }
    regs.push_back(reg(0x04000240, 1, kArm7, "VRAMSTAT", "memory control", [](Machine& m, int, u32) -> u32 {
                           u32 v = 0;
                           for (int b = 2; b <= 3; ++b)
                               if ((m.vramcnt[b] & 0x80) && (m.vramcnt[b] & 7) == 2) v |= 1u << (b - 2);
                           return v;
                       }, nullptr));
    regs.push_back(reg(0x04000241, 1, kArm7, "WRAMSTAT", "memory control", [](Machine& m, int, u32) -> u32 { return m.wramcnt; }, nullptr));

    std::sort(regs.begin(), regs.end(), [](const IoReg& a, const IoReg& b) { return a.address != b.address ? a.address < b.address : a.cpus < b.cpus; });
    return regs;
}

void Machine::register_devices() {
    regs = make_io_table();
    if (regs.size() >= 0xFFFF) fail("the I/O table has {} registers: io_fast holds 16-bit indices", regs.size());
    // Every access resolves its register: the common block is a table (filled from the search itself, so the answers are the same).
    for (int cpu = 0; cpu < 2; ++cpu) {
        io_fast[cpu].clear();
        std::vector<u16> fast(kIoFastBytes, 0);
        for (u32 off = 0; off < kIoFastBytes; ++off)
            if (const IoReg* r = find_reg(cpu, 0x04000000u + off)) fast[off] = static_cast<u16>(r - regs.data() + 1);
        io_fast[cpu] = std::move(fast);
    }
}

void Machine::set_vramcnt(int bank, u32 value) {
    // Bit 2 of MST is unused on A, B, H and I, OFS on E, H and I: the hardware ignores those bits, so they are kept clear.
    u32 v = value & 0x9F;
    if (bank <= 1 || bank >= 7) v &= ~4u;
    if (bank == 4 || bank == 7 || bank == 8) v &= ~0x18u;
    vramcnt[bank] = static_cast<u8>(v);
    video_log_write(*this, current_cpu < 0 ? 0 : current_cpu, video::kLogVramcnt + static_cast<u32>(bank), 1, v);
    if (const std::string e = remap_all(); !e.empty()) remap_failed(e);
}

void Machine::remap_failed(const std::string& problem) {
    Context& c = *ctx[current_cpu < 0 ? 0 : current_cpu];
    StopDetail d;
    d.pc = 0;
    d.text = problem.c_str();
    static std::string keep;  // the stop report copies the text before the process ends
    keep = problem;
    d.text = keep.c_str();
    guest_stop(c, StopReason::UnimplementedRegisterBit, d);
}

}  // namespace ndogs
