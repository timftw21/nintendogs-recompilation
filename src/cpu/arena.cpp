#include "cpu/arena.h"

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#include <memoryapi.h>
#pragma comment(lib, "onecore.lib")
#else
#include <sys/mman.h>
#endif

namespace ndogs {

namespace {

constexpr u64 kPageSize = 0x1000;
bool g_reserved[2] = {false, false};

int index_of(Cpu cpu) { return cpu == Cpu::arm9 ? 0 : 1; }
u64 base_of(Cpu cpu) { return cpu == Cpu::arm9 ? layout::kArm9Base : layout::kArm7Base; }
u64 page_down(u64 v) { return v & ~(kPageSize - 1); }
u64 page_up(u64 v) { return (v + kPageSize - 1) & ~(kPageSize - 1); }

#ifdef _WIN32
// Splitting a placeholder leaves both neighbours reserved; a committed piece can later be replaced by
// a view independently, at page granularity (step 3).
bool isolate_placeholder(u64 at, u64 bytes) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) || info.State != MEM_RESERVE || info.AllocationProtect != PAGE_NOACCESS) return false;
    if (reinterpret_cast<u64>(info.AllocationBase) == at && info.RegionSize == bytes) return true;
    return VirtualFree(reinterpret_cast<void*>(at), bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != FALSE;
}

// The first thing inside [base, base + size) that is not free, for the message of a failed reservation.
std::string culprit(u64 base, u64 size) {
    for (u64 at = base; at < base + size;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) == 0) break;
        if (info.State != MEM_FREE)
            return std::format("0x{:x}+0x{:x} is {} memory ({})", reinterpret_cast<u64>(info.BaseAddress), static_cast<u64>(info.RegionSize),
                               info.Type == MEM_IMAGE ? "image" : info.Type == MEM_MAPPED ? "mapped" : "private", info.State == MEM_RESERVE ? "reserved" : "committed");
        at = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
    }
    return "nothing found in the range (the reservation itself failed)";
}
#endif

void check_inside(u32 address, u32 size, const char* what) {
    if (size == 0 || static_cast<u64>(address) + size > layout::kSpace) fail("{}: range 0x{:x}+0x{:x} is outside the 4 GiB address space", what, address, size);
}

}  // namespace

bool arena_reserved(Cpu cpu) { return g_reserved[index_of(cpu)]; }

void arena_reserve(Cpu cpu) {
    if (g_reserved[index_of(cpu)]) return;
    const u64 base = base_of(cpu);
#ifdef _WIN32
    void* p = VirtualAlloc2(GetCurrentProcess(), reinterpret_cast<void*>(base), layout::kSpace, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0);
    if (p != reinterpret_cast<void*>(base)) {
        const DWORD error = GetLastError();
        if (p) VirtualFree(p, 0, MEM_RELEASE);
        fail("cannot reserve the {} address space at 0x{:x} (4 GiB): the range is taken or unavailable (Windows error {}); {}", cpu_name(cpu), base, error, culprit(base, layout::kSpace));
    }
#else
    void* p = mmap(reinterpret_cast<void*>(base), layout::kSpace, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != reinterpret_cast<void*>(base)) {
        if (p != MAP_FAILED) munmap(p, layout::kSpace);
        fail("cannot reserve the {} address space at 0x{:x} (4 GiB): the range is taken or unavailable", cpu_name(cpu), base);
    }
#endif
    g_reserved[index_of(cpu)] = true;
}

void arena_release(Cpu cpu) {
    if (!g_reserved[index_of(cpu)]) return;
    const u64 base = base_of(cpu);
#ifdef _WIN32
    // Every piece is its own allocation after commits: free them one by one.
    for (u64 at = base; at < base + layout::kSpace;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) == 0) break;
        const u64 next = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
        if (info.State != MEM_FREE && reinterpret_cast<u64>(info.AllocationBase) == reinterpret_cast<u64>(info.BaseAddress)) {
            if (info.State == MEM_COMMIT) VirtualFree(info.BaseAddress, 0, MEM_RELEASE);
            else VirtualFree(info.BaseAddress, 0, MEM_RELEASE);
        }
        at = next;
    }
    // A placeholder remainder is released the same way; sweep again for what the first pass left.
    for (u64 at = base; at < base + layout::kSpace;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info) == 0) break;
        const u64 next = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
        if (info.State != MEM_FREE) VirtualFree(info.BaseAddress, 0, MEM_RELEASE);
        at = next;
    }
#else
    munmap(reinterpret_cast<void*>(base), layout::kSpace);
#endif
    g_reserved[index_of(cpu)] = false;
}

void arena_commit(Cpu cpu, u32 address, u32 size) {
    check_inside(address, size, "arena_commit");
    if (!g_reserved[index_of(cpu)]) fail("arena_commit: the {} address space is not reserved", cpu_name(cpu));
    const u64 begin = base_of(cpu) + page_down(address), end = base_of(cpu) + page_up(static_cast<u64>(address) + size);
#ifdef _WIN32
    for (u64 at = begin; at < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) fail("cannot query guest memory at 0x{:x}", at);
        const u64 bytes = std::min(end, reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize) - at;
        if (info.State == MEM_RESERVE && info.AllocationProtect == PAGE_NOACCESS) {
            if (!isolate_placeholder(at, bytes) ||
                !VirtualAlloc2(GetCurrentProcess(), reinterpret_cast<void*>(at), bytes, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0))
                fail("cannot reserve guest storage at 0x{:x} (Windows error {})", at, GetLastError());
            if (!VirtualAlloc(reinterpret_cast<void*>(at), bytes, MEM_COMMIT, PAGE_READWRITE)) fail("cannot commit guest storage at 0x{:x} (Windows error {})", at, GetLastError());
        }  // else: already committed (or a view), which is what the caller wants
        at += bytes;
    }
#else
    if (mprotect(reinterpret_cast<void*>(begin), end - begin, PROT_READ | PROT_WRITE) != 0) fail("cannot commit guest memory 0x{:x}+0x{:x}", begin, end - begin);
#endif
}

void arena_commit_defaults(Cpu cpu) {
    const int want = cpu == Cpu::arm9 ? 9 : 7;
    for (const layout::Region& r : layout::kRegions)
        if (r.cpu == want && r.backing == layout::Backing::plain) arena_commit(cpu, r.base, r.size);
}

void arena_write(Cpu cpu, u32 address, std::span<const u8> bytes) {
    if (bytes.empty()) return;
    check_inside(address, static_cast<u32>(bytes.size()), "arena_write");
    std::memcpy(arena_ptr(cpu, address), bytes.data(), bytes.size());
}

}  // namespace ndogs
