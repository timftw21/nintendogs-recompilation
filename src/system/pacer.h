#pragma once
// Play's pacing (DESIGN.txt sections 1, 3 and 7): the virtual clock follows the host clock. Each event fires at its host time, the events between VBlanks in batches (an event whose host
// time is less than a millisecond away fires at once, so a 63.6 microsecond scanline is not a wake-up), a VBlank and the events that matter to what is shown exactly at its time. The pace is the
// guest's own (59.8261 Hz): the monitor's refresh rate and VSync never enter it. A machine that falls behind (the host stalled) does not fast-forward for long: past 250 ms of lag the
// clock is moved on and the stall is counted.
//
// Used on the emulation thread; virtual_from_ns and ns_from_virtual are pure and may be called from any thread once start() has run.

#include <atomic>
#include <vector>

#include "common/bytes.h"

namespace ndogs {

class Pacer {
public:
    static s64 now_ns();   // the steady clock

    // `paced` false: events fire at once (a benchmark or scripted run); the mapping still exists.
    void start(bool paced);
    // Blocks until the host clock reaches the host time of virtual time `cycles` (minus a batch of 1 ms unless `strict`); returns at once when late.
    void wait_until(u64 cycles, bool strict);
    // A VBlank fired at virtual `cycles`: its lateness against its host time is recorded (no allocation: the series is reserved).
    void note_vblank(u64 cycles);
    s64 ns_from_virtual(u64 cycles) const;
    u64 virtual_from_ns(s64 ns) const;   // while paused no later than the pause: the guest's clock stands still
    // The overlay or a hotkey stops the guest's clock: the virtual time that has passed stays, host time that passes meanwhile is not counted.
    void pause();
    void resume();
    bool paused() const { return paused_.load(std::memory_order_acquire); }
    bool started() const { return started_.load(std::memory_order_acquire); }
    // The run is ending: every wait returns at once (a paused or sleeping emulation thread wakes and stops).
    void abort() { aborting_.store(true, std::memory_order_release); }
    // Counters another thread may read: VBlanks the machine has passed, and a beat while the emulation thread waits (the hang watchdog counts a wait as progress).
    u64 vblank_count() const { return vblanks_.load(std::memory_order_acquire); }
    u64 heartbeat() const { return beats_.load(std::memory_order_relaxed); }

    struct Stats {
        u64 vblanks = 0, resyncs = 0, waits = 0;
        double lateness_mean_us = 0, lateness_p99_us = 0, lateness_max_us = 0, earliness_max_us = 0;
        struct Late {
            u64 vblank = 0;
            double us = 0;
        } worst[5];   // the five latest VBlanks, worst first
    };
    Stats stats() const;
    // The lateness of each VBlank after `after` up to `last` (at most vblank_count()), microseconds (host time minus due time), oldest first; empty for an unpaced run. The newest kSeries
    // VBlanks are kept, so the first ones of a longer span are missing: the last entry is always that of `last`. Any thread, while the game runs too (F10).
    static constexpr u64 kSeries = 1 << 20;   // 4.9 hours
    std::vector<float> lateness(u64 after, u64 last) const;

private:
    std::atomic<s64> origin_ns_{0};   // the host time of virtual cycle 0
    bool paced_ = true;
    s64 horizon_ns_ = 0;   // events due before this host time fire without a wait (the batch)
    std::atomic<bool> paused_{false}, aborting_{false}, started_{false};
    std::atomic<u64> vblanks_{0}, beats_{0};
    std::atomic<s64> paused_at_{0};
    u64 resyncs_ = 0, waits_ = 0;
    std::vector<float> lateness_us_;   // a ring: VBlank n at (n - 1) % kSeries
    struct Late {
        u64 vblank = 0;
        float us = -1e9f;
    } worst_[5];
};

}  // namespace ndogs
