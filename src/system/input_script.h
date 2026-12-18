#pragma once
// Scripted input for headless runs (DESIGN.txt sections 8, 9 and 14): the machine applies the events of an input script (src/common/input_script.h, format in
// tests/README-input-script.txt) at fixed virtual times, so a run with a script repeats exactly. An event at (F, L) is applied at the start of scanline L of frame F (L = 0 unless the
// script says `line`), where frame F is the one whose 192 visible scanlines end at VBlank number F; the melonDS frame harness applies the same events before it runs frame F.

#include <string>

#include "common/input_script.h"
#include "common/bytes.h"

namespace ndogs {

class Machine;
using InputScript = input_script::Script;

// Parses a script; throws Failure naming the file, the line and what is wrong.
InputScript parse_input_script(const std::string& file);

// Decode clips before starting the guest. An unreadable clip fails setup before input is applied.
void install_input_script(Machine& m, InputScript script);

// The machine's side: applies every event due at (frame, line). Called at every scanline.
void input_script_line(Machine& m, u32 line);

}  // namespace ndogs
