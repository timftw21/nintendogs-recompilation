#pragma once
// The step before composition: what the machine records during a frame (the registers at the previous VBlank and a log of writes) becomes the registers each
// scanline of each engine used, and VRAMCNT becomes the page map the engines read VRAM through (DESIGN.txt section 4, "Per-line state").

#include <array>

#include "video/types.h"

namespace ndogs::video {

// `base`: both engines' registers at the start of the previous VBlank (after the machine cleared DISPCAPCNT bit 31 there); `log`: every write since, in order, with the scanline
// (192-262 are the previous VBlank, 0-191 the visible lines of this frame). `latch`: the window Y latches at the start of the previous VBlank, updated to this frame's.
// Each visible line gets its effective registers, POWCNT1 and VRAM map index. POWCNT1 and VRAMCNT start at the previous VBlank.
// DISPCAPCNT is sampled once at line 0. Each change of VRAM mapping adds an entry to vramcnt_versions.
void build_line_regs(const u8 base[2][kRegBytes], const std::vector<RegWrite>& log, WindowLatch& latch, LineRegs out[2][kHeight], u32& dispcapcnt, u16 powcnt1, u8 vramcnt[9],
                     std::array<u16, kHeight>& line_power, std::vector<std::array<u8, 9>>& vramcnt_versions, u8 vramcnt_version[kHeight]);

// How many 2D register writes of a log happened on the visible lines, where a write makes a per-line effect (most of a log is the VBlank before them).
u32 visible_line_writes(const std::vector<RegWrite>& log);

// The registers of the engine at the end of a frame after applying a whole log (the state the next frame's base is).
void apply_log(u8 regs[2][kRegBytes], const std::vector<RegWrite>& log);

}  // namespace ndogs::video
