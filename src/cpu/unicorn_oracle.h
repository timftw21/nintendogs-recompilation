#pragma once
// The reference for the CPU checks (DESIGN.txt sections 6 and 8): a Unicorn engine, loaded at run time (see unicorn_api.h),
// that executes the original ARM and Thumb instructions from guest memory it holds a copy of. The translated code and
// Unicorn start from the same ArchState and memory and are compared afterwards.
//
// The ARM9 uses Unicorn's ARM946E-S model (ARMv5TE, as the DS has it). The ARM7 uses its ARMv4T model, TI925T: Unicorn has no
// ARM7TDMI. Where a model differs from the real core, GBATEK decides (knowledge/hints/cpu_reference_exceptions.tsv).

#include <vector>

#include "cpu/cpu_state.h"
#include "cpu/runtime.h"
#include "cpu/unicorn_api.h"

namespace ndogs {

class Oracle {
public:
    // Loads the library and opens an engine with the model of `cpu` (9 or 7).
    Oracle(const fs::path& library, u32 cpu);
    ~Oracle();
    Oracle(const Oracle&) = delete;
    Oracle& operator=(const Oracle&) = delete;

    // Maps zeroed read/write/execute memory (page granular). An already mapped page is left alone.
    void map(u32 address, u32 size);
    // Maps a range (page granular) whose loads and stores go to `io`, which must outlive the engine. It cannot be executed.
    void map_io(u32 address, u32 size, IoHandler& io);
    void write(u32 address, const void* bytes, u32 size);
    void read(u32 address, void* bytes, u32 size);
    // Code written over must not run from a stale translation.
    void invalidate_code(u32 address, u32 size);
    void flush_translations();

    // The registers of every mode (the CPSR selects each in turn) and the CPSR. `full` false: the running mode's view only.
    void write_state(const ArchState& s, bool full);
    void read_state(ArchState& s, bool full);

    // Runs from `begin` (Thumb state when `thumb`) until the pc reaches `until` (0: none) or `count` instructions have run (0: no
    // limit). Returns the Unicorn error code (0 when the run ended normally, whatever the reason).
    int run(u32 begin, bool thumb, u32 until, u64 count);
    int run_instruction(u32 address, bool thumb, u32 size);
    std::string version_text() const;
    std::string error_text(int code) const;

    // Records the byte ranges the guest stores to in later runs, in order (cleared by the caller), and whether any access it made
    // (a load or a store) was unaligned for its size: the model does not follow the cores' rules there.
    struct Range {
        u32 address, size;
    };
    void watch_accesses(std::vector<Range>* stores, bool* unaligned);

private:
    static void on_access(void* engine, int type, uint64_t address, int size, int64_t value, void* user);
    static uint64_t on_io_read(void* engine, uint64_t offset, unsigned size, void* user);
    static void on_io_write(void* engine, uint64_t offset, unsigned size, uint64_t value, void* user);

    const uc::Api& api_;
    void* engine_ = nullptr;
    std::vector<std::pair<u64, u64>> mapped_;  // exclusive end may be 4 GiB
    std::vector<Range>* sink_ = nullptr;
    bool* unaligned_ = nullptr;
    size_t hook_ = 0;
    IoHandler* io_ = nullptr;
    u32 io_base_ = 0;
};

}  // namespace ndogs
