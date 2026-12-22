#pragma once
// Loops that wait for a clock and that nothing serves.
//
// Translated code costs no virtual time, so a loop that waits for time must say so: the emitter's polling loops do (emit_function.cpp), and so do the functions the machine
// binds (knowledge/hints/bindings.tsv). A loop neither knows about never ends: the clock stands still and what it reads cannot change. The SDK's PM_SetLCDPower was one: it
// refuses while the LCD has been off for less than eight VBlanks, and its callers ask again until it agrees.
//
// This check follows every way round a loop, through the functions it calls. A way that comes back to the head having changed nothing (no store outside the called functions'
// own stack frames, no register carried to the next iteration), having waited for nothing and having read a clock is a wait nothing serves. The clocks: the status register
// of the display, VCOUNT, the timers, and the words the bindings wait for (the data key `waits`).

#include <string>
#include <vector>

#include "recompiler/emit.h"

namespace ndogs {

struct SpinLoop {
    int image = -1;
    u32 function = 0, head = 0, back_edge = 0;
    u32 clock = 0;      // the address it reads
    std::string calls;  // the functions the way round went through, as "0x0200234c 0x0200236c"
};

struct SpinReport {
    u64 followed = 0;                 // back edges of loops that can reach a read of a clock, polling loops aside
    std::vector<SpinLoop> loops;      // the waits nothing serves
    std::vector<SpinLoop> undecided;  // loops with more ways round than the limit: neither proven nor cleared
};

// `polls` are the polling loops the emitter found (Stats::polling_loops): going round one is a wait, and so is a call to a function of Program::waits.
SpinReport find_spins(const Program& program, const std::vector<emit::PollingLoop>& polls);

}  // namespace ndogs
