#pragma once
// Where the mixer's output goes (DESIGN.txt section 5): one 10-bit left and right pair per mixer step (1024 master cycles, 32,728.5 Hz) around 200h whatever SOUNDBIAS is, in order, with
// idle runs reported as a count so that a silent machine costs nothing. The machine calls it on the emulation thread: implementations allocate nothing and never block.

#include "common/bytes.h"

namespace ndogs {

struct AudioSink {
    virtual ~AudioSink() = default;
    virtual void push(u16 left, u16 right) = 0;
    virtual void idle(u64 steps, u16 left, u16 right) = 0;
    // A sink that plays in real time needs every step as it happens (an idle mixer is not skipped): the gaps it would be told about later would arrive too late to be played in time.
    virtual bool needs_every_step() const { return false; }
};

}  // namespace ndogs
