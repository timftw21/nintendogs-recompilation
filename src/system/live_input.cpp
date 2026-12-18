#include "system/live_input.h"


#include "system/devices.h"
#include "system/machine.h"
#include "system/pacer.h"

namespace ndogs {

bool LiveInput::push(const LiveEvent& e) {
    const u32 h = head_.load(std::memory_order_relaxed);
    if (h - tail_.load(std::memory_order_acquire) >= kSize) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    ring_[h & (kSize - 1)] = e;
    head_.store(h + 1, std::memory_order_release);
    return true;
}

bool LiveInput::pop(LiveEvent& e) {
    const u32 t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    e = ring_[t & (kSize - 1)];
    tail_.store(t + 1, std::memory_order_release);
    return true;
}

void live_input_line(Machine& m, u32 line) {
    (void)line;
    LiveEvent e;
    while (m.live->pop(e)) {
        if (e.kind == LiveEvent::Kind::buttons) {
            m.set_buttons(e.keys, e.ext, e.lid_closed);
        } else {
            PenEvent p;
            p.time = m.pacer ? m.pacer->virtual_from_ns(e.host_ns) : m.now;
            p.x = e.x, p.y = e.y, p.down = e.down;
            m.pen_track.push(p);
        }
    }
    // EXTKEYIN: X, Y, the unused bits 2-5 high, the pen (bit 6: 0 down) as the game would see it now, the hinge (bit 7: 1 closed).
    m.extkeyin = static_cast<u16>((m.extkeyin & ~0x40) | (m.pen_track.pen_down(m.now) ? 0 : 0x40));
}

}  // namespace ndogs
