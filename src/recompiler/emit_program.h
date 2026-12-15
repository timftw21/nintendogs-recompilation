#pragma once
// nintendogs-tool recompile: the C++ of every function, written to data/local/generated/ (DESIGN.txt
// sections 2 and 9):
//
//   <image>_<window>.cpp   address-ordered shards: every function whose entry lies in one aligned window of
//                          the image, in address order (a stable key: a change rebuilds one shard)
//   dispatch_<table>.cpp   the verified-target tables: ARM9 (static and ITCM), one per overlay, ARM7
//   overlay_stubs.cpp      one stub per call target in the overlay region, switching on the resident overlay
//   io_stubs.cpp           one handler per I/O register access the code makes at a constant address
//   tables.cpp             the images and the GuestTables that tie the dispatch tables together
//   sources.cmake          the list of all sources, for the CMake build of the ndogs_guest library
//
// A file is written only when its content changed, so Ninja rebuilds only the shards that differ.

#include "common/json.h"
#include "install/install.h"
#include "recompiler/emit.h"

namespace ndogs {

struct GenerateOptions {
    fs::path out_dir;
    u32 shard_window = 0x8000;  // bytes of image per shard (by function entry address)
};

struct GenerateSummary {
    u64 shards = 0, dispatch_tables = 0, overlay_stubs = 0, io_stubs = 0;
    u64 files = 0, files_written = 0, files_unchanged = 0, stale_removed = 0, bytes = 0;
    u64 dispatch_entries = 0;
    u64 stub_candidates_dropped = 0;
    std::map<std::string, u64> functions_by_group;  // arm9, overlays, arm7
};

GenerateSummary generate_program(const Program& program, const GenerateOptions& options, emit::Stats& stats);

}  // namespace ndogs
