#include "system/hostmem.h"

#include <algorithm>
#include <cstring>

#include "cpu/arena.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <memoryapi.h>
#pragma comment(lib, "onecore.lib")
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace ndogs {

namespace {

int index_of(Cpu cpu) { return cpu == Cpu::arm9 ? 0 : 1; }

#ifdef _WIN32

HANDLE section_of(void* p) { return static_cast<HANDLE>(p); }

// The placeholder or allocation at `at`: its base and size, or false when the page is not reserved.
bool query(u8* at, u8*& allocation_base, u64& region_size, DWORD& state) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(at, &info, sizeof info)) return false;
    allocation_base = static_cast<u8*>(info.AllocationBase);
    region_size = info.RegionSize;
    state = info.State;
    return true;
}

// Makes [at, at + size) exactly one placeholder: splits it out of the placeholder around it when that one is bigger.
void isolate(u8* at, u64 size, const char* what) {
    u8* base = nullptr;
    u64 region = 0;
    DWORD state = 0;
    if (!query(at, base, region, state) || state != MEM_RESERVE) fail("{}: 0x{:x} is not a reserved placeholder (state 0x{:x})", what, reinterpret_cast<u64>(at), state);
    if (base == at && region == size) return;
    if (!VirtualFree(at, size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) fail("{}: cannot split the placeholder at 0x{:x}+0x{:x} (Windows error {})", what, reinterpret_cast<u64>(at), size, GetLastError());
}

#endif

}  // namespace

HostMemory::HostMemory() {
#ifdef _WIN32
    section_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, phys::kTotal, nullptr);
    if (!section_) fail("cannot create the {} KiB of DS memory (Windows error {})", phys::kTotal / 1024, GetLastError());
    base_ = static_cast<u8*>(MapViewOfFile(section_of(section_), FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!base_) {
        const DWORD error = GetLastError();
        CloseHandle(section_of(section_));
        fail("cannot map the DS memory into the process (Windows error {})", error);
    }
#else
    const int fd = memfd_create("nintendogs-ds-memory", 0);
    if (fd < 0 || ftruncate(fd, phys::kTotal) != 0) {
        if (fd >= 0) close(fd);
        fail("cannot create the {} KiB of DS memory", phys::kTotal / 1024);
    }
    section_ = reinterpret_cast<void*>(static_cast<intptr_t>(fd));
    void* p = mmap(nullptr, phys::kTotal, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        close(fd);
        fail("cannot map the DS memory into the process");
    }
    base_ = static_cast<u8*>(p);
#endif
    std::memset(base_ + phys::kEmptySlot, 0xFF, phys::kEmptySlotSize);
    std::memset(base_ + phys::kBiosArea, 0xFF, phys::kBiosAreaSize);
}

void HostMemory::unmap_all() {
    for (int i = 0; i < 2; ++i) {
        const Cpu cpu = i == 0 ? Cpu::arm9 : Cpu::arm7;
        if (arena_reserved(cpu)) {
            for (const View& v : views_[i]) {
#ifdef _WIN32
                UnmapViewOfFile2(GetCurrentProcess(), arena_ptr(cpu, v.guest), MEM_PRESERVE_PLACEHOLDER);
#else
                mmap(arena_ptr(cpu, v.guest), v.size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
#endif
            }
        }
        views_[i].clear();
    }
}

HostMemory::~HostMemory() {
    unmap_all();
#ifdef _WIN32
    if (base_) UnmapViewOfFile(base_);
    if (section_) CloseHandle(section_of(section_));
#else
    if (base_) munmap(base_, phys::kTotal);
    close(static_cast<int>(reinterpret_cast<intptr_t>(section_)));
#endif
}

std::vector<View> HostMemory::zone(Cpu cpu, u32 begin, u32 end) const {
    std::vector<View> out;
    for (const View& v : views_[index_of(cpu)])
        if (v.guest >= begin && v.guest < end) out.push_back(v);
    return out;
}

u32 HostMemory::protected_offset(u64 host) const {
    if (!protected_count_) return phys::kTotal;
    u64 offset = host - reinterpret_cast<u64>(base_);
    if (offset >= phys::kTotal) {
        for (int c = 0; c < 2; ++c) {
            const u64 guest = host - reinterpret_cast<u64>(arena_ptr(c == 0 ? Cpu::arm9 : Cpu::arm7, 0));
            if (guest >= (1ull << 32)) continue;
            for (const View& v : views_[c]) {
                if (guest - v.guest >= v.size) continue;
                offset = v.offset + (guest - v.guest);
                break;
            }
            break;
        }
    }
    return offset < phys::kTotal && protected_[offset / 4096] ? static_cast<u32>(offset) : phys::kTotal;
}

bool HostMemory::physical_protected_supported() const {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

// Protects the pages of the section in [offset, offset + size) in each view that shows them and in the host's own mapping.
void HostMemory::apply_protection(u32 offset, u32 size, bool no_access) {
#ifdef _WIN32
    DWORD old = 0;
    for (int c = 0; c < 2; ++c)
        for (const View& v : views_[c]) {
            const u32 lo = std::max(offset, v.offset), hi = std::min<u64>(static_cast<u64>(offset) + size, static_cast<u64>(v.offset) + v.size);
            if (lo >= hi) continue;
            if (!VirtualProtect(arena_ptr(c == 0 ? Cpu::arm9 : Cpu::arm7, v.guest + (lo - v.offset)), hi - lo, no_access ? PAGE_NOACCESS : (v.writable ? PAGE_READWRITE : PAGE_READONLY), &old))
                fail("cannot change the protection of a view at 0x{:08x} (Windows error {})", v.guest + (lo - v.offset), GetLastError());
        }
    if (!VirtualProtect(base_ + offset, size, no_access ? PAGE_NOACCESS : PAGE_READWRITE, &old)) fail("cannot change the protection of the host's mapping at 0x{:x} (Windows error {})", offset, GetLastError());
#else
    (void)offset, (void)size, (void)no_access;
#endif
}

bool HostMemory::protect_physical(u32 offset, u32 size, bool no_access) {
    if (!physical_protected_supported()) return false;
    if ((offset & 0xFFF) || (size & 0xFFF) || static_cast<u64>(offset) + size > phys::kTotal) fail("protect_physical: 0x{:x}+0x{:x} is not page aligned or reaches past the DS memory", offset, size);
    // Only the pages whose state changes are touched, in runs.
    u32 first = offset / 4096;
    const u32 last = (offset + size) / 4096;
    while (first < last) {
        if (protected_[first] == no_access) { ++first; continue; }
        u32 end = first;
        while (end < last && protected_[end] != no_access) ++end;
        apply_protection(first * 4096, (end - first) * 4096, no_access);
        for (u32 p = first; p < end; ++p) protected_[p] = no_access;
        protected_count_ = static_cast<u32>(protected_count_ + (no_access ? 1 : -1) * static_cast<s32>(end - first));
        first = end;
    }
    return true;
}

bool HostMemory::step_over_ignored_store(void* exception_pointers) {
#ifdef _WIN32
    constexpr DWORD kTrapFlag = 0x100;   // EFLAGS.TF: an exception after the next instruction
    const auto* info = static_cast<PEXCEPTION_POINTERS>(exception_pointers);
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    DWORD old = 0;
    if (record.ExceptionCode == static_cast<DWORD>(EXCEPTION_SINGLE_STEP) && stepping_.size) {
        std::memset(base_ + stepping_.offset, 0xFF, stepping_.size);
        VirtualProtect(arena_ptr(stepping_cpu_, stepping_.guest), stepping_.size, PAGE_READONLY, &old);
        stepping_ = {};
        return true;
    }
    if (record.ExceptionCode != static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) || record.ExceptionInformation[0] != 1 || stepping_.size) return false;
    for (int c = 0; c < 2; ++c) {
        const Cpu cpu = c == 0 ? Cpu::arm9 : Cpu::arm7;
        const u64 guest = record.ExceptionInformation[1] - reinterpret_cast<u64>(arena_ptr(cpu, 0));
        for (const View& v : views_[c]) {
            if (!v.ignores_stores || guest < v.guest || guest - v.guest >= v.size) continue;
            if (!VirtualProtect(arena_ptr(cpu, v.guest), v.size, PAGE_READWRITE, &old)) return false;
            stepping_ = v, stepping_cpu_ = cpu;
            info->ContextRecord->EFlags |= kTrapFlag;
            return true;
        }
    }
#else
    (void)exception_pointers;
#endif
    return false;
}

void HostMemory::set_zone(Cpu cpu, u32 begin, u32 end, const std::vector<View>& views) {
    if (!arena_reserved(cpu)) fail("set_zone: the {} address space is not reserved", cpu_name(cpu));
    if (begin & 0xFFF || end & 0xFFF || end <= begin) fail("set_zone: the range 0x{:08x}-0x{:08x} is not page aligned", begin, end);
    u32 at = begin;
    for (const View& v : views) {
        if (v.guest < at || v.size == 0 || (v.guest & 0xFFF) || (v.size & 0xFFF) || (v.offset & 0xFFF) || static_cast<u64>(v.guest) + v.size > end)
            fail("set_zone: the view 0x{:08x}+0x{:x} does not fit the zone 0x{:08x}-0x{:08x} in order", v.guest, v.size, begin, end);
        if (static_cast<u64>(v.offset) + v.size > phys::kTotal) fail("set_zone: the view 0x{:08x}+0x{:x} reaches past the DS memory", v.guest, v.size);
        at = v.guest + v.size;
    }
    std::vector<View>& current = views_[index_of(cpu)];
    const std::vector<View> old = zone(cpu, begin, end);
    if (old == views) return;

#ifdef _WIN32
    const HANDLE process = GetCurrentProcess();
    u8* const zone_begin = arena_ptr(cpu, begin);
    const u64 zone_size = static_cast<u64>(end) - begin;
    for (const View& v : old)
        if (!UnmapViewOfFile2(process, arena_ptr(cpu, v.guest), MEM_PRESERVE_PLACEHOLDER)) fail("cannot unmap the view at 0x{:08x} of the {} space (Windows error {})", v.guest, cpu_name(cpu), GetLastError());
    // The zone becomes one placeholder again: first cut it out of whatever placeholder surrounds it (once: the cuts stay), then merge the
    // pieces the unmapped views left.
    {
        u8* base = nullptr;
        u64 region = 0;
        DWORD state = 0;
        if (!query(zone_begin, base, region, state) || state != MEM_RESERVE) fail("the {} space at 0x{:08x} is not reserved", cpu_name(cpu), begin);
        if (base < zone_begin || (base == zone_begin && region > zone_size)) {
            if (!VirtualFree(zone_begin, zone_size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) fail("cannot cut the zone 0x{:08x}-0x{:08x} out of the {} space (Windows error {})", begin, end, cpu_name(cpu), GetLastError());
            query(zone_begin, base, region, state);
        }
        if (!(base == zone_begin && region == zone_size) && !VirtualFree(zone_begin, zone_size, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS))
            fail("cannot merge the pieces of the zone 0x{:08x}-0x{:08x} of the {} space (Windows error {})", begin, end, cpu_name(cpu), GetLastError());
    }
    for (const View& v : views) {
        isolate(arena_ptr(cpu, v.guest), v.size, "set_zone");
        // A view mapped read only cannot be made writable later, not even for one instruction: one that ignores stores is mapped writable and then protected.
        void* mapped = MapViewOfFile3(section_of(section_), process, arena_ptr(cpu, v.guest), v.offset, v.size, MEM_REPLACE_PLACEHOLDER, v.writable || v.ignores_stores ? PAGE_READWRITE : PAGE_READONLY, nullptr, 0);
        if (!mapped) fail("cannot map 0x{:x} bytes at 0x{:08x} of the {} space (Windows error {})", v.size, v.guest, cpu_name(cpu), GetLastError());
        DWORD writable = 0;
        if (v.ignores_stores && !VirtualProtect(mapped, v.size, PAGE_READONLY, &writable)) fail("cannot protect the view at 0x{:08x} of the {} space (Windows error {})", v.guest, cpu_name(cpu), GetLastError());
        ++map_calls_;
    }
#else
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(section_));
    for (const View& v : old) {
        void* p = mmap(arena_ptr(cpu, v.guest), v.size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
        if (p == MAP_FAILED) fail("cannot unmap the view at 0x{:08x} of the {} space", v.guest, cpu_name(cpu));
    }
    for (const View& v : views) {
        void* p = mmap(arena_ptr(cpu, v.guest), v.size, v.writable ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED | MAP_FIXED, fd, v.offset);
        if (p == MAP_FAILED) fail("cannot map 0x{:x} bytes at 0x{:08x} of the {} space", v.size, v.guest, cpu_name(cpu));
        ++map_calls_;
    }
#endif
    current.erase(std::remove_if(current.begin(), current.end(), [&](const View& v) { return v.guest >= begin && v.guest < end; }), current.end());
    current.insert(current.end(), views.begin(), views.end());
    std::sort(current.begin(), current.end(), [](const View& a, const View& b) { return a.guest < b.guest; });
    // New views show protected pages as inaccessible too.
    if (protected_count_)
        for (const View& v : views) {
            u32 p = v.offset / 4096;
            const u32 last = (v.offset + v.size) / 4096;
            while (p < last) {
                if (!protected_[p]) { ++p; continue; }
                u32 q = p;
                while (q < last && protected_[q]) ++q;
#ifdef _WIN32
                DWORD old = 0;
                if (!VirtualProtect(arena_ptr(cpu, v.guest + (p * 4096 - v.offset)), (q - p) * 4096, PAGE_NOACCESS, &old)) fail("cannot protect a new view at 0x{:08x} (Windows error {})", v.guest, GetLastError());
#endif
                p = q;
            }
        }
}

}  // namespace ndogs
