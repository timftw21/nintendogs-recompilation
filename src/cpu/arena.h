#pragma once
// The guest address spaces (DESIGN.txt section 2): one 4 GiB reservation per CPU at a fixed base
// (cpu/layout.h), reserved once. A guest pointer is the base plus the 32-bit guest address.
//
// Windows: VirtualAlloc2 reserves the range as a placeholder, which is split and replaced as
// regions are committed; step 3 replaces placeholders with views of shared file mappings the same
// way (mirrors, shared WRAM, VRAM banks). POSIX: mmap(PROT_NONE, MAP_FIXED_NOREPLACE) and mprotect;
// step 3 maps memfd pages with MAP_FIXED. Both fail with a clear message when the range is taken.
//
// What exists now: the reservation, committing zeroed plain regions, copying bytes in, and the
// default regions of cpu/layout.h that the CPU checks of phase 3 need. Not built yet, by design:
// views of shared pages (arena_map_view), CP15-driven TCM placement, VRAM bank remapping.

#include <span>

#include "common/file.h"
#include "cpu/layout.h"
#include "install/rom.h"

namespace ndogs {

// Reserves the CPU's 4 GiB. Fails (Failure) naming what is in the way when the range is taken. Idempotent.
void arena_reserve(Cpu cpu);
bool arena_reserved(Cpu cpu);
void arena_release(Cpu cpu);  // gives the reservation and everything committed in it back (tests, tool exit)

// Commits a range as zeroed read/write memory (page granular: the range is widened to whole pages).
// Idempotent over already committed pages.
void arena_commit(Cpu cpu, u32 address, u32 size);
// Commits the plain regions of layout::kRegions that belong to the CPU.
void arena_commit_defaults(Cpu cpu);

// The host pointer for a guest address: base + address. No check: the address must be committed.
inline u8* arena_ptr(Cpu cpu, u32 address) {
    return reinterpret_cast<u8*>((cpu == Cpu::arm9 ? layout::kArm9Base : layout::kArm7Base) + address);
}

// Copies bytes into committed guest memory.
void arena_write(Cpu cpu, u32 address, std::span<const u8> bytes);

}  // namespace ndogs
