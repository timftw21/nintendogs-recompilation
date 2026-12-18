// The four timers of each CPU (DESIGN.txt section 3, GBATEK "DS Timers"): 16-bit up-counters on the master clock (33.513982 MHz) with a prescaler of
// 1, 64, 256 or 1024, a cascade mode that counts the previous timer's overflows, and an overflow interrupt. A running timer is not stepped: its counter is
// the value it started from plus the cycles elapsed divided by the prescaler, and one event per overflow reloads it, raises the interrupt and feeds the next
// timer if that one is cascaded.

#include "system/devices.h"
#include "system/observe.h"

namespace ndogs {

namespace {

constexpr u32 kPrescaler[4] = {1, 64, 256, 1024};

u32 divider_of(const Machine::TimerState& t) { return kPrescaler[t.control & 3]; }
bool cascaded(const Machine::TimerState& t, int n) { return n > 0 && ((t.control >> 2) & 1); }

void schedule_overflow(Machine& m, int cpu, int n, u64 from) {
    Machine::TimerState& t = m.timer[cpu][n];
    if (!t.running || cascaded(t, n)) return;
    const u64 ticks = 0x10000u - t.base;
    t.seq = m.schedule(from + ticks * divider_of(t), EventKind::Timer, static_cast<u32>(cpu * 4 + n));
}

void overflow(Machine& m, int cpu, int n, u64 time) {
    Machine::TimerState& t = m.timer[cpu][n];
    t.base = t.reload;
    t.start = time;
    ++m.stats.timer_overflows;
    if ((t.control >> 6) & 1) m.raise(cpu, irq::Timer0 << n);
    schedule_overflow(m, cpu, n, time);
    if (n + 1 < 4) {
        Machine::TimerState& next = m.timer[cpu][n + 1];
        if (next.running && cascaded(next, n + 1)) {
            if (++next.base > 0xFFFF) overflow(m, cpu, n + 1, time);
        }
    }
}

// Brings a running timer's stored counter up to date, so that a change of its control starts from the value it has now.
void settle(Machine& m, int cpu, int n) {
    Machine::TimerState& t = m.timer[cpu][n];
    if (!t.running || cascaded(t, n)) return;
    t.base = timer_counter(m, cpu, n);
    t.start = m.now;
    t.seq = 0;  // a pending overflow event is stale
}

u32 count_read(Machine& m, int cpu, u32 address) { return timer_counter(m, cpu, static_cast<int>((address - 0x04000100) / 4)); }

void count_write(Machine& m, int cpu, u32 address, u32 v) {
    m.timer[cpu][(address - 0x04000100) / 4].reload = static_cast<u16>(v);
    observe_timer(m, cpu, static_cast<int>((address - 0x04000100) / 4), static_cast<u16>(v), 0, true);
}

u32 control_read(Machine& m, int cpu, u32 address) { return m.timer[cpu][(address - 0x04000100) / 4].control & 0xC7; }

void control_write(Machine& m, int cpu, u32 address, u32 v) {
    const int n = static_cast<int>((address - 0x04000100) / 4);
    Machine::TimerState& t = m.timer[cpu][n];
    const bool was_running = t.running;
    const u16 control = static_cast<u16>(v & (n ? 0xC7 : 0xC3));
    observe_timer(m, cpu, n, 0, control, false);
    // Changing only the IRQ bit does not restart the prescaler or shift the next overflow.
    if (((control ^ t.control) & 0x87) == 0) {
        t.control = control;
        return;
    }
    if (was_running) settle(m, cpu, n);
    t.control = control;
    const bool enable = (t.control >> 7) & 1;
    if (enable && !was_running) {
        t.base = t.reload;
    }
    if (enable) t.start = m.now;
    t.running = enable;
    if (!enable) {
        t.seq = 0;
        return;
    }
    schedule_overflow(m, cpu, n, m.now);
}

}  // namespace

u32 timer_counter(const Machine& m, int cpu, int n) {
    const Machine::TimerState& t = m.timer[cpu][n];
    if (!t.running || cascaded(t, n)) return t.base & 0xFFFF;
    return static_cast<u32>((t.base + (m.now - t.start) / divider_of(t)) & 0xFFFF);
}

void timer_event(Machine& m, u32 arg, u64 seq, u64 time) {
    const int cpu = static_cast<int>(arg >> 2), n = static_cast<int>(arg & 3);
    Machine::TimerState& t = m.timer[cpu][n];
    if (!t.running || t.seq != seq) return;  // rewritten since: stale
    overflow(m, cpu, n, time);
}

void register_timers(std::vector<IoReg>& regs) {
    for (int n = 0; n < 4; ++n) {
        IoReg l;
        l.address = 0x04000100 + 4 * n;
        l.width = 2;
        l.cpus = 3;
        l.name = "TMxCNT_L";
        l.device = "timers";
        l.read = count_read;
        l.write = count_write;
        regs.push_back(l);
        IoReg h = l;
        h.address += 2;
        h.name = "TMxCNT_H";
        h.read = control_read;
        h.write = control_write;
        regs.push_back(h);
    }
}

}  // namespace ndogs
