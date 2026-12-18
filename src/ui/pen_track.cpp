#include "ui/pen_track.h"

#include <algorithm>

namespace ndogs {

void PenTrack::clear() {
    first_ = count_ = 0;
    floor_ = last_down_time_ = last_lift_time_ = 0;
    have_lift_ = burst_valid_ = false;
}

u64 PenTrack::push(const PenEvent& in) {
    PenEvent e = in;
    // Causality and order: an event never starts before what has already been read or an event before it.
    e.time = std::max(e.time, floor_);
    const bool was_down = count_ && at(count_ - 1).down;
    if (e.down && !was_down) {
        // A new touch: it starts no sooner than kMinUpCycles after the last lift, so the lift is long enough to be sampled.
        if (have_lift_) e.time = std::max(e.time, last_lift_time_ + kMinUpCycles);
        last_down_time_ = e.time;
    } else if (!e.down && was_down) {
        // A lift: no sooner than kMinDownCycles after the touch began; until then the stylus stays where the last event left it.
        e.time = std::max(e.time, last_down_time_ + kMinDownCycles);
        last_lift_time_ = e.time;
        have_lift_ = true;
    } else if (!e.down && !was_down) {
        return floor_;   // a lift of a stylus that is not down: nothing happens
    }
    if (count_ == kCapacity) pop_front();   // a host that floods events: the oldest go (they are all long past)
    ring_[(first_ + count_) % kCapacity] = e;
    ++count_;
    floor_ = e.time;
    return floor_;
}

PenTrack::State PenTrack::state_at(u64 time) const {
    // The last event at or before `time`, and the next after it.
    const PenEvent* before = nullptr;
    const PenEvent* after = nullptr;
    for (size_t i = 0; i < count_; ++i) {
        const PenEvent& e = at(i);
        if (e.time <= time) before = &e;
        else {
            after = &e;
            break;
        }
    }
    State s;
    if (!before) return s;   // nothing yet: the pen is up
    s.down = before->down;
    s.x = before->x, s.y = before->y;
    // Between two events with the pen down at both: a straight line in time.
    if (before->down && after && after->down && after->time > before->time) {
        const float f = static_cast<float>(time - before->time) / static_cast<float>(after->time - before->time);
        s.x = before->x + (after->x - before->x) * f;
        s.y = before->y + (after->y - before->y) * f;
    }
    return s;
}

void PenTrack::drop_history(u64 now) {
    // The last event at or before `now` stays (the interpolation and the held state need it); the ones before it are history.
    while (count_ >= 2 && at(1).time <= now) pop_front();
}

PenSample PenTrack::sample(u64 now) {
    if (burst_valid_ && now >= burst_start_ && now - burst_start_ < kBurstCycles) return burst_;
    floor_ = std::max(floor_, now);
    const State s = state_at(now);
    PenSample out;
    out.down = s.down;
    if (s.down) out.x = s.x, out.y = s.y;
    drop_history(now);
    burst_ = out;
    burst_start_ = now;
    burst_valid_ = true;
    return out;
}

}  // namespace ndogs
