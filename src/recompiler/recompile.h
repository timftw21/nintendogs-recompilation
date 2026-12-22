#pragma once
// nintendogs-tool recompile (DESIGN.txt sections 2 and 8): analysis, generation and reports.
//
//   --stage analysis   build the function map and report what the generator would emit
//   --stage generate   also write the C++ to data/local/generated/
//   --stage tests      write the CPU test functions and their tables to data/local/generated_tests/ (emit_tests.h), for
//                      nintendogs-tool cpu --unicorn and --unicorn-functions, and nothing else
//   --stage all        both: the CPU checks refuse tests of another emitter than the game's
//
// Writes data/local/reports/recompile.json (through the tool) and the deterministic summary
// knowledge/recompile_summary.json. The `unsupported` list of both must end empty.

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

struct RecompileOptions {
    std::string stage = "all";
    u32 shard_window = 0x8000;
};

int command_recompile(const InstallPaths& paths, const RecompileOptions& options, JsonWriter& result);

}  // namespace ndogs
