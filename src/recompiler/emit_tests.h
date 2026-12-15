#pragma once
// nintendogs-tool recompile --stage tests (DESIGN.txt sections 2 and 8): the CPU tests against Unicorn.
//
// One test function per chosen reached instruction, per CPU and state, emitted by the same emitter as the game code
// (emit_instruction_test), so the tests prove the emitter. Each operand form of reached code (the forms of
// knowledge/instruction_forms.tsv) gets up to eight real encodings that differ in what the semantics depend on (condition,
// shift kind and amount, immediate rotation, addressing mode, register aliasing, register lists), twelve for a conditional
// form. A form no test can compare with a reference (SWI, CP15, BKPT: the instruction calls the runtime) is listed with the
// reason. The table of functions fit for whole-function runs (no I/O, SWI, CP15 or indirect transfer in the call closure)
// goes with them.

#include "common/json.h"
#include "recompiler/program.h"

namespace ndogs {

struct TestsOptions {
    fs::path out_dir;
    u32 tests_per_file = 150;
};

// Writes data/local/generated_tests/ (shards, tables.cpp, sources.cmake) and describes it in `result`. Returns whether
// everything needed was produced.
bool generate_tests(const Program& program, const TestsOptions& options, JsonWriter& result);

}  // namespace ndogs
