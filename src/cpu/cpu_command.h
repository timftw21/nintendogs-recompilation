#pragma once
// nintendogs-tool cpu: checks of the translated CPU code (DESIGN.txt section 8).
//
//   cpu --smoke              the SDK's copy and fill routines, translated, against the host's memcpy and memset
//   cpu --unicorn            every instruction form of reached code (a few real encodings each) on random states,
//                            translated test function against Unicorn executing the same instruction
//   cpu --unicorn-functions  whole functions with pure call closures, translated against Unicorn executing the original code
// The options combine. Exit 0 only with zero mismatches. Unicorn is loaded at run time from data/local/unicorn (built by
// third_party/unicorn/build.cmd); the generated tests come from nintendogs-tool recompile --stage all (or tests) and must be of the same emitter as the game.

#include "cpu/dispatch.h"
#include "cpu/insn_tests.h"
#include "install/install.h"

namespace ndogs {

struct CpuOptions {
    bool smoke = false;
    bool unicorn = false;
    bool unicorn_functions = false;
    std::string only;  // --only <text>: just the forms (or functions) whose text contains it
    u32 cases = 0;     // --cases <n>: inputs per encoding (or per function) instead of the default
    u32 functions = 0; // --functions <n>: at most this many functions
    // What the build has: the generated CPU tests and the game's generated code (null when it was not built).
    const GuestTestTables* tests = nullptr;
    const GuestTables* game = nullptr;
};

int command_cpu(const InstallPaths& paths, const CpuOptions& options, JsonWriter& result);

}  // namespace ndogs
