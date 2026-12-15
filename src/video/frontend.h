#pragma once
// The step before composition: what the machine records during a frame (the registers at the previous VBlank and a log of writes) becomes the registers each
// scanline of each engine used, and VRAMCNT becomes the page map the engines read VRAM through (DESIGN.txt section 4, "Per-line state").

#include <array>

#include "video/types.h"

namespace ndogs::video {

// `base`: both engines' registers at the start of the previous VBlank (after the machine cleared DISPCAPCNT bit 31 there); `log`: every write since, in order, with the scanline
// (192-262 are the previous VBlank, 0-191 the visible lines of this frame). `latch`: the window Y latches at the start of the previous VBlank, updated to this frame's.
// Fills `out`. `powcnt1` and `vramcnt` are the values at the previous VBlank on entry and at this frame's line 0 on return (`powcnt1` is the screen assignment the whole frame
// uses: a POWCNT1 write during the visible lines is a problem); VRAMCNT may change during the visible lines, then `vramcnt_versions` has a state for each distinct setting in turn and
// `vramcnt_version` the one each scanline uses. Returns the DISPCAPCNT value at line 0 in `dispcapcnt`.
void build_line_regs(const u8 base[2][kRegBytes], const std::vector<RegWrite>& log, WindowLatch& latch, LineRegs out[2][kHeight], u32& dispcapcnt, u16& powcnt1, u8 vramcnt[9],
                     std::vector<std::string>& problems, std::vector<std::array<u8, 9>>& vramcnt_versions, u8 vramcnt_version[kHeight]);

// The registers of the engine at the end of a frame after applying a whole log (the state the next frame's base is).
void apply_log(u8 regs[2][kRegBytes], const std::vector<RegWrite>& log);

}  // namespace ndogs::video
