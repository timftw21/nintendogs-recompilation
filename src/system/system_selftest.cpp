// Self tests of the machine (DESIGN.txt section 8): memory views, the firmware's CRCs, the BIOS routines against known answers, the scheduler and
// the guest threads on fibers, and the BIOS's interrupt entry, each on a machine built for the test.

#include <array>
#include <csetjmp>
#include <cstdio>

#include "common/crc.h"
#include "common/selftest.h"
#include "cpu/arena.h"
#include "cpu/dispatch.h"
#include "cpu/runtime.h"
#include "cpu/stop.h"
#include "common/sha256.h"
#include "system/bios.h"
#include "system/boot.h"
#include "recompiler/images.h"
#include "system/firmware.h"
#include "system/hardware_names.h"
#include "system/machine.h"
#include "system/run.h"
#ifdef _WIN32
#include <windows.h>
#endif

// The generated code's bindings are global functions (system/threads.cpp).
ndogs::u32 bind_a9_0207fb00(ndogs::Context& c, ndogs::GuestFn translated);
ndogs::u32 bind_a9_0207fb4c(ndogs::Context& c, ndogs::GuestFn translated);
ndogs::u32 bind_a9_020888e0(ndogs::Context& c, ndogs::GuestFn translated);
ndogs::u32 bind_a9_0208022c(ndogs::Context& c, ndogs::GuestFn translated);
ndogs::u32 bind_a9_0200236c(ndogs::Context& c, ndogs::GuestFn translated);
ndogs::u32 bind_a9_0206da50(ndogs::Context& c, ndogs::GuestFn translated);

namespace ndogs {

namespace {

u32 rd32(Cpu cpu, u32 a) { u32 v; std::memcpy(&v, arena_ptr(cpu, a), 4); return v; }
void wr32(Cpu cpu, u32 a, u32 v) { std::memcpy(arena_ptr(cpu, a), &v, 4); }

// Stores to the ARM7's BIOS under a handler that does what the run's does with them, and asks HostMemory about faults that are not its business.
#ifdef _WIN32
Machine* g_store_machine = nullptr;
int g_store_exceptions = 0;
LONG CALLBACK store_handler(PEXCEPTION_POINTERS info) {
    if (!g_store_machine || !g_store_machine->mem.step_over_ignored_store(info)) return EXCEPTION_CONTINUE_SEARCH;
    ++g_store_exceptions;
    return EXCEPTION_CONTINUE_EXECUTION;
}
bool bios_store_ignored(Machine& m) {
    g_store_machine = &m, g_store_exceptions = 0;
    void* handler = AddVectoredExceptionHandler(1, store_handler);
    *reinterpret_cast<volatile u32*>(arena_ptr(Cpu::arm7, 0)) = 1;
    *reinterpret_cast<volatile u16*>(arena_ptr(Cpu::arm7, 2)) = 3;
    const bool ignored = g_store_exceptions == 4 && rd32(Cpu::arm7, 0) == 0xFFFFFFFF && rd32(Cpu::arm7, 0x1000) == 0xFFFFFFFF;
    RemoveVectoredExceptionHandler(handler);
    g_store_machine = nullptr;
    auto taken = [&](Cpu cpu, u32 address, bool write) {
        EXCEPTION_RECORD record{};
        CONTEXT context{};
        record.ExceptionCode = static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION);
        record.NumberParameters = 2;
        record.ExceptionInformation[0] = write;
        record.ExceptionInformation[1] = reinterpret_cast<ULONG_PTR>(arena_ptr(cpu, address));
        EXCEPTION_POINTERS pointers{&record, &context};
        return m.mem.step_over_ignored_store(&pointers);
    };
    return ignored && !taken(Cpu::arm9, 0, true) && !taken(Cpu::arm7, 0x4000, true) && !taken(Cpu::arm7, 0, false) && !taken(Cpu::arm7, 0x08000000, true);
}
#else
bool bios_store_ignored(Machine&) { return true; }   // no fault handler there yet
#endif

// ---- fake guest code for the thread and interrupt tests -----------------------------------------------------------------------------
int g_trace[16];
int g_trace_n = 0;
void note(int what) { if (g_trace_n < 16) g_trace[g_trace_n++] = what; }

u32 fake_save(Context& c) { c.r[0] = 0; return c.r[14]; }
u32 fake_load_b(Context& c) { c.r[0] = 0xB; c.r[13] = 0x02001000; return 0x02000100; }  // the context of a thread that never ran: it starts at 0x02000100
u32 fake_load_a(Context& c) { c.cpsr = kModeSys; c.r[0] = 1; c.r[13] = 0x02002000; return 0x02000010; }  // a context OS_SaveContext made: it resumes at the save routine's return site
u32 fake_load_a_interrupted(Context& c) { c.cpsr = kModeSys; c.r[0] = 1; c.r[13] = 0x02002000; return 0x02000020; }  // a context the IRQ epilogue made: it resumes where thread A was interrupted

u32 thread_b(Context& c) {
    note(2);
    c.r[0] = 0xB000;
    c.r[14] = 0x02000130;
    bind_a9_0207fb00(c, fake_save);  // B saves itself ...
    c.r[0] = 0xA000;
    c.r[14] = 0x02000020;                // (the call site the pair names)
    bind_a9_0207fb4c(c, fake_load_a);  // ... and loads A's context: A continues, B stays parked
    note(99);                         // never reached
    return 0;
}

u32 thread_a(Context& c) {
    c.r[0] = 0xA000;
    c.r[14] = 0x02000010;
    bind_a9_0207fb00(c, fake_save);
    note(1);
    c.r[0] = 0xB000;
    c.r[14] = 0x02000020;
    const u32 back = bind_a9_0207fb4c(c, fake_load_b);  // switches to B; returns here, to the call site, when A is loaded again
    note(back == 0x02000020 ? 3 : 98);
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

u32 irq_handler(Context& c) {
    note(10);
    c.r[1] = 0x1111;  // the handler is free to use r0-r3 and r12
    c.r[12] = 0x1212;
    machine()->ifl[0] &= ~irq::VBlank;  // acknowledges the interrupt as the SDK's dispatcher does (a write to IF)
    return c.r[14];
}

u32 irq_thread(Context& c) {
    c.r[0] = 0xAAAA0000;
    c.r[1] = 0xBBBB0000;
    c.r[2] = 0xCCCC0000;
    c.r[3] = 0xDDDD0000;
    c.r[12] = 0xEEEE0000;
    c.r[14] = 0x02000555;
    c.r[4] = 0x44444444;
    c.flags = kFlagZ | kFlagC;
    machine()->raise(0, irq::VBlank);
    note(c.pending ? 20 : 21);
    irq_service(c, 0x02000200);
    note(c.r[0] == 0xAAAA0000 && c.r[1] == 0xBBBB0000 && c.r[2] == 0xCCCC0000 && c.r[3] == 0xDDDD0000 && c.r[12] == 0xEEEE0000 && c.r[14] == 0x02000555 && c.r[4] == 0x44444444 ? 22 : 97);
    note((c.cpsr & kModeMask) == kModeSys && (c.cpsr & kCpsrI) == 0 && c.flags == (kFlagZ | kFlagC) ? 23 : 96);
    note(c.pending == 0 ? 24 : 95);
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

// An interrupt whose handler switches threads, as the SDK's IRQ epilogue does: it changes the SDK's current-thread record and rewrites the saved
// frame and SPSR so that the BIOS's exit "returns" into thread B (0x02000100) instead of the interrupted thread A.
u32 irq_switch_handler(Context& c) {
    note(10);
    std::memcpy(arena_ptr(Cpu::arm9, 0x02000300), &(const u32&)0xB000, 4);
    u32* frame = reinterpret_cast<u32*>(arena_ptr(Cpu::arm9, c.r[13]));
    frame[0] = 0xB0;
    frame[5] = 0x02000104;  // B's resume address + 4: the exit's SUBS PC, LR, #4
    c.spsr = kModeSys;
    machine()->ifl[0] &= ~irq::VBlank;
    return c.r[14];
}

u32 irq_switch_thread_b(Context& c) {
    note(30);
    c.r[0] = 0xA000;  // loads A's context: A is parked inside its interrupt, which now ends
    c.r[14] = 0x02000020;
    bind_a9_0207fb4c(c, fake_load_a_interrupted);
    note(99);
    return 0;
}

u32 irq_switch_thread_a(Context& c) {
    c.r[14] = 0x02000555;
    c.flags = kFlagN;
    machine()->raise(0, irq::VBlank);
    irq_service(c, 0x02000020);
    note(40);
    note(c.r[14] == 0x02000555 || c.r[0] == 1 ? 41 : 94);  // A continues with the registers its context load put in the CPU
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

// A thread that ends, as the SDK's OS_ExitThread ends one: the state word in its structure says so, and the scheduler then saves its context all the same and loads another.
constexpr u32 kThreadA = 0x02003000, kThreadB = 0x02003800;   // the thread structures: main RAM, the state word at + 0x64
constexpr u32 kStateOffset = 0x64, kStateReady = 1, kStateEnded = 2;
u32 g_state_b_leaves = kStateEnded;   // what thread B's state word holds when it switches away

u32 ending_thread_b(Context& c) {
    note(2);
    wr32(Cpu::arm9, kThreadB + kStateOffset, g_state_b_leaves);
    c.r[0] = kThreadB;
    c.r[14] = 0x02000130;
    bind_a9_0207fb00(c, fake_save);
    c.r[0] = kThreadA;
    c.r[14] = 0x02000020;
    bind_a9_0207fb4c(c, fake_load_a);
    note(99);  // never reached: nothing loads this context again
    return 0;
}

// Makes thread B in the same structure and runs it: true when B ran and thread A came back, false when the switch stopped the run.
bool run_thread_b(Context& c) {
    wr32(Cpu::arm9, kThreadB + kStateOffset, kStateReady);
    c.r[0] = kThreadA;
    c.r[14] = 0x02000010;
    bind_a9_0207fb00(c, fake_save);
    std::jmp_buf escape;
    if (setjmp(escape) != 0) {
        stop_set_escape(nullptr);
        return false;
    }
    stop_set_escape(&escape);  // the stop this looks for is raised on this fiber, before the switch
    c.r[0] = kThreadB;
    c.r[14] = 0x02000020;
    bind_a9_0207fb4c(c, fake_load_b);
    stop_set_escape(nullptr);
    return true;
}

u32 reusing_thread_a(Context& c) {
    const CpuRun& s = machine()->cpu[0];
    g_state_b_leaves = kStateEnded;
    note(run_thread_b(c) && s.parked.empty() ? 3 : 98);
    note(run_thread_b(c) && s.parked.empty() ? 4 : 97);
    g_state_b_leaves = kStateReady;  // B switches away without ending: it stays parked, and a context that starts it afresh is a fault as before
    note(run_thread_b(c) && s.parked.size() == 1 ? 5 : 96);
    note(!run_thread_b(c) && stop_info().reason == StopReason::ThreadFault ? 6 : 95);
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

// The closed-lid loop's wait for the LCD (0x020d55e0): ask again at once until the power routine agrees. This one agrees when virtual time has moved, the real one eight VBlanks on.
u32 fake_lcd_power(Context& c) {
    c.r[0] = machine()->now != 0;
    return c.r[14];
}
u32 lcd_loop(Context& c) {
    int asks = 0;
    do bind_a9_0200236c(c, fake_lcd_power);
    while (!c.r[0] && ++asks < 100);
    note(c.r[0] ? 50 : 93);
    const u64 now = machine()->now, polls = machine()->cpu[0].polls;
    bind_a9_0200236c(c, fake_lcd_power);
    note(machine()->now == now && machine()->cpu[0].polls == polls ? 51 : 92);
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

// A clock read while another is under way (0x020071c0): ask again at once while the answer is "busy" (1). The other read ends when virtual time has moved. Any other answer, an error
// or a success, takes no time.
u32 g_clock_answer = 0;
u32 fake_clock_read(Context& c) {
    c.r[0] = machine()->now ? g_clock_answer : 1;
    return c.r[14];
}
u32 clock_loop(Context& c) {
    int asks = 0;
    do bind_a9_0206da50(c, fake_clock_read);
    while (c.r[0] == 1 && ++asks < 100);
    note(c.r[0] == 0 ? 60 : 91);
    const u64 now = machine()->now, polls = machine()->cpu[0].polls;
    for (g_clock_answer = 0; g_clock_answer <= 3; g_clock_answer += 3) bind_a9_0206da50(c, fake_clock_read);
    note(machine()->now == now && machine()->cpu[0].polls == polls ? 61 : 90);
    machine()->request_stop();
    machine()->cpu_yield(0, Wait::halt);
    return 0;
}

// Two CPUs in polling loops that each write a register a turn, so that each keeps waking the other; CPU 0 ends the run after 2,000 turns.
bool g_arm7_polls = false;
void polling_cpu(void* argument) {
    const int cpu = static_cast<int>(reinterpret_cast<intptr_t>(argument));
    Machine& m = *machine();
    for (int turn = 0;; ++turn) {
        if (cpu == 1 && !g_arm7_polls) {
            m.cpu_halt(1);
            continue;
        }
        if (cpu == 0 && turn == 2000) m.request_stop();
        m.note_change();
        m.cpu_yield(cpu, Wait::poll);
    }
}

// The ARM7's backup wait (0x03803424): WaitByLoop with r0 = 0 a turn. Then one wait of the length GBATEK gives for 1 ms.
u64 g_short_waits = 0, g_long_wait = 0;
void waiting_cpu(void* argument) {
    const int cpu = static_cast<int>(reinterpret_cast<intptr_t>(argument));
    Machine& m = *machine();
    Context& c = *m.ctx[1];
    auto wait = [&](u32 r0) {
        c.r[0] = r0;
        const u64 from = m.now;
        bios_swi(m, c, 0x03, 0x03, 0x03803d98);
        return m.now - from;
    };
    if (cpu == 1) {
        g_short_waits = 0;
        for (int i = 0; i < 1000; ++i) g_short_waits += wait(0);
        g_long_wait = wait(0x20BA);
        m.request_stop();
    }
    for (;;) m.cpu_halt(cpu);
}

struct FakeGame {
    DispatchEntry arm9[3];
    GuestTables tables{};
    explicit FakeGame(GuestFn entry) {
        arm9[0] = {0x02000000, entry};
        arm9[1] = {0x02000100, thread_b};
        arm9[2] = {0x02000200, irq_handler};
        tables.arm9 = {arm9, 3};
        tables.arm7 = {nullptr, 0};
        for (DispatchTable& o : tables.overlays) o = {nullptr, 0};
        tables.images = nullptr;
        tables.image_count = 0;
        tables.overlay_base = 0x0215A0C0;
        tables.overlay_end = 0x0215A0C0;
    }
};

// A machine with the fake game installed and the CPU 0 fiber ready to run `entry`.
struct TestMachine {
    Machine m;
    FakeGame game;
    TestMachine(GuestFn entry) : m(MachineOptions{}), game(entry) {
        machine_install(&m);
        tables_install(&game.tables);
        m.state["thread_current.arm9"] = 0x02000300;
        m.state["thread_current.arm7"] = 0x02000304;
        m.state["irq_handler_pointer.arm9"] = 0x3ffc;
        m.state["irq_handler_pointer.arm7"] = 0x0380fffc;
        m.entry_point[0] = 0x02000000;
        m.thread_pair[0] = {0x02000020, 0x02000010, 1u << kModeSys};  // the pair of knowledge/hints/thread_switch.tsv, for the fake code
        m.root = fiber_init();
        m.cpu[0].fiber = fiber_create(1u << 18, run_cpu_entry, nullptr);
        m.cpu[0].started = true;
        g_trace_n = 0;
    }
    ~TestMachine() {
        tables_install(nullptr);
        machine_install(nullptr);
    }
};

}  // namespace

void system_selftests(const CheckFn& check) {
    device_selftests(check);
    ui_selftests(check);
    spu_selftests(check);
    // ---- the CRC-16 the firmware, the header and GetCRC16 share
    {
        const std::string text = "123456789";
        const auto bytes = std::span(reinterpret_cast<const u8*>(text.data()), text.size());
        check("GetCRC16 with the initial value 0xFFFF of 123456789 (the DS CRC-16)", bios_crc16(0xFFFF, bytes) == 0x4B37 && bios_crc16(0xFFFF, bytes) == crc16(bytes));
        check("GetCRC16 with the initial value 0 of 123456789 (CRC-16/ARC, the wireless calibration's)", bios_crc16(0, bytes) == 0xBB3D);
    }
    // ---- the synthesised firmware
    {
        Firmware fw = synthesise_firmware(OwnerProfile{});
        check("the synthesised firmware has valid CRC-16s on the calibration block and both user settings, the second newer", check_firmware(fw).empty());
        Firmware bad = fw;
        bad.image[kUserSettingsOffset[1] + 3] ^= 1;  // the birthday month: the CRC no longer holds
        Firmware bad2 = fw;
        bad2.image[0x40] ^= 1;  // the RF chip type inside the calibration CRC
        // The clock's record (68h, 8 bytes): what the game compares, as a number, with the one it stored.
        auto moved = [](s64 seconds) {
            OwnerProfile p;
            p.rtc_offset_seconds = seconds;
            const Firmware f = synthesise_firmware(p);
            return check_firmware(f).empty() ? load<u64>(&f.ram_copy[0x68]) : 0;
        };
        check("the firmware records how far the clock was moved, forward or back and past 32 bits, counting from FFFFFFFF00000000h (never moved)",
              moved(0) == 0xFFFFFFFF'00000000 && moved(86400) - moved(0) == 86400 && moved(0) - moved(-3600) == 3600 && moved(3'000'000'000) - moved(-3'000'000'000) == 6'000'000'000);
        check("a changed byte in the user settings or the calibration breaks the firmware check", !check_firmware(bad).empty() && !check_firmware(bad2).empty());
        const u8* s = &fw.image[kUserSettingsOffset[1]];
        check("the user settings hold the profile: version 5, colour, birthday, nickname and the language", s[0] == 5 && s[3] == 1 && s[4] == 1 && s[6] == 'P' && s[0x1A] == 6 && s[0x64] == 1);
        const TouchCalibration t = kTouchCalibration;
        // The linear map the calibration describes, with the fixed-point floor the SDK's conversion uses: x = floor((adc - adc1) * (scr2 - scr1) / (adc2 - adc1)) + scr1.
        // Every one of the 16 ADC readings of a pixel gives that pixel (touch --sweep, a later step, proves it through the game's own function).
        auto floor_div = [](int a, int b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); };
        bool exact = true;
        for (int px = 0; px < 256 && exact; ++px)
            for (int k = 0; k < 16; ++k) {
                const int adc = px * 16 + k;
                exact = exact && (floor_div((adc - t.adc_x1) * (t.screen_x2 - t.screen_x1), t.adc_x2 - t.adc_x1) + t.screen_x1 == px);
            }
        for (int py = 0; py < 192 && exact; ++py)
            for (int k = 0; k < 16; ++k) {
                const int adc = py * 16 + k;
                exact = exact && (floor_div((adc - t.adc_y1) * (t.screen_y2 - t.screen_y1), t.adc_y2 - t.adc_y1) + t.screen_y1 == py);
            }
        check("the touch calibration maps 16 readings to each of the 256x192 pixels exactly", exact);
    }
    // ---- BIOS routines: tables
    {
        // Each table is a rule; its output has the checksum of the table in DeSmuME's HLE BIOS (desmume/src/bios.cpp at commit 859d47e7ff99, read only to compare).
        auto sha = [](const std::string& bytes) { return hex(Sha256::of(std::span(reinterpret_cast<const u8*>(bytes.data()), bytes.size()))); };
        check("GetSineTable (64 entries) matches the reference's table entry for entry (SHA-256 65863c6a...e4174)", sha(bios_table_bytes(0)) == "65863c6a6a7b00ecddeaa59dd64ec8ca2a1b00dbd5de8960f67a6fa0963e4174");
        check("GetPitchTable (768 entries) matches the reference's table entry for entry (SHA-256 bd676680...03d1)", sha(bios_table_bytes(1)) == "bd67668046ba94660ddab52db7deb49a79e4090b1de23c6d5f804ddf86cd03d1");
        check("GetVolumeTable (724 entries) matches the reference's table entry for entry (SHA-256 23f9a473...4660)", sha(bios_table_bytes(2)) == "23f9a4739634a8efaf331affbd056dc0584e315fa26d31541a107529b3224660");
        check("the tables' ends are GBATEK's: sine 0..0x7FF5, pitch 0..0xFF8A, volume 0..0x7F", bios_sine_entry(0) == 0 && bios_sine_entry(63) == 0x7FF5 && bios_pitch_entry(0) == 0 && bios_pitch_entry(0x2FF) == 0xFF8A && bios_volume_entry(0) == 0 && bios_volume_entry(0x2D3) == 0x7F);
    }
    // ---- the memory views
    {
        Machine m{MachineOptions{}};
        machine_install(&m);
        wr32(Cpu::arm9, 0x02000100, 0x11223344);
        check("main RAM is one 4 MiB memory mirrored through 0x02FFFFFF on both CPUs", rd32(Cpu::arm9, 0x02400100) == 0x11223344 && rd32(Cpu::arm9, 0x02C00100) == 0x11223344 && rd32(Cpu::arm7, 0x02800100) == 0x11223344);
        m.wramcnt = 3;
        check("WRAMCNT 3: the ARM7 owns the shared WRAM, mirrored every 32 KiB", m.remap_all().empty());
        check("the ARM7's BIOS reads FFh for code outside it (GBATEK, DS Memory Control - BIOS)", rd32(Cpu::arm7, 0) == 0xFFFFFFFF && rd32(Cpu::arm7, 0x3FFC) == 0xFFFFFFFF);
        check("a store to the ARM7's BIOS does nothing and the run goes on; a store through a null pointer by the ARM9, or by the ARM7 past its BIOS, is still a fault", bios_store_ignored(m));
        wr32(Cpu::arm7, 0x037F8010, 0xA5A5A5A5);
        check("the ARM7's WRAM mirror at 0x037F8000 is the shared 32 KiB and 0x03800000 is its own 64 KiB", rd32(Cpu::arm7, 0x03000010) == 0xA5A5A5A5 && rd32(Cpu::arm7, 0x03008010) == 0xA5A5A5A5);
        wr32(Cpu::arm7, 0x037FFFFC, 1);
        wr32(Cpu::arm7, 0x03800000, 2);
        wr32(Cpu::arm7, 0x03810000, 3);
        check("the ARM7's two WRAMs are contiguous across 0x03800000 and its 64 KiB repeats", rd32(Cpu::arm7, 0x037FFFFC) == 1 && rd32(Cpu::arm7, 0x03800000) == 3 && rd32(Cpu::arm7, 0x03820000) == 3);
        m.wramcnt = 1;  // ARM9 the second 16K, ARM7 the first
        check("WRAMCNT 1 remaps", m.remap_all().empty());
        wr32(Cpu::arm7, 0x03000020, 0x0000A001);
        wr32(Cpu::arm9, 0x03000020, 0x0000B002);
        check("WRAMCNT 1: the halves are separate and each is mirrored every 16 KiB", rd32(Cpu::arm7, 0x03004020) == 0x0000A001 && rd32(Cpu::arm9, 0x03004020) == 0x0000B002 && rd32(Cpu::arm9, 0x03FFC020) == 0x0000B002);
        m.wramcnt = 2;  // the halves swap owners
        m.remap_all();
        check("WRAMCNT 2: the first 16 KiB, the ARM7's before, now show on the ARM9", rd32(Cpu::arm9, 0x03000020) == 0x0000A001 && rd32(Cpu::arm7, 0x03000020) == 0x0000B002);
        // ITCM and DTCM from CP15
        m.ctx[0]->cp15.control = 0x00052078;
        m.ctx[0]->cp15.itcm = 0x20;
        m.ctx[0]->cp15.dtcm = 0x027C000A;
        check("CP15 places ITCM (32 KiB mirrored across 32 MiB) and DTCM (16 KiB at 0x027C0000)", m.remap_arm9().empty());
        wr32(Cpu::arm9, 0x00000040, 0x77777777);
        wr32(Cpu::arm9, 0x027C0004, 0x88888888);
        check("ITCM repeats every 32 KiB up to 0x01FFFFFF", rd32(Cpu::arm9, 0x01FF8040) == 0x77777777 && rd32(Cpu::arm9, 0x00008040) == 0x77777777);
        check("DTCM replaces main RAM where it sits", rd32(Cpu::arm9, 0x027C0004) == 0x88888888 && rd32(Cpu::arm7, 0x027C0004) != 0x88888888);
        m.ctx[0]->cp15.control = 0x00000078;  // both disabled
        m.remap_arm9();
        check("with the TCMs disabled the addresses show main RAM again", rd32(Cpu::arm9, 0x027C0004) == rd32(Cpu::arm7, 0x027C0004));
        // VRAM banks
        m.vramcnt[0] = 0x81;  // A: BG-A, offset 0
        m.vramcnt[2] = 0x82;  // C: ARM7 work RAM
        check("VRAMCNT: bank A as BG VRAM of engine A and C as ARM7 work RAM map", m.remap_all().empty());
        wr32(Cpu::arm9, 0x06000040, 0xC0DEC0DE);
        check("bank A shows at 0x06000000 and repeats every 512 KiB", rd32(Cpu::arm9, 0x06080040) == 0xC0DEC0DE && rd32(Cpu::arm9, 0x06180040) == 0xC0DEC0DE);
        wr32(Cpu::arm7, 0x06000080, 0xFEEDFEED);
        check("bank C with MST 2 shows on the ARM7 at 0x06000000, repeating every 256 KiB", rd32(Cpu::arm7, 0x06040080) == 0xFEEDFEED);
        m.vramcnt[1] = 0x81;  // B on top of A
        // The game sets the banks one register at a time and passes through states like this: the map is made, and the overlapped addresses stay unmapped, named by
        // vram_conflict, until a later write resolves it (an access to them stops with that text).
        check("two banks mapped over the same addresses are not combined: the overlap is recorded and left unmapped", m.remap_all().empty() && !m.vram_conflict.empty());
        m.vramcnt[1] = 0;
        m.remap_all();
        check("the conflict is gone once the second bank is unmapped, and bank A is whole again", m.vram_conflict.empty() && rd32(Cpu::arm9, 0x06000040) == 0xC0DEC0DE);
        check("an empty GBA slot reads 0xFF", *arena_ptr(Cpu::arm9, 0x080000B2) == 0xFF);
        machine_install(nullptr);
    }
    // ---- the SWIs on a machine: CpuSet, GetCRC16 and the sound tables on the ARM7, and the overlay check
    {
        Machine m{MachineOptions{}};
        machine_install(&m);
        Context& c7 = *m.ctx[1];
        const u32 base = 0x02001000;
        u8* ram = arena_ptr(Cpu::arm7, base);
        for (int i = 0; i < 64; ++i) ram[i] = static_cast<u8>(i + 1);
        auto swi = [&](u32 number, u32 r0, u32 r1, u32 r2) {
            c7.r[0] = r0, c7.r[1] = r1, c7.r[2] = r2;
            bios_swi(m, c7, number, number << 16, 0x037F8000);
        };
        swi(0x0B, base, base + 0x100, 0x04000004);  // CpuSet: copy four words
        check("CpuSet copies words (control: count 4, 32-bit, copy)", std::memcmp(ram, ram + 0x100, 16) == 0 && ram[0x100] == 1 && ram[0x10F] == 16);
        swi(0x0B, base + 8, base + 0x200, 0x01000000 | 5);  // fill with the halfword at src, 5 halfwords
        u16 filled[5];
        std::memcpy(filled, ram + 0x200, 10);
        check("CpuSet fills halfwords (control: count 5, 16-bit, fill)", filled[0] == 0x0A09 && filled[4] == 0x0A09 && ram[0x20A] == 0);
        swi(0x0B, base, base + 0x300, 0x05000000 | 3);  // 32-bit fill with the word at src, 3 words
        u32 words[3];
        std::memcpy(words, ram + 0x300, 12);
        check("CpuSet fills words (control: count 3, 32-bit, fill)", words[0] == 0x04030201 && words[2] == 0x04030201 && ram[0x30C] == 0);
        std::memset(ram + 0x400, 0xEE, 8);
        swi(0x0B, 0x100, base + 0x400, 2);  // a source in the ARM7's BIOS area: ignored (GBATEK)
        check("the ARM7's CpuSet ignores a source in the BIOS area", ram[0x400] == 0xEE && ram[0x407] == 0xEE);
        const char text[] = "123456789";
        std::memcpy(ram + 0x500, text, 10);
        swi(0x0E, 0xFFFF, base + 0x500, 8);  // CRC of the first 8 bytes
        const u32 crc = c7.r[0];
        std::vector<u8> eight(text, text + 8);
        check("GetCRC16 returns the CRC in r0 and the last halfword in r3", crc == bios_crc16(0xFFFF, eight) && c7.r[3] == (static_cast<u32>('8') << 8 | '7'));
        swi(0x1A, 63, 0, 0);
        const u32 sine = c7.r[0];
        swi(0x1B, 0x2FF, 0, 0);
        const u32 pitch = c7.r[0];
        swi(0x1C, 0x2D3, 0, 0);
        check("GetSineTable, GetPitchTable and GetVolumeTable return their table entries in r0", sine == 0x7FF5 && pitch == 0xFF8A && c7.r[0] == 0x7F);
        // `svc 0x123456` (the C library's console and exit) is a semihosting call, not function 12h of the BIOS.
        {
            Context& c9 = *m.ctx[0];
            c9.r[0] = 3, c9.r[1] = base, c9.r[3] = base;
            std::jmp_buf escape;
            stop_set_escape(&escape);
            bool stopped = false;
            if (setjmp(escape) == 0) bios_swi(m, c9, 0x12, kSemihosting, 0x02063748);
            else stopped = true;
            stop_set_escape(nullptr);
            check("a semihosting call stops the run and names its operation", stopped && stop_info().reason == StopReason::UnboundSwi && stop_info().detail.value == kSemihosting && stop_info().text.find("0x03 SYS_WRITEC") != std::string::npos);
            check("the reports name it as one: SVC 0x123456 is not SWI 12h, any other comment is the BIOS function", swi_name(Cpu::arm9, swi_called(0x12, 0x123456)) == "semihosting" && swi_called(0x12, 0x120000) == 0x12 && swi_called(0x0B, 0x0B) == 0x0B);
        }
        // The overlay check: an image of 16 bytes at the overlay base; the RAM matches, then one byte differs.
        ImageSet set;
        Image im;
        im.cpu = Cpu::arm9;
        im.name = "overlay_03";
        im.kind = "overlay";
        im.base = 0x0215A0C0;
        im.size = 16;
        im.overlay = 3;
        for (u32 i = 0; i < 16; ++i) im.bytes.push_back(static_cast<u8>(0x40 + i));
        set.images.push_back(im);
        m.images = &set;
        u8* overlay_ram = arena_ptr(Cpu::arm9, 0x0215A0C0);
        std::memcpy(overlay_ram, im.bytes.data(), 16);
        check_overlay_image(m, *m.ctx[0], 3, 0x0215A0C0, 16, 0x0208898c);
        check("the overlay check passes when the loaded bytes equal the extracted overlay", m.checks.size() == 1 && m.checks[0].ok && m.checks[0].bytes == 16);
        overlay_ram[9] ^= 0xFF;
        std::jmp_buf escape;
        stop_set_escape(&escape);
        bool stopped = false;
        if (setjmp(escape) == 0) check_overlay_image(m, *m.ctx[0], 3, 0x0215A0C0, 16, 0x0208898c);
        else stopped = true;
        stop_set_escape(nullptr);
        check("the overlay check stops with the offset of the first differing byte when the bytes differ", stopped && stop_info().reason == StopReason::OverlayMismatch && !m.checks.back().ok && m.checks.back().detail.find("0x9") != std::string::npos);
        // The binding of the cache routine acts for the call site in its data row: the return address a generated call leaves is the site plus 4 (the bl at
        // 0x02088994 in the real game leaves 0x02088998: `inspect arm9 0x0208898c` and the generated `r14 = 0x2088998u`), and it does not act for the bl's own address.
        overlay_ram[9] ^= 0xFF;  // the bytes are right again
        Machine::BindingRow row;
        row.cpu = 0, row.address = 0x0208022c, row.kind = "wrap", row.name = "cache_flush_range", row.data["call_site"] = "0x02088994:arm";
        m.bindings.push_back(row);
        Machine::BindingRow start;
        start.cpu = 0, start.address = 0x020888e0, start.kind = "wrap", start.name = "overlay_start";
        m.bindings.push_back(start);
        check("a generated call's return address is the call site plus 4 (ARM) and plus 5 for a Thumb site", m.bindings[0].call_return_addresses() == std::vector<u32>{0x02088998});
        m.checks.clear();
        m.pending_overlay = 3;
        m.overlay_loads.assign(1, 3);
        m.overlay_checked.assign(1, 0);
        Context& c = *m.ctx[0];
        c.r[0] = 0x0215A0C0, c.r[1] = 16, c.r[14] = 0x02088994;  // the bl's own address is not a return address
        bind_a9_0208022c(c, [](Context&) -> u32 { return 0; });
        check("the cache binding does not act when LR is the address of the bl itself", m.checks.empty() && m.pending_overlay == 3 && m.bindings[0].calls == 1 && m.bindings[0].matched == 0);
        c.r[0] = 0x0215A0C0, c.r[1] = 16, c.r[14] = m.bindings[0].call_return_addresses()[0];
        bind_a9_0208022c(c, [](Context&) -> u32 { return 0; });
        check("the cache binding checks the overlay when LR is what the generated call leaves, counts the match and marks the load checked", m.checks.size() == 1 && m.checks[0].ok && m.pending_overlay == -1 && m.bindings[0].matched == 1 && m.overlay_checked[0] == 1);
        // FS_StartOverlay's binding: a start whose body never reaches the checked call stops; one that does passes.
        wr32(Cpu::arm9, 0x02001000, 3);
        c.r[0] = 0x02001000;
        stop_set_escape(&escape);
        stopped = false;
        m.pending_overlay = -1;
        if (setjmp(escape) == 0) bind_a9_020888e0(c, [](Context&) -> u32 { return 0; });
        else stopped = true;
        stop_set_escape(nullptr);
        check("FS_StartOverlay returning without its image check stops the run (OverlayMismatch)", stopped && stop_info().reason == StopReason::OverlayMismatch && m.overlay_checked.back() == 0);
        c.r[0] = 0x02001000;
        m.checks.clear();
        bind_a9_020888e0(c, [](Context& cc) -> u32 {
            cc.r[0] = 0x0215A0C0, cc.r[1] = 16, cc.r[14] = machine()->bindings[0].call_return_addresses()[0];
            return bind_a9_0208022c(cc, [](Context&) -> u32 { return 0; });
        });
        check("FS_StartOverlay whose body reaches the checked call returns normally with the load marked checked", m.checks.size() == 1 && m.overlay_checked.back() == 1 && m.bindings[1].calls == 2);
        m.images = nullptr;
        machine_install(nullptr);
    }
    // ---- the scheduler and the threads on fibers (the SDK's context binding)
    {
        TestMachine t(thread_a);
        t.m.run();
        const bool order = g_trace_n == 3 && g_trace[0] == 1 && g_trace[1] == 2 && g_trace[2] == 3;
        check("thread switch: SaveContext, LoadContext starts a new thread on a fiber, its LoadContext of the first context returns the first thread to its call site", order);
        check("the scheduler returns when a run is requested to stop, with one thread parked", t.m.cpu[0].parked.size() == 1 && t.m.cpu[0].parked[0].key == 0xB000 && t.m.cpu[0].thread_switches == 2);
    }
    // ---- a loop that asks for the LCD until the SDK agrees (the binding lcd_power)
    {
        TestMachine t(lcd_loop);
        t.m.bindings.push_back({.cpu = 0, .address = 0x0200236c, .kind = "wrap", .name = "lcd_power", .data = {{"waits", "0x027ffc3c"}}});
        t.m.run();
        check("an LCD power request that is refused lets virtual time pass, so a loop that asks again ends; one that is granted takes no time", g_trace_n == 2 && g_trace[0] == 50 && g_trace[1] == 51 && t.m.bindings[0].matched > 0 && t.m.bindings[0].calls > t.m.bindings[0].matched);
    }
    // ---- a loop that reads the clock until no other read is under way (the binding clock_read)
    {
        g_clock_answer = 0;
        TestMachine t(clock_loop);
        t.m.bindings.push_back({.cpu = 0, .address = 0x0206da50, .kind = "wrap", .name = "clock_read", .data = {{"waits", "0x0214f570"}}});
        t.m.run();
        check("a clock read refused because another is under way lets virtual time pass, so a loop that asks again ends; any other answer takes no time", g_trace_n == 2 && g_trace[0] == 60 && g_trace[1] == 61 && t.m.bindings[0].matched > 0 && t.m.bindings[0].calls == t.m.bindings[0].matched + 3);
    }
    // ---- the watchdog's heartbeat: virtual time, not scheduler rounds
    {
        auto run = [](bool both) {
            g_arm7_polls = both;
            Machine m{MachineOptions{}};
            machine_install(&m);
            m.root = fiber_init();
            for (int i = 0; i < 2; ++i) {
                m.cpu[i].fiber = fiber_create(1u << 18, polling_cpu, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
                m.cpu[i].started = true;
            }
            m.run();
            const std::array<u64, 3> result{m.scheduler_rounds, m.now, m.heartbeat.load()};
            machine_install(nullptr);
            return result;
        };
        const auto waits = run(false), livelock = run(true);
        check("the heartbeat rises when a polling CPU makes virtual time pass", waits[0] >= 2000 && waits[1] > 0 && waits[2] >= 1000);
        check("the heartbeat stands still when two polling loops only wake each other and no virtual time passes (a hang the watchdog must see)", livelock[0] >= 2000 && livelock[1] == 0 && livelock[2] == 0);
    }
    // ---- a WaitByLoop call costs its way through the BIOS too
    {
        Machine m{MachineOptions{}};
        machine_install(&m);
        m.root = fiber_init();
        for (int i = 0; i < 2; ++i) {
            m.cpu[i].fiber = fiber_create(1u << 18, waiting_cpu, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
            m.cpu[i].started = true;
        }
        m.run();
        machine_install(nullptr);
        check("a loop of the shortest ARM7 waits turns at most 12,000 times a frame (a save polls the backup chip this way)", g_short_waits >= 1000 * (kCyclesPerFrame / 12000));
        check("the ARM7's WaitByLoop of 20BAh is 1 ms (GBATEK) to 0.2 %", g_long_wait > 33514 - 67 && g_long_wait < 33514 + 67);
    }
    // ---- the limits and options of a run
    {
        constexpr u64 kMiB = 1 << 20;
        check("the memory limit leaves device-local video memory out", !Machine::over_memory_limit(1100 * kMiB, 100 * kMiB, 1024 * kMiB) && Machine::over_memory_limit(1100 * kMiB, 50 * kMiB, 1024 * kMiB) &&
                                                                           !Machine::over_memory_limit(500 * kMiB, 600 * kMiB, 1024 * kMiB) && !Machine::over_memory_limit(1100 * kMiB, 2000 * kMiB, 1024 * kMiB));
        const auto refused = [](const char* spec, u64 frames) {
            try {
                (void)parse_ram_dumps(spec, frames);
                return false;
            } catch (const Failure&) {
                return true;
            }
        };
        const auto dumps = parse_ram_dumps("199:a.bin,200:C:/b.bin", 201);
        check("--ram-dump takes the frames that end inside the run", dumps.size() == 2 && dumps[0].first == 199 && dumps[1].first == 200 && dumps[1].second == "C:/b.bin" && parse_ram_dumps("200:a.bin", 0).size() == 1);
        check("--ram-dump refuses the run's last frame, which it would never write, and frame 0", refused("200:a.bin", 200) && refused("201:a.bin", 200) && refused("0:a.bin", 200) && refused("200", 300));
    }
    // ---- an interrupt whose handler switches threads (the SDK's IRQ epilogue): the interrupted thread parks inside the interrupt
    {
        TestMachine t(irq_switch_thread_a);
        t.m.ctx[0]->cp15.control = 0x00010078;
        t.m.ctx[0]->cp15.dtcm = 0x027C000A;
        t.m.remap_arm9();
        t.game.arm9[1] = {0x02000100, irq_switch_thread_b};
        t.game.arm9[2] = {0x02000200, irq_switch_handler};
        wr32(Cpu::arm9, 0x027C3FFC, 0x02000200);
        wr32(Cpu::arm9, 0x02000300, 0xA000);
        t.m.ctx[0]->cpsr = kModeSys;
        t.m.ctx[0]->r[13] = 0x027C2000;
        t.m.ctx[0]->bank_sp[bank_index(kModeIrq)] = 0x027C3F00;
        t.m.ime[0] = 1;
        t.m.ie[0] = irq::VBlank;
        t.m.run();
        check("an interrupt whose handler switches threads starts the new thread on a fiber; loading the interrupted thread's context ends the interrupt in the first thread",
              g_trace_n == 4 && g_trace[0] == 10 && g_trace[1] == 30 && g_trace[2] == 40 && t.m.cpu[0].thread_switches == 2 && t.m.cpu[0].fibers_created == 1);
    }
    // ---- a thread that ends, and new threads made in its structure
    {
        TestMachine t(reusing_thread_a);
        t.game.arm9[1] = {0x02000100, ending_thread_b};
        t.m.thread_pair[0].state_offset = kStateOffset;
        t.m.thread_pair[0].state_ended = kStateEnded;
        t.m.run();
        check("a thread that ended leaves nothing parked, and a new thread made in its structure runs; one that did not end stays parked, and starting it afresh is a ThreadFault",
              g_trace_n == 7 && g_trace[0] == 2 && g_trace[1] == 3 && g_trace[2] == 2 && g_trace[3] == 4 && g_trace[4] == 2 && g_trace[5] == 5 && g_trace[6] == 6);
        check("the fibers of threads that ended are destroyed", t.m.cpu[0].graveyard.empty() && t.m.cpu[0].fibers_created == 3 && t.m.cpu[0].parked.size() == 1);
    }
    // ---- the BIOS's interrupt entry and exit
    {
        TestMachine t(irq_thread);
        t.m.ctx[0]->cp15.control = 0x00010078;  // DTCM on
        t.m.ctx[0]->cp15.dtcm = 0x027C000A;
        t.m.remap_arm9();
        wr32(Cpu::arm9, 0x027C3FFC, 0x02000200);  // the handler the game stored
        wr32(Cpu::arm9, 0x02000300, 0x02000800);   // the SDK's current thread: it does not change
        t.m.ctx[0]->cpsr = kModeSys;
        t.m.ctx[0]->r[13] = 0x027C2000;
        t.m.ctx[0]->bank_sp[bank_index(kModeIrq)] = 0x027C3F00;
        t.m.ime[0] = 1;
        t.m.ie[0] = irq::VBlank;
        t.m.entry_point[0] = 0x02000000;
        // The entry function of this test is irq_thread (fake table entry 0).
        t.game.arm9[0] = {0x02000000, irq_thread};
        t.m.run();
        check("an interrupt is pending when IME, IE and IF agree and the CPSR allows it", g_trace_n >= 1 && g_trace[0] == 20);
        check("the BIOS entry calls the stored handler in IRQ mode and the exit restores r0-r3, r12, lr, the flags and the mode", g_trace_n >= 4 && g_trace[1] == 10 && g_trace[2] == 22 && g_trace[3] == 23 && g_trace[4] == 24);
        check("one interrupt was taken and none is pending afterwards", t.m.cpu[0].irqs_taken == 1 && t.m.ctx[0]->pending == 0);
    }
    // ---- calls that unwind to an outer frame (cpu/runtime.h unwind_return, knowledge/hints/outer_frame_returns.tsv)
    {
        Machine m{MachineOptions{}};
        Context& c = *m.ctx[1];   // the ARM7's
        constexpr u32 kSite = 0x038065d0, kCallee = 0x037fb4ac, kExpected = 0x038065d4, kBios = 0xFFFF0050;
        std::jmp_buf escape;
        auto stops = [&](u32 got, u32 callee) {
            stop_set_escape(&escape);
            bool stopped = false;
            if (setjmp(escape) == 0) unwind_return(c, got, kExpected, kSite, callee, kCallee);
            else stopped = true;
            stop_set_escape(nullptr);
            return stopped && stop_info().reason == StopReason::ReturnMismatch;
        };
        ReturnFrame frame{nullptr, kBios};
        c.frames = &frame;
        check("a listed call that comes back to a native frame's expected address unwinds: the call returns that address and the unwind is counted for its site",
              unwind_return(c, kBios, kExpected, kSite, kCallee, kCallee) == kBios && c.outer_return_sites == 1 && c.outer_returns[0].site == kSite && c.outer_returns[0].count == 1);
        check("a listed call that comes back to an address no active frame expects stops with ReturnMismatch", stops(0x03801234, kCallee));
        check("a listed call that comes back to a frame's address when the thread has no such frame (an empty chain) stops", (c.frames = nullptr, stops(kBios, kCallee)));
        c.frames = &frame;
        check("a call that went to another callee than the listed one stops even when a frame expects the address", stops(kBios, 0x037fb4b0));
        ReturnFrame inner{&frame, 0x03807000};
        c.frames = &inner;
        check("the chain is searched outward: a frame behind another one is found, and counted again", unwind_return(c, kBios, kExpected, kSite, kCallee, kCallee) == kBios && c.outer_returns[0].count == 2);
        c.frames = nullptr;
        check("a thread's entry function may return only to its context's exit routine, and a thread with no exit address allows none", thread_return_is_exit(0x03800010, 0x03800010) && !thread_return_is_exit(0x03800012, 0x03800010) && !thread_return_is_exit(0, 0));
    }
}

}  // namespace ndogs
