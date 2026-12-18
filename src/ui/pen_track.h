#pragma once
// The stylus as the game samples it (DESIGN.txt section 14). Host pointer events are stamped with the virtual time (master clock cycles) they happened at; each sample the game takes
// reads the pointer at its own virtual time, interpolated between the events around it, so a stroke keeps its speed and shape whatever the game's sampling rate.
//
// Short touches and short lifts are made long enough to be sampled: the game samples the touch controller a few times a frame, so a touch that began and ended between two samples would
// never have happened. A touch lasts at least kMinDownCycles from its start (a lift that comes sooner is delayed to that time, the stylus staying where it was), and a lift lasts at
// least kMinUpCycles (a touch that begins sooner is delayed to the end of that time). Both are two frames, covering the game's pen check and its recheck.
//
// A sample is a burst of touch controller conversions (X, Y, pressure) a few microseconds apart: the answer is the same for every conversion within `kBurstCycles` of the first.
// Pure logic with no host calls; used on the emulation thread only (the host side hands its events over through LiveInput) and allocating nothing.

#include "common/bytes.h"

namespace ndogs {

struct PenEvent {
    u64 time = 0;        // virtual cycles
    float x = 0, y = 0;  // screen pixels (fractional): 0 <= x < 256, 0 <= y < 192
    bool down = false;
};

struct PenSample {
    bool down = false;
    float x = 0, y = 0;
};

class PenTrack {
public:
    static constexpr u64 kBurstCycles = 16757;          // 0.5 ms of the master clock: conversions this close to a sample's first belong to it
    static constexpr u64 kMinDownCycles = 2 * 560190;   // two frames
    static constexpr u64 kMinUpCycles = 2 * 560190;

    // Events come in time order (equal times in arrival order); an event stamped before a sample the game has already taken, or before an earlier event, counts from there.
    u64 push(const PenEvent& event);   // the effective time, including any minimum down or up interval
    // The stylus at `now`, for a touch controller conversion (a burst shares one answer).
    PenSample sample(u64 now);
    // What the pen line (EXTKEYINPUT bit 6) shows at `now`: down is low.
    bool pen_down(u64 now) const { return state_at(now).down; }
    void clear();

private:
    struct State {
        bool down = false;
        float x = 0, y = 0;
    };
    State state_at(u64 time) const;
    void drop_history(u64 now);   // events no later sample can need (all but the last at or before `now`)
    // The events from the last one at or before the last sample's time onward: a fixed ring (the emulation thread allocates nothing when the host's events arrive).
    static constexpr size_t kCapacity = 512;
    PenEvent ring_[kCapacity];
    size_t first_ = 0, count_ = 0;
    const PenEvent& at(size_t i) const { return ring_[(first_ + i) % kCapacity]; }
    void pop_front() {
        first_ = (first_ + 1) % kCapacity;
        --count_;
    }
    u64 floor_ = 0;            // the latest time an event or a sample has had: later events never start before it
    u64 last_down_time_ = 0;   // the start of the current touch (when the last event is down) and the time of the last lift
    u64 last_lift_time_ = 0;
    bool have_lift_ = false;
    bool burst_valid_ = false;
    u64 burst_start_ = 0;
    PenSample burst_;
};

}  // namespace ndogs
