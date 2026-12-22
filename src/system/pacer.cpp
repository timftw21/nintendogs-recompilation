#include "system/pacer.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include "system/machine.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace ndogs {

namespace {

constexpr s64 kBatchNs = 1'000'000;          // events less than this far ahead fire at once
constexpr s64 kMaxLagNs = 250'000'000;       // past this the clock is moved on

#ifdef _WIN32
// A high-resolution waitable timer (Windows 10 1803 and later; otherwise the timer's ordinary 1 ms or coarser resolution and a spin for the end).
HANDLE timer() {
    struct Timer {
        HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        ~Timer() { if (handle) CloseHandle(handle); }
    };
    static thread_local Timer t;
    return t.handle;
}
#endif

void sleep_ns(s64 ns) {
    if (ns <= 0) return;
#ifdef _WIN32
    if (HANDLE t = timer()) {
        LARGE_INTEGER due;
        due.QuadPart = -(ns / 100);
        if (SetWaitableTimer(t, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(t, INFINITE);
            return;
        }
    }
#endif
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
}

}  // namespace

s64 Pacer::now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void Pacer::start(bool paced) {
    paced_ = paced;
    origin_ns_.store(now_ns(), std::memory_order_release);
    horizon_ns_ = 0;
    lateness_us_.assign(paced ? kSeries : 0, 0.0f);   // here, so that a VBlank allocates nothing
    started_.store(true, std::memory_order_release);
}

s64 Pacer::ns_from_virtual(u64 cycles) const {
    return origin_ns_.load(std::memory_order_acquire) + static_cast<s64>(static_cast<double>(cycles) * 1e9 / static_cast<double>(kMasterClockHz));
}

u64 Pacer::virtual_from_ns(s64 ns) const {
    if (!started_.load(std::memory_order_acquire)) return 0;   // the machine has not started its clock: nothing has happened yet
    // What happens in a pause happens, for the guest, at the moment it was paused (resume moves the origin by the time since then).
    if (paused_.load(std::memory_order_acquire)) ns = std::min(ns, paused_at_.load(std::memory_order_relaxed));
    const s64 d = ns - origin_ns_.load(std::memory_order_acquire);
    if (d <= 0) return 0;
    return static_cast<u64>(static_cast<double>(d) * static_cast<double>(kMasterClockHz) / 1e9);
}

void Pacer::wait_until(u64 cycles, bool strict) {
    // Paused (the overlay is open, or the player paused): the guest's clock stands still; wake up now and then so that the watchdog sees the wait.
    while (paused_.load(std::memory_order_acquire) && !aborting_.load(std::memory_order_acquire)) {
        beats_.fetch_add(1, std::memory_order_relaxed);
        sleep_ns(2'000'000);
    }
    if (!paced_ || aborting_.load(std::memory_order_acquire)) return;
    const s64 due = ns_from_virtual(cycles);
    s64 now = now_ns();
    // A batch: after a wait the machine may run on through the events of the next millisecond without waiting again, so a wait is once a millisecond of virtual time and not once an event
    // (events fire up to 1 ms ahead of their host time, never behind it by the pacer's doing). A VBlank is exempt: it is waited for to the microsecond.
    if (!strict && due <= horizon_ns_) return;
    if (now - due > kMaxLagNs) {
        // Far behind: do not run flat out to catch up. The clock moves on so that this event is 20 ms late, and the stall is counted.
        origin_ns_.fetch_add(now - due - 20'000'000, std::memory_order_acq_rel);
        ++resyncs_;
        horizon_ns_ = due + kBatchNs;
        return;
    }
    horizon_ns_ = due + kBatchNs;
    if (due <= now) return;
    ++waits_;
    beats_.fetch_add(1, std::memory_order_relaxed);
    if (!strict) {
        // Not time critical (the batch is the tolerance): sleep through it, late by a timer tick at worst.
        sleep_ns(due - now);
        return;
    }
    // A VBlank: the timer's wake-up is late by up to a millisecond, so sleep to a millisecond short of it and spin the rest.
    constexpr s64 kSpinNs = 1'000'000;
    if (due - now > kSpinNs) sleep_ns(due - now - kSpinNs);
    while (now_ns() < due && !aborting_.load(std::memory_order_relaxed)) {
    }
}

void Pacer::note_vblank(u64 cycles) {
    const u64 n = vblanks_.load(std::memory_order_relaxed) + 1;
    if (!lateness_us_.empty()) {
        const float late = static_cast<float>(static_cast<double>(now_ns() - ns_from_virtual(cycles)) / 1e3);
        lateness_us_[(n - 1) % kSeries] = late;
        if (late > worst_[4].us) {
            worst_[4] = {n, late};
            for (int i = 4; i > 0 && worst_[i].us > worst_[i - 1].us; --i) std::swap(worst_[i], worst_[i - 1]);
        }
    }
    vblanks_.store(n, std::memory_order_release);   // another thread (F10) may read the series up to here
}

std::vector<float> Pacer::lateness(u64 after, u64 last) const {
    std::vector<float> out;
    if (lateness_us_.empty()) return out;
    if (last > kSeries) after = std::max(after, last - kSeries);
    out.reserve(last - std::min(after, last));
    for (u64 n = after; n < last; ++n) out.push_back(lateness_us_[n % kSeries]);
    return out;
}

void Pacer::pause() {
    if (paused_.load(std::memory_order_relaxed)) return;
    paused_at_.store(now_ns(), std::memory_order_relaxed);
    paused_.store(true, std::memory_order_release);
}

void Pacer::resume() {
    if (!paused_.load(std::memory_order_acquire)) return;
    origin_ns_.fetch_add(now_ns() - paused_at_.load(std::memory_order_relaxed), std::memory_order_acq_rel);   // the paused time is not the guest's
    paused_.store(false, std::memory_order_release);
}

Pacer::Stats Pacer::stats() const {
    Stats s;
    s.vblanks = vblank_count();
    s.resyncs = resyncs_;
    for (int i = 0; i < 5; ++i) s.worst[i] = {worst_[i].vblank, static_cast<double>(worst_[i].us)};
    s.waits = waits_;
    std::vector<float> v = lateness(0, s.vblanks);
    if (v.empty()) return s;
    double sum = 0;
    for (float f : v) sum += f;
    s.lateness_mean_us = sum / static_cast<double>(v.size());
    std::sort(v.begin(), v.end());
    s.lateness_p99_us = v[std::min(v.size() - 1, static_cast<size_t>(0.99 * static_cast<double>(v.size())))];
    s.lateness_max_us = v.back();
    s.earliness_max_us = v.front() < 0 ? -v.front() : 0;
    return s;
}

}  // namespace ndogs
