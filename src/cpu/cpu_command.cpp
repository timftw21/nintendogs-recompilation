#include "cpu/cpu_command.h"

#include <mutex>
#include <set>

#include "cpu/arena.h"
#include "cpu/cpu_checks.h"
#include "cpu/cpu_exceptions.h"
#include "cpu/cpu_guard.h"
#include "cpu/dispatch.h"
#include "recompiler/images.h"

namespace ndogs {

namespace {
std::mutex g_progress_lock;
std::string g_progress_text;
}  // namespace

void check_progress_set(std::string text) {
    std::lock_guard lock(g_progress_lock);
    g_progress_text = std::move(text);
}

const std::string& check_progress() {
    static thread_local std::string copy;
    std::lock_guard lock(g_progress_lock);
    copy = g_progress_text;
    return copy;
}

namespace {

// knowledge/hints/cpu_reference_exceptions.tsv: every row has its evidence, and the rules in it are the rules in the code.
bool check_exceptions_file(const InstallPaths& paths, JsonWriter& result) {
    const fs::path file = paths.knowledge / "hints" / "cpu_reference_exceptions.tsv";
    std::set<std::string> rules, notes;
    u64 rows = 0, without_evidence = 0, malformed = 0;
    bool readable = fs::exists(file);
    if (readable) {
        const std::vector<u8> bytes = read_file(file);
        const std::string text(bytes.begin(), bytes.end());
        const size_t header = text.find('\n');
        size_t at = header == std::string::npos ? text.size() : header + 1;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::vector<std::string> cells;
            for (size_t cell = at; cell <= end;) {
                const size_t tab = text.find('\t', cell);
                const size_t stop = std::min(tab == std::string::npos ? end : tab, end);
                cells.push_back(text.substr(cell, stop - cell));
                if (stop >= end) break;
                cell = stop + 1;
            }
            at = end + 1;
            if (cells.size() == 1 && cells[0].find_first_not_of(" \r") == std::string::npos) continue;
            ++rows;
            if (cells.size() != 8 || cells[0].empty() || (cells[1] != "rule" && cells[1] != "note") ||
                rules.contains(cells[0]) || notes.contains(cells[0])) {
                ++malformed;
                continue;
            }
            if (cells[7].find_first_not_of(" \r") == std::string::npos) ++without_evidence;
            (cells[1] == "rule" ? rules : notes).insert(cells[0]);
        }
    }
    std::set<std::string> in_code(reference_exception_ids().begin(), reference_exception_ids().end());
    std::vector<std::string> missing_in_file, missing_in_code;
    for (const std::string& id : in_code)
        if (!rules.contains(id)) missing_in_file.push_back(id);
    for (const std::string& id : rules)
        if (!in_code.contains(id)) missing_in_code.push_back(id);
    const bool ok = readable && malformed == 0 && without_evidence == 0 && missing_in_file.empty() && missing_in_code.empty();
    result.key("reference_exceptions_file").begin_object().field("file", display(file)).field("rows", rows).field("rules", rules.size()).field("notes", notes.size()).field("rows_without_evidence", without_evidence);
    result.field("malformed_or_duplicate_rows", malformed);
    result.key("rules_in_the_code_but_not_the_file").begin_array();
    for (const std::string& id : missing_in_file) result.value(id);
    result.end_array().key("rules_in_the_file_but_not_the_code").begin_array();
    for (const std::string& id : missing_in_code) result.value(id);
    result.end_array().field("ok", ok).end_object();
    return ok;
}

}  // namespace

bool same_emitter(const char* game, const char* tests) { return game && tests && *game && std::string_view(game) == tests; }

int command_cpu(const InstallPaths& paths, const CpuOptions& options, JsonWriter& result) {
    if (!options.smoke && !options.unicorn && !options.unicorn_functions) fail("cpu needs --smoke, --unicorn or --unicorn-functions");
    CheckFilter filter;
    filter.only = options.only;
    filter.cases = options.cases;
    filter.functions = options.functions;
    const ImageSet images = load_images(paths.local);
    const fs::path library = uc::library_path(paths.local);
    bool ok = true;
    const auto watchdog = watchdog_start(120.0, paths.local / "reports" / "cpu.json");
    // The checks use different mappings at the same addresses. A larger scratch
    // window left by one suite can hide an out-of-bounds access in the next.
    auto finish = [&](bool passed) {
        arena_release(Cpu::arm9);
        arena_release(Cpu::arm7);
        ok = ok && passed;
    };
    if (options.smoke) finish(run_smoke_checks(images, options.game, filter, result));
    if (options.unicorn || options.unicorn_functions) {
        if (!options.tests) fail("the CPU tests are not built: run nintendogs-tool recompile --stage all, then rebuild");
        ok = check_exceptions_file(paths, result) && ok;
        if (options.game) {  // a tool without the game can still check the emitter by itself
            const bool same = same_emitter(options.game->emitted, options.tests->emitted);
            result.key("emitter").begin_object().field("game", options.game->emitted).field("tests", options.tests->emitted).field("ok", same);
            if (!same) result.field("error", "the CPU tests and the game were not written by the same emitter: run nintendogs-tool recompile --stage all, then rebuild");
            result.end_object();
            ok = ok && same;
        }
        if (options.unicorn) finish(run_instruction_checks(images, library, *options.tests, filter, result));
        if (options.unicorn_functions) finish(run_function_checks(images, library, *options.tests, options.game, filter, result));
    }
    result.field("ok", ok);
    return ok ? 0 : 1;
}

}  // namespace ndogs
