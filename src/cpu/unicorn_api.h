#pragma once
// The few Unicorn 2.1.4 declarations nintendogs-tool uses (DESIGN.txt sections 6 and 8: the independent ARM reference for
// the CPU checks).
//
// Unicorn is GPL-2.0 software. It is loaded at run time from data/local/unicorn/ (built by third_party/unicorn/build.cmd),
// never linked into nintendogs-tool or nintendogs, and its headers are not included here: the constants below are copied
// from its public headers (include/unicorn/unicorn.h and arm.h, API 2.1.4) and the loaded library's version is checked.

#include <cstddef>
#include <cstdint>

#include "common/file.h"

namespace ndogs::uc {

// Architecture and mode.
inline constexpr int kArchArm = 1;
inline constexpr int kModeArm = 0;
// uc_cpu_arm: the cores the DS has, as close as Unicorn gets. The ARM9 is an ARM946E-S (ARMv5TE: UC_CPU_ARM_946). The
// ARM7 is an ARM7TDMI (ARMv4T), which Unicorn has no model of; UC_CPU_ARM_TI925T is its ARMv4T model.
inline constexpr int kCpuArm946 = 1;
inline constexpr int kCpuTi925t = 18;
inline constexpr int kQueryPageSize = 2;  // UC_QUERY_PAGE_SIZE

// Memory permissions.
inline constexpr uint32_t kProtRead = 1, kProtWrite = 2, kProtExec = 4, kProtAll = 7;

// uc_err values that matter to the harness (0 is success).
inline constexpr int kErrOk = 0;
inline constexpr int kErrReadUnmapped = 6, kErrWriteUnmapped = 7, kErrFetchUnmapped = 8, kErrInsnInvalid = 10;
inline constexpr int kErrWriteProt = 12, kErrReadProt = 13, kErrFetchProt = 14, kErrException = 21;

// uc_ctl: UC_CTL_WRITE(UC_CTL_CPU_MODEL, 1).
inline constexpr int kCtlWriteCpuModel = 7 | (1 << 26) | (1 << 30);
// uc_ctl: UC_CTL_WRITE(UC_CTL_TB_REMOVE_CACHE, 2): forget the translated blocks of an address range (code that was written over).
inline constexpr int kCtlWriteRemoveCache = 9 | (2 << 26) | (1 << 30);

// uc_ctl: UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0): forget every translated block.
inline constexpr int kCtlWriteFlushTranslations = 10 | (0 << 26) | (1 << 30);

// Hook types and the memory access type a write hook sees.
inline constexpr int kMemRead = 16, kMemWrite = 17;
inline constexpr int kHookMemRead = 1 << 10, kHookMemWrite = 1 << 11;

// Register ids (uc_arm_reg). R0-R12 are consecutive.
inline constexpr int kRegCpsr = 3, kRegLr = 10, kRegPc = 11, kRegSp = 12, kRegSpsr = 13, kRegR0 = 66;

// uc_cb_hookmem_t: called for a store before it happens.
using MemHook = void (*)(void* engine, int type, uint64_t address, int size, int64_t value, void* user);
// uc_cb_mmio_read_t and uc_cb_mmio_write_t: `offset` counts from the start of the mapping.
using MmioRead = uint64_t (*)(void* engine, uint64_t offset, unsigned size, void* user);
using MmioWrite = void (*)(void* engine, uint64_t offset, unsigned size, uint64_t value, void* user);

// The exported functions the harness calls, resolved by name from the library (see unicorn_oracle.cpp). All of them are
// plain C functions returning a uc_err (an int) except version.
struct Api {
    unsigned release{};
    unsigned (*version)(unsigned* major, unsigned* minor);
    int (*open)(int arch, int mode, void** engine);
    int (*close)(void* engine);
    int (*query)(void* engine, int type, size_t* result);
    int (*ctl)(void* engine, int control, ...);
    const char* (*strerror)(int error);
    int (*reg_write_batch)(void* engine, const int* regs, void* const* values, int count);
    int (*reg_read_batch)(void* engine, const int* regs, void** values, int count);
    int (*mem_map)(void* engine, uint64_t address, uint64_t size, uint32_t perms);
    int (*mem_unmap)(void* engine, uint64_t address, uint64_t size);
    int (*mmio_map)(void* engine, uint64_t address, uint64_t size, MmioRead read, void* read_user, MmioWrite write, void* write_user);
    int (*mem_read)(void* engine, uint64_t address, void* bytes, size_t size);
    int (*mem_write)(void* engine, uint64_t address, const void* bytes, uint64_t size);
    int (*emu_start)(void* engine, uint64_t begin, uint64_t until, uint64_t timeout, size_t count);
    int (*emu_stop)(void* engine);
    int (*hook_add)(void* engine, size_t* handle, int type, void* callback, void* user, uint64_t begin, uint64_t end, ...);
    int (*hook_del)(void* engine, size_t handle);
};

// Loads the library at `path` (LoadLibraryW on Windows, dlopen elsewhere) and resolves every function. Fails with a
// message that says to run third_party/unicorn/build.cmd when the file is missing or is not Unicorn 2.1.4 final.
const Api& load_api(const fs::path& path);

// Where the build script leaves the library.
fs::path library_path(const fs::path& local);

}  // namespace ndogs::uc
