#pragma once
// The CPU checks of the translated code (DESIGN.txt sections 6 and 8):
//
//   instruction level  every operand form of reached code (a few real encodings each), run by the generated test functions and
//                      by Unicorn at the same guest address on the same random states
//   function level    whole game functions whose call closure is pure computation, run on random arguments by the translated
//                      code and by Unicorn executing the original code
//   smoke             the SDK's copy and fill routines against the host's memcpy and memset
//
// Each writes its findings into a JsonWriter object and returns true when nothing differs.

#include <string>

#include "common/json.h"
#include "cpu/dispatch.h"
#include "cpu/insn_tests.h"
#include "cpu/unicorn_oracle.h"
#include "recompiler/images.h"

namespace ndogs {

// Narrows a run (for looking at one form or function): only the instruction forms whose text contains `only` (a form's text is
// "arm9 arm ldr r, [r, #]"), only functions whose text contains it ("arm9 0x0200c0d8"), `cases` inputs per encoding or function
// instead of the default, and at most `functions` functions. A narrowed run never counts as the full check; the report says so.
struct CheckFilter {
    std::string only;
    u32 cases = 0;
    u32 functions = 0;
    bool narrowed() const { return !only.empty() || cases != 0 || functions != 0; }
    // Whether `name` is selected: `only` holds alternatives separated by '|'; empty selects everything.
    bool selects(const std::string& name) const {
        if (only.empty()) return true;
        for (size_t at = 0; at <= only.size();) {
            const size_t bar = only.find('|', at);
            const std::string part = only.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
            if (!part.empty() && name.contains(part)) return true;
            if (bar == std::string::npos) break;
            at = bar + 1;
        }
        return false;
    }
};

bool run_instruction_checks(const ImageSet& images, const fs::path& library, const GuestTestTables& tests, const CheckFilter& filter, JsonWriter& result);
// `game` is the generated guest code's tables (null when the build has none: the checks that need it say so).
bool run_function_checks(const ImageSet& images, const fs::path& library, const GuestTestTables& tests, const GuestTables* game, const CheckFilter& filter, JsonWriter& result);
bool run_smoke_checks(const ImageSet& images, const GuestTables* game, const CheckFilter& filter, JsonWriter& result);

// The rules that decide whether a run of the checks counts, apart from the runs so that `selftest` covers them.
//
// Whether the tests come from the emitter that wrote the game: both tables carry a fingerprint of its output, and tables without one are too old to tell.
bool same_emitter(const char* game, const char* tests);
// Whether a jump table index outside the recovered table is one the game's compare let through because LSL #2 drops its top two bits: the branch wraps back
// into the code before the table. Any other index the original code returns from belongs to a table recovered too short.
bool jump_index_wraps(u32 index);
struct FunctionTotals {
    u64 mismatches = 0, functions_run = 0, never_compared = 0, cases = 0;
    bool full = false;  // every function, with the default number of cases
};
bool function_checks_pass(const FunctionTotals& totals);

// What the checks are doing now, for the report written when a host fault or a hang ends the run.
void check_progress_set(std::string text);
const std::string& check_progress();

}  // namespace ndogs
