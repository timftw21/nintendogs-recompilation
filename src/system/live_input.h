#pragma once
// Live input from the host (DESIGN.txt section 14): the buttons and the stylus as the window's thread sees them, handed to the emulation thread through a single-producer,
// single-consumer ring, stamped with the host clock. The emulation thread applies the buttons at the next scanline and puts the stylus events on the virtual clock (a PenTrack), so each
// touch sample the game takes reads the pointer interpolated at its own virtual time. A scripted run has no live input: input_script.cpp applies the script instead.

#include <array>
#include <atomic>

#include "common/bytes.h"

namespace ndogs {

class Machine;

struct LiveEvent {
    enum class Kind : u8 { buttons, pen };
    Kind kind = Kind::buttons;
    s64 host_ns = 0;          // the steady clock (Pacer::now_ns) when it happened
    u16 keys = 0x03FF;        // buttons: KEYINPUT bits 0-9 (0: pressed)
    u8 ext = 0x03;            // buttons: EXTKEYIN bits 0-1 (X, Y; 0: pressed)
    bool lid_closed = false;
    float x = 0, y = 0;       // pen: screen pixels
    bool down = false;
};

class LiveInput {
public:
    bool push(const LiveEvent& e);   // the host thread (one producer); false when the ring is full (the event is lost and counted)
    bool pop(LiveEvent& e);          // the emulation thread
    u64 dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    static constexpr u32 kSize = 1024;   // a power of two
    std::array<LiveEvent, kSize> ring_{};
    std::atomic<u32> head_{0}, tail_{0};
    std::atomic<u64> dropped_{0};
};

// What the window's thread has handed over of the stylus, and what it hands over next.
struct StylusHandover {
    bool down = false;
    float x = -1, y = -1;
    enum class Next : u8 { nothing, now, later };   // later: ask again on the next turn of the window's loop
    // For the stylus as it is now. In a pause only a lift is handed over: the emulation thread takes the events when the game runs again, and every touch made meanwhile would then be played, one
    // after the other. A stylus that is still down by then touches the screen at that moment.
    Next next(bool now_down, float now_x, float now_y, bool paused) const {
        if (now_down == down && (!now_down || (now_x == x && now_y == y))) return Next::nothing;
        return now_down && paused ? Next::later : Next::now;
    }
};

// Called by the machine at the start of every scanline: applies the buttons that arrived, puts the stylus events on the virtual clock and refreshes the pen line of EXTKEYIN.
void live_input_line(Machine& m, u32 line);

}  // namespace ndogs
