#pragma once
// Guest address layout (DESIGN.txt sections 2 and 9), shared by the recompiler and the runtime.
//
// Each CPU has a 4 GiB host reservation at a fixed base, and a host pointer is that base plus the
// zero-extended 32-bit guest address. The bases are compile-time constants, so generated code uses
// them as immediates. They sit in the 39-bit user address space, far above where Windows puts a
// process without high-entropy ASLR (the executables link /HIGHENTROPYVA:NO) and where Linux maps
// executables and libraries, and 4 GiB apart so that a stray 32-bit overflow cannot reach the other
// CPU's view:
//
//   ARM9  0x10'0000'0000  (64 GiB)
//   ARM7  0x11'0000'0000  (68 GiB)
//
// A guest address is an offset into that view, so the table below is the whole memory map the
// runtime must provide. Phase 2 commits the plain regions; step 3 adds views of shared pages
// (mirrors, shared WRAM, VRAM banks, palettes, OAM) at the addresses marked as views, using the
// arena's view API (cpu/arena.h), and the bytes of the I/O registers stay out of the reservation:
// the generated code reaches the 0x04xxxxxx range through the I/O handlers, never by a plain access.

#include <cstdint>

namespace ndogs::layout {

inline constexpr std::uint64_t kArm9Base = 0x10'0000'0000ull;
inline constexpr std::uint64_t kArm7Base = 0x11'0000'0000ull;
inline constexpr std::uint64_t kSpace = 0x1'0000'0000ull;  // 4 GiB per CPU

// Memory-mapped I/O: every address whose top byte is 0x04 (0x04000000-0x04FFFFFF, wireless included).
inline constexpr std::uint32_t kIoBegin = 0x04000000, kIoEnd = 0x05000000;
constexpr bool is_io(std::uint32_t address) { return (address >> 24) == 4; }

// The ARM9 overlays all load here (DESIGN.txt section 2).
inline constexpr std::uint32_t kOverlayBase = 0x0215A0C0;
inline constexpr int kOverlayCount = 30;

// The ARM9's CP15 control word places ITCM and DTCM; this build's startup code (knowledge/README.md)
// puts ITCM at 0x01FF8000 (autoload, 32 KiB) and DTCM at 0x027C0000 (16 KiB).
inline constexpr std::uint32_t kMainRamBase = 0x02000000, kMainRamSize = 0x400000;  // 4 MiB, mirrored through 0x02FFFFFF
inline constexpr std::uint32_t kItcmBase = 0x01FF8000, kItcmSize = 0x8000;
inline constexpr std::uint32_t kDtcmBase = 0x027C0000, kDtcmSize = 0x4000;
inline constexpr std::uint32_t kArm7WramBase = 0x037F8000, kArm7WramEnd = 0x03808000;  // see kRegions

enum class Backing : std::uint8_t {
    plain,  // private pages, committed zeroed by arena_commit_defaults (phase 2)
    view,   // step 3: a view of shared pages (mirror, shared WRAM, VRAM bank, palette, OAM)
};

struct Region {
    int cpu;  // 9 or 7
    std::uint32_t base, size;
    const char* name;
    Backing backing;
};

// What the CPU checks of phase 3 need now. The ARM7's 64 KiB WRAM is mirrored through 0x03FFFFFF and,
// when WRAMCNT gives the shared WRAM to the ARM9, through 0x03000000-0x037FFFFF too, so the ARM7 static
// image (0x037F8000-0x03807D88) straddles a mirror boundary: until the views exist the whole run is
// committed as one plain range, which is exact for every access that stays inside it.
inline constexpr Region kRegions[] = {
    {9, kItcmBase, kItcmSize, "ITCM", Backing::plain},
    {9, kMainRamBase, kMainRamSize, "main RAM", Backing::plain},
    {9, kDtcmBase, kDtcmSize, "DTCM", Backing::plain},
    {7, kMainRamBase, kMainRamSize, "main RAM", Backing::plain},
    {7, kArm7WramBase, kArm7WramEnd - kArm7WramBase, "ARM7 WRAM (shared WRAM mirror and WRAM)", Backing::plain},
};

}  // namespace ndogs::layout
