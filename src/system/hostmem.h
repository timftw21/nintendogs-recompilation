#pragma once
// The DS's physical memories and the views of them in each CPU's 4 GiB address space (DESIGN.txt section 2).
//
// All physical memory lives in one backing section (a pagefile-backed file mapping on Windows, a memfd on Linux), laid out below.
// Each CPU's address space (cpu/arena.h reserves it) holds *views* of that section: a view is a run of pages of one CPU's space that
// show a run of the section. Mirrors are several views of the same pages; remapping shared WRAM or a VRAM bank is replacing views.
// Loads and stores in generated code are plain host accesses, so a mirror must be a real view: nothing is translated at run time.
//
// The host maps at 4 KiB granularity (tested on Windows 11: placeholders split at page size and a view may start at any page of the
// section), which is the finest the DS needs: palette and OAM are 2 KiB, so each fills half of a 4 KiB page and the second half is
// not a mirror of the first (knowledge/README.md, open items).

#include <vector>

#include "common/bytes.h"
#include "install/rom.h"

namespace ndogs {

// Offsets into the backing section.
namespace phys {
inline constexpr u32 kMainRam = 0x000000, kMainRamSize = 0x400000;
inline constexpr u32 kSharedWram = 0x400000, kSharedWramSize = 0x8000;
inline constexpr u32 kArm7Wram = 0x408000, kArm7WramSize = 0x10000;
inline constexpr u32 kItcm = 0x418000, kItcmSize = 0x8000;
inline constexpr u32 kDtcm = 0x420000, kDtcmSize = 0x4000;
// VRAM banks A-I back to back: A 128K, B 128K, C 128K, D 128K, E 64K, F 16K, G 16K, H 32K, I 16K.
inline constexpr u32 kVram = 0x424000, kVramSize = 0xA4000;
inline constexpr u32 kBankOffset[9] = {0x00000, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xA0000};
inline constexpr u32 kBankSize[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
inline constexpr u32 kPalette = 0x4C8000, kPaletteSize = 0x1000;  // 2 KiB in use (engine A 1 KiB, engine B 1 KiB)
inline constexpr u32 kOam = 0x4C9000, kOamSize = 0x1000;          // 2 KiB in use
inline constexpr u32 kEmptySlot = 0x4CA000, kEmptySlotSize = 0x10000;  // 0xFF: what an empty GBA slot reads
inline constexpr u32 kBiosArea = 0x4DA000, kBiosAreaSize = 0x4000;  // 0xFF: what the ARM7's BIOS reads for code outside it
inline constexpr u32 kTotal = 0x4DE000;
}  // namespace phys

// One view: `size` bytes of the CPU's space starting at `guest` show the section from `offset`.
struct View {
    u32 guest = 0, size = 0, offset = 0;
    bool writable = true;
    bool ignores_stores = false;   // read only, and a store does nothing (step_over_ignored_store); a store to any other read-only view stops the run
    bool operator==(const View& o) const = default;
};

class HostMemory {
public:
    HostMemory();
    ~HostMemory();
    HostMemory(const HostMemory&) = delete;
    HostMemory& operator=(const HostMemory&) = delete;

    // The host's own mapping of the whole section: physical memory as the devices and the loader see it, whatever the CPUs map.
    u8* physical(u32 offset = 0) const { return base_ + offset; }

    // Makes [begin, end) of `cpu`'s space show exactly `views` (sorted, inside the range, page aligned) and nothing else: every other page
    // of the range is reserved and not accessible. Does nothing when the range already looks like that. The address space must be
    // reserved (arena_reserve). Fails, naming the range, when the host refuses.
    void set_zone(Cpu cpu, u32 begin, u32 end, const std::vector<View>& views);

    // Views currently in [begin, end) of `cpu`, sorted.
    std::vector<View> zone(Cpu cpu, u32 begin, u32 end) const;

    // Unmaps every view of both CPUs (back to placeholders), so that the address spaces can be released.
    void unmap_all();

    // Makes the pages of [offset, offset + size) of the section (4 KiB aligned) inaccessible in every view of both CPUs and in the host's own mapping, or accessible again. The
    // protection follows the pages: views that set_zone maps later are protected too. An access to a protected page faults; whoever installed the fault handler (system/
    // video_system.cpp: captured display pages the GPU still owns) lifts the protection and lets the access go on. Windows only: elsewhere this does nothing and returns false.
    bool protect_physical(u32 offset, u32 size, bool no_access);
    bool physical_protected_supported() const;
    u32 protected_offset(u64 host) const;  // phys::kTotal for an unrelated fault
    u32 protected_pages() const { return protected_count_; }

    // For the host's fault handler, given the EXCEPTION_POINTERS of any exception: a store to a view that ignores stores is let through for the one instruction that makes it (the
    // processor steps over it with the pages writable), then the view has its contents and its protection back. True when the exception was one of the two this takes: the guest goes on.
    // Windows only: elsewhere such a view is just read only.
    bool step_over_ignored_store(void* exception_pointers);

    u64 map_calls() const { return map_calls_; }

private:
    u8* base_ = nullptr;
    void* section_ = nullptr;  // the section handle (Windows) or the memfd (POSIX, stored as an integer)
    std::vector<View> views_[2];  // current views per CPU, sorted by guest address
    u64 map_calls_ = 0;
    std::vector<bool> protected_ = std::vector<bool>(phys::kTotal / 4096, false);   // pages of the section currently inaccessible
    u32 protected_count_ = 0;
    View stepping_;           // the view whose store is being stepped over (size 0: none)
    Cpu stepping_cpu_ = Cpu::arm7;
    void apply_protection(u32 offset, u32 size, bool no_access);
};

}  // namespace ndogs
