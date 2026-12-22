#include "cpu/unicorn_oracle.h"

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ndogs {

namespace uc {

namespace {

// A function pointer from a library symbol (a plain cast between the two is not portable C++).
template <class F>
F symbol(void* library, const char* name) {
    void* address = nullptr;
#ifdef _WIN32
    address = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
    address = dlsym(library, name);
#endif
    if (!address) fail("the Unicorn library does not export {}: it is not Unicorn 2.1.4 (run third_party/unicorn/build.cmd)", name);
    F function;
    static_assert(sizeof function == sizeof address);
    std::memcpy(&function, &address, sizeof function);
    return function;
}

}  // namespace

fs::path library_path(const fs::path& local) {
#ifdef _WIN32
    return local / "unicorn" / "unicorn.dll";
#else
    return local / "unicorn" / "libunicorn.so";
#endif
}

const Api& load_api(const fs::path& path) {
    static Api api;
    static bool loaded = false;
    if (loaded) return api;
    if (!fs::exists(path)) fail("Unicorn is not built: {} is missing; run third_party/unicorn/build.cmd (third_party\\unicorn\\build.cmd on Windows)", display(path));
#ifdef _WIN32
    void* library = LoadLibraryW(fs::absolute(path).c_str());  // by full path, so no other copy is found
#else
    void* library = dlopen(fs::absolute(path).c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
    if (!library) fail("cannot load {}: run third_party/unicorn/build.cmd again", display(path));
    api.version = symbol<decltype(api.version)>(library, "uc_version");
    unsigned major = 0, minor = 0;
    api.release = api.version(&major, &minor);
    if (api.release != 0x020104ff) {
#ifdef _WIN32
        FreeLibrary(static_cast<HMODULE>(library));
#else
        dlclose(library);
#endif
        fail("{} has Unicorn version 0x{:08x}; expected 2.1.4 final", display(path), api.release);
    }
    api.open = symbol<decltype(api.open)>(library, "uc_open");
    api.close = symbol<decltype(api.close)>(library, "uc_close");
    api.query = symbol<decltype(api.query)>(library, "uc_query");
    api.ctl = symbol<decltype(api.ctl)>(library, "uc_ctl");
    api.strerror = symbol<decltype(api.strerror)>(library, "uc_strerror");
    api.reg_write_batch = symbol<decltype(api.reg_write_batch)>(library, "uc_reg_write_batch");
    api.reg_read_batch = symbol<decltype(api.reg_read_batch)>(library, "uc_reg_read_batch");
    api.mem_map = symbol<decltype(api.mem_map)>(library, "uc_mem_map");
    api.mem_unmap = symbol<decltype(api.mem_unmap)>(library, "uc_mem_unmap");
    api.mmio_map = symbol<decltype(api.mmio_map)>(library, "uc_mmio_map");
    api.mem_read = symbol<decltype(api.mem_read)>(library, "uc_mem_read");
    api.mem_write = symbol<decltype(api.mem_write)>(library, "uc_mem_write");
    api.emu_start = symbol<decltype(api.emu_start)>(library, "uc_emu_start");
    api.emu_stop = symbol<decltype(api.emu_stop)>(library, "uc_emu_stop");
    api.hook_add = symbol<decltype(api.hook_add)>(library, "uc_hook_add");
    api.hook_del = symbol<decltype(api.hook_del)>(library, "uc_hook_del");
    loaded = true;
    return api;
}

}  // namespace uc

Oracle::Oracle(const fs::path& library, u32 cpu) : api_(uc::load_api(library)) {
    int error = api_.open(uc::kArchArm, uc::kModeArm, &engine_);
    if (error != uc::kErrOk) fail("Unicorn: uc_open failed: {}", api_.strerror(error));
    // The CPU model has to be chosen before the engine starts.
    error = api_.ctl(engine_, uc::kCtlWriteCpuModel, cpu == 9 ? uc::kCpuArm946 : uc::kCpuTi925t);
    if (error != uc::kErrOk) {
        api_.close(engine_);
        fail("Unicorn: cannot select the {} model: {}", cpu == 9 ? "ARM946" : "TI925T", api_.strerror(error));
    }
}

Oracle::~Oracle() {
    if (engine_) api_.close(engine_);
}

void Oracle::map(u32 address, u32 size) {
    if (!size) return;
    if (static_cast<u64>(address) + size > (1ull << 32)) fail("Unicorn: mapping 0x{:x}+0x{:x} exceeds 4 GiB", address, size);
    const u64 begin = address & ~0xFFFull, end = (static_cast<u64>(address) + size + 0xFFF) & ~0xFFFull;
    auto have = [&](u64 page) {
        for (const auto& [first, last] : mapped_)
            if (page >= first && page < last) return true;
        return false;
    };
    // Skipping what is mapped: the ranges the checks ask for overlap (a code window beside a data window). Each run in one piece: the model numbers its sections below
    // the target page size (1 KiB on these cores), and main RAM in single pages uses those numbers up, after which I/O loads read zeros without asking (map_io).
    for (u64 page = begin; page < end;) {
        u64 stop = page;
        while (stop < end && !have(stop)) stop += 0x1000;
        if (stop == page) {
            page += 0x1000;
            continue;
        }
        const int error = api_.mem_map(engine_, page, stop - page, uc::kProtAll);
        if (error != uc::kErrOk) fail("Unicorn: cannot map 0x{:x}+0x{:x}: {}", page, stop - page, api_.strerror(error));
        if (!mapped_.empty() && mapped_.back().second == page) mapped_.back().second = stop;
        else mapped_.emplace_back(page, stop);
        page = stop;
    }
}

void Oracle::map_io(u32 address, u32 size, IoHandler& io) {
    if (io_) fail("Unicorn: only one I/O range is supported");
    io_ = &io;
    io_base_ = address;
    const int error = api_.mmio_map(engine_, address, size, &Oracle::on_io_read, this, &Oracle::on_io_write, this);
    if (error != uc::kErrOk) fail("Unicorn: cannot map the I/O range 0x{:x}+0x{:x}: {}", address, size, api_.strerror(error));
}

uint64_t Oracle::on_io_read(void*, uint64_t offset, unsigned size, void* user) {
    Oracle& self = *static_cast<Oracle*>(user);
    return self.io_->read(self.io_base_ + static_cast<u32>(offset), size);
}

void Oracle::on_io_write(void*, uint64_t offset, unsigned size, uint64_t value, void* user) {
    Oracle& self = *static_cast<Oracle*>(user);
    self.io_->write(self.io_base_ + static_cast<u32>(offset), size, static_cast<u32>(value));
}

void Oracle::write(u32 address, const void* bytes, u32 size) {
    const int error = api_.mem_write(engine_, address, bytes, size);
    if (error != uc::kErrOk) fail("Unicorn: cannot write 0x{:x}+0x{:x}: {}", address, size, api_.strerror(error));
}

void Oracle::invalidate_code(u32 address, u32 size) {
    const int error = api_.ctl(engine_, uc::kCtlWriteRemoveCache, static_cast<uint64_t>(address), static_cast<uint64_t>(address) + size);
    if (error != uc::kErrOk) fail("Unicorn: cannot drop translated code at 0x{:x}: {}", address, api_.strerror(error));
}

void Oracle::flush_translations() {
    const int error = api_.ctl(engine_, uc::kCtlWriteFlushTranslations);
    if (error != uc::kErrOk) fail("Unicorn: cannot flush translated code: {}", api_.strerror(error));
}

void Oracle::read(u32 address, void* bytes, u32 size) {
    const int error = api_.mem_read(engine_, address, bytes, size);
    if (error != uc::kErrOk) fail("Unicorn: cannot read 0x{:x}+0x{:x}: {}", address, size, api_.strerror(error));
}

namespace {

// Writes `count` registers (ids, values) in one call.
void put(const uc::Api& api, void* engine, const int* ids, const u32* values, int count) {
    void* pointers[40];
    for (int i = 0; i < count; ++i) pointers[i] = const_cast<u32*>(&values[i]);
    const int error = api.reg_write_batch(engine, ids, pointers, count);
    if (error != uc::kErrOk) fail("Unicorn: cannot write registers: {}", api.strerror(error));
}

void get(const uc::Api& api, void* engine, const int* ids, u32* values, int count) {
    void* pointers[40];
    for (int i = 0; i < count; ++i) pointers[i] = &values[i];
    const int error = api.reg_read_batch(engine, ids, pointers, count);
    if (error != uc::kErrOk) fail("Unicorn: cannot read registers: {}", api.strerror(error));
}

void put_one(const uc::Api& api, void* engine, int id, u32 value) { put(api, engine, &id, &value, 1); }
u32 get_one(const uc::Api& api, void* engine, int id) {
    u32 value = 0;
    get(api, engine, &id, &value, 1);
    return value;
}

}  // namespace

void Oracle::write_state(const ArchState& s, bool full) {
    const u32 target = s.cpsr;
    if (full) {
        // Every bank through its own mode: the CPSR write swaps the banked registers in. T stays clear while switching.
        for (int k = 0; k < kBankCount; ++k) {
            put_one(api_, engine_, uc::kRegCpsr, kBankModes[k] | kCpsrI | kCpsrF);
            int ids[16];
            u32 values[16];
            int n = 0;
            const u32* set = k == 1 ? s.fiq_r8_12 : s.usr_r8_12;
            if (k == 0 || k == 1)
                for (int i = 0; i < 5; ++i) {
                    ids[n] = uc::kRegR0 + 8 + i;
                    values[n++] = set[i];
                }
            ids[n] = uc::kRegSp;
            values[n++] = s.sp[k];
            ids[n] = uc::kRegLr;
            values[n++] = s.lr[k];
            if (k != 0) {
                ids[n] = uc::kRegSpsr;
                values[n++] = s.spsr[k];
            }
            put(api_, engine_, ids, values, n);
        }
        put_one(api_, engine_, uc::kRegCpsr, target);
    } else {
        // Only the running mode: its CPSR first (the mode switch must not clobber the registers written next).
        put_one(api_, engine_, uc::kRegCpsr, target);
        const u32 mode = target & kModeMask;
        const int bank = bank_index(mode);
        int ids[16];
        u32 values[16];
        int n = 0;
        const u32* set = mode == kModeFiq ? s.fiq_r8_12 : s.usr_r8_12;
        for (int i = 0; i < 5; ++i) {
            ids[n] = uc::kRegR0 + 8 + i;
            values[n++] = set[i];
        }
        ids[n] = uc::kRegSp;
        values[n++] = s.sp[bank];
        ids[n] = uc::kRegLr;
        values[n++] = s.lr[bank];
        if (bank != 0) {
            ids[n] = uc::kRegSpsr;
            values[n++] = s.spsr[bank];
        }
        put(api_, engine_, ids, values, n);
    }
    int ids[8];
    u32 values[8];
    for (int i = 0; i < 8; ++i) {
        ids[i] = uc::kRegR0 + i;
        values[i] = s.r[i];
    }
    put(api_, engine_, ids, values, 8);
}

void Oracle::read_state(ArchState& s, bool full) {
    const u32 target = get_one(api_, engine_, uc::kRegCpsr);
    s.cpsr = target;
    s.pc = get_one(api_, engine_, uc::kRegPc) | ((target & kCpsrT) ? 1u : 0u);
    int ids[8];
    u32 values[8];
    for (int i = 0; i < 8; ++i) ids[i] = uc::kRegR0 + i;
    get(api_, engine_, ids, values, 8);
    for (int i = 0; i < 8; ++i) s.r[i] = values[i];
    auto read_mode = [&](u32 mode_bits) {
        const u32 mode = mode_bits & kModeMask;
        const int bank = bank_index(mode);
        int rid[16];
        u32 rv[16];
        int n = 0;
        for (int i = 0; i < 5; ++i) rid[n++] = uc::kRegR0 + 8 + i;
        rid[n++] = uc::kRegSp;
        rid[n++] = uc::kRegLr;
        if (bank != 0) rid[n++] = uc::kRegSpsr;
        get(api_, engine_, rid, rv, n);
        u32* set = mode == kModeFiq ? s.fiq_r8_12 : s.usr_r8_12;
        for (int i = 0; i < 5; ++i) set[i] = rv[i];
        s.sp[bank] = rv[5];
        s.lr[bank] = rv[6];
        if (bank != 0) s.spsr[bank] = rv[7];
    };
    if (full) {
        for (int k = 0; k < kBankCount; ++k) {
            put_one(api_, engine_, uc::kRegCpsr, (target & ~kModeMask) | kBankModes[k]);
            read_mode(kBankModes[k]);
        }
        put_one(api_, engine_, uc::kRegCpsr, target);
    } else {
        read_mode(target);
    }
}

int Oracle::run(u32 begin, bool thumb, u32 until, u64 count) {
    return api_.emu_start(engine_, static_cast<uint64_t>(begin) | (thumb ? 1u : 0u), until ? until : ~0ull, 0, count);
}

int Oracle::run_instruction(u32 address, bool thumb, u32 size) {
    // Unicorn 2.1.4 decodes a Thumb BL/BLX pair as one instruction unless its
    // halfwords straddle a target page (translate.c, thumb_insn_is_16bit).
    size_t count = 1;
    if (thumb && size == 4) {
        size_t page = 0;
        const int error = api_.query(engine_, uc::kQueryPageSize, &page);
        if (error != uc::kErrOk || !page) fail("Unicorn: cannot query the target page size");
        if (address % page == page - 2) count = 2;
    }
    return run(address, thumb, 0, count);
}

std::string Oracle::version_text() const { return std::format("{}.{}.{}", api_.release >> 24, (api_.release >> 16) & 255, (api_.release >> 8) & 255); }
std::string Oracle::error_text(int code) const { return api_.strerror(code); }

void Oracle::on_access(void*, int type, uint64_t address, int size, int64_t, void* user) {
    Oracle& self = *static_cast<Oracle*>(user);
    if (size <= 0) return;
    if (type == uc::kMemWrite && self.sink_) self.sink_->push_back({static_cast<u32>(address), static_cast<u32>(size)});
    if (self.unaligned_ && size >= 2 && (address & (static_cast<uint64_t>(size) - 1)) != 0) *self.unaligned_ = true;
}

void Oracle::watch_accesses(std::vector<Range>* stores, bool* unaligned) {
    sink_ = stores;
    unaligned_ = unaligned;
    if (hook_ == 0 && (stores || unaligned)) {
        const int error = api_.hook_add(engine_, &hook_, uc::kHookMemRead | uc::kHookMemWrite, reinterpret_cast<void*>(&Oracle::on_access), this, 1, 0);
        if (error != uc::kErrOk) fail("Unicorn: cannot watch memory accesses: {}", api_.strerror(error));
    }
}

}  // namespace ndogs
