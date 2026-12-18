// nintendogs-tool cpu --unicorn: every operand form of reached code, run by the generated test functions and by Unicorn at the
// same guest address, on the same random states and memory (cpu_cases.h). Registers of every mode that matters, the flags, the
// pc (with the Thumb bit), the scratch window and the code around the instruction are compared.

#include <chrono>
#include <cstring>
#include <map>
#include <memory>

#include "cpu/arena.h"
#include "cpu/cpu_cases.h"
#include "cpu/cpu_checks.h"
#include "cpu/cpu_exceptions.h"
#include "cpu/cpu_guard.h"
#include "cpu/runtime.h"
#include "recompiler/disasm.h"

namespace ndogs {

namespace {

constexpr size_t kExamplesPerForm = 3;
constexpr u32 kDefaultCases = 1000;

struct Example {
    u32 address = 0, word = 0;
    std::string kind;  // "difference", "stop", "fault" or "oracle"
    std::string text, input;
    std::vector<std::string> differences;
};

struct FormStats {
    std::string name;
    u32 cpu = 9;
    bool thumb = false;
    u32 encodings = 0, exercised = 0;
    u64 cases = 0, mismatches = 0, oracle_rejected = 0, unplaceable = 0, oracle_skipped = 0, translated_stops = 0, host_faults = 0, excepted = 0;
    u64 runtime_cases = 0, runtime_mismatches = 0;  // checked against the documented effect (SWI, CP15)
    std::vector<Example> examples;
};

std::string disassemble(const ImageSet& images, const TestDesc& d) {
    const Image& im = images.images[d.image];
    try {
        const Disassembler dis(im.isa(), d.thumb ? Mode::thumb : Mode::arm);
        std::string text;
        u8 word[4];
        std::memcpy(word, &d.test->word, 4);
        if (dis.disassemble(std::span<const u8>(word, d.test->size), d.test->address, text)) return text;
    } catch (const Failure&) {
    }
    return "(LLVM cannot decode it)";
}

void write_example(JsonWriter& json, const Example& e) {
    json.begin_object().field("kind", e.kind).field("address", std::format("0x{:08x}", e.address)).field("word", std::format("0x{:08x}", e.word));
    json.field("disassembly", e.text).field("input", e.input);
    json.key("differences").begin_array();
    for (const std::string& d : e.differences) json.value(d);
    json.end_array().end_object();
}

struct Side {
    std::unique_ptr<Oracle> oracle;
    bool ready = false;
};

// ---- instructions that call the runtime: checked against what the documentation says they do ----------------------------------------
//
// A SWI hands the BIOS function number and the comment field to the runtime, which stops until the BIOS routine is bound. A CP15
// operation reads or writes one register of the ARM946E-S's coprocessor (GBATEK, "ARM CP15 System Control Coprocessor"); the
// expectation below is independent of the runtime's own table.

u32* cp15_field(Cp15State& s, u32 crn, u32 crm, u32 opc2) {
    switch (crn) {
        case 1: return crm == 0 && opc2 == 0 ? &s.control : nullptr;
        case 2: return crm == 0 && opc2 == 0 ? &s.data_cachable : crm == 0 && opc2 == 1 ? &s.inst_cachable : nullptr;
        case 3: return crm == 0 && opc2 == 0 ? &s.data_write_buffer : nullptr;
        case 5: return crm == 0 && opc2 == 2 ? &s.data_access : crm == 0 && opc2 == 3 ? &s.inst_access : nullptr;
        case 6: return crm < 8 && opc2 == 0 ? &s.region[crm] : nullptr;
        case 9:
            if (crm == 0) return opc2 == 0 ? &s.dcache_lockdown : opc2 == 1 ? &s.icache_lockdown : nullptr;
            if (crm == 1) return opc2 == 0 ? &s.dtcm : opc2 == 1 ? &s.itcm : nullptr;
            return nullptr;
        case 13: return (crm == 0 || crm == 1) && opc2 == 1 ? &s.trace_process_id : nullptr;
        default: return nullptr;
    }
}

// The constants GBATEK gives the ID registers.
std::optional<u32> cp15_constant(u32 crn, u32 crm, u32 opc2) {
    if (crn != 0 || crm != 0) return std::nullopt;
    if (opc2 == 0 || (opc2 >= 3 && opc2 <= 7)) return 0x41059461u;  // ARM946E-S main ID
    if (opc2 == 1) return 0x0F0D2112u;  // cache type as the DS reports it
    if (opc2 == 2) return 0x00140180u;  // TCM size: ITCM 32 KiB, DTCM 16 KiB
    return std::nullopt;
}

// ARM DDI 0201D section 2.3 and GBATEK's NDS-specific fixed bits.
u32 documented_write(const Op& op, u32 value) {
    switch (op.crn) {
        case 1: return (value & ((0xFFu << 12) | 0x85)) | 0x78;
        case 2: case 3: return value & 255;
        case 6: return value & ~0xFC0u;
        case 9:
            if (op.crm == 0) return value & 0x80000003u;
            return value & (op.opc2 == 0 ? 0xFFFFF03Eu : 0x3Eu);
        default: return value;
    }
}

struct RuntimeResult {
    u64 cases = 0, mismatches = 0, cache_cases = 0;
    std::string first;
};

void check_runtime_test(const TestDesc& d, const InsnTest& test, u32 count, RuntimeResult& out) {
    Rng rng;
    rng.state = d.seed;
    const Op& op = d.op;
    for (u32 n = 0; n < count; ++n) {
        watchdog_tick();
        Case k;
        if (!make_case(rng, d, k)) fail("cannot generate a runtime instruction case at 0x{:08x}", test.address);
        Context c;
        arch_to_context(k.in, c, test.cpu);
        if (test.cpu == 9) {
            Cp15State& s = c.cp15;
            s.control = (rng.word() & 0xFF085) | 0x78;
            s.data_cachable = rng.word() & 255;
            s.inst_cachable = rng.word() & 255;
            s.data_write_buffer = rng.word() & 255;
            s.data_access = rng.word();
            s.inst_access = rng.word();
            s.dcache_lockdown = rng.word() & 0x80000003u;
            s.icache_lockdown = rng.word() & 0x80000003u;
            s.dtcm = rng.word() & 0xFFFFF03Eu;
            s.itcm = rng.word() & 0x3E;
            s.trace_process_id = rng.word();
            for (u32& r : s.region) r = rng.word() & ~0xFC0u;
        }
        ArchState expected = k.in;
        Cp15State cp = c.cp15;
        std::optional<StopReason> stop;
        std::string why;
        if (condition_passes(op.cond, k.in.cpsr)) {
            if (op.kind == Kind::swi) stop = StopReason::UnboundSwi;
            else if (op.kind != Kind::cop || op.cp != 15 || !op.cop_transfer || op.opc1 != 0) why = "unknown runtime instruction";
            else if (d.cpu != 9 || (k.in.cpsr & kModeMask) == kModeUsr) stop = StopReason::UndefinedInstruction;
            else if (!op.cop_read && op.crn == 7) {
                if ((op.crm == 0 && op.opc2 == 4) || (op.crm == 8 && op.opc2 == 2)) stop = StopReason::WaitForInterrupt;
                else if ((op.crm == 5 && op.opc2 <= 1) || (op.crm == 6 && op.opc2 <= 2) ||
                         (op.crm == 10 && (op.opc2 == 1 || op.opc2 == 2 || op.opc2 == 4)) ||
                         (op.crm == 13 && op.opc2 == 1) || (op.crm == 14 && (op.opc2 == 1 || op.opc2 == 2)))
                    ++out.cache_cases;
                else why = "undocumented CP15 cache command";
            } else if (op.cop_read) {
                std::optional<u32> value = cp15_constant(op.crn, op.crm, op.opc2);
                if (const u32* f = cp15_field(cp, op.crn, op.crm, op.opc2)) value = *f;
                if (!value) why = "undocumented CP15 read";
                else if (op.rd == 15) expected.cpsr = (expected.cpsr & 0x0FFFFFFFu) | (*value & 0xF0000000u);
                else arch_set_reg(expected, op.rd, *value);
            } else if (u32* f = cp15_field(cp, op.crn, op.crm, op.opc2)) {
                *f = documented_write(op, arch_reg(k.in, op.rd));
            } else why = "undocumented CP15 write";
        }
        const GuardOutcome g = guarded_call(test.run, c);
        ++out.cases;
        expected.pc = (test.address + (stop ? 0 : test.size)) | test.thumb;
        if (stop) {
            const StopDetail& detail = stop_info().detail;
            if (g.kind != GuardOutcome::Kind::stopped || g.reason != *stop || detail.pc != test.address || stop_info().cpu != test.cpu)
                why = std::format("expected {} at the instruction address", stop_reason_name(*stop));
            else if (*stop == StopReason::UnboundSwi) {
                const u32 comment = test.word & (d.thumb ? 0xFFu : 0xFFFFFFu);
                if (detail.extra != comment || detail.value != (d.thumb ? comment : comment >> 16)) why = "wrong BIOS function or comment";
            }
        } else if (g.kind != GuardOutcome::Kind::returned) why = "unexpected runtime stop or fault";
        if (why.empty() && std::memcmp(&cp, &c.cp15, sizeof cp) != 0) why = "CP15 state differs from the documented effect";
        if (why.empty()) {
            std::vector<std::string> differences;
            arch_compare(expected, arch_from_context(c, stop ? expected.pc : g.returned), true, test.cpu, differences);
            if (!differences.empty()) why = differences.front();
        }
        if (!why.empty()) {
            ++out.mismatches;
            if (out.first.empty()) out.first = why + " on " + arch_describe(k.in, false);
        }
    }
}

}  // namespace

bool run_instruction_checks(const ImageSet& images, const fs::path& library, const GuestTestTables& tests, const CheckFilter& filter, JsonWriter& result) {
    const auto start = std::chrono::steady_clock::now();
    arena_reserve(Cpu::arm9);
    arena_reserve(Cpu::arm7);
    const u32 runtime_inputs = filter.cases ? filter.cases : 200;
    Side sides[2];  // 0: ARM9, 1: ARM7
    std::string versions;

    std::vector<FormStats> forms(tests.form_count);
    for (size_t k = 0; k < tests.form_count; ++k) {
        forms[k].name = std::format("arm{} {} {}", tests.forms[k].cpu, tests.forms[k].thumb ? "thumb" : "arm", tests.forms[k].text);
        forms[k].cpu = tests.forms[k].cpu;
        forms[k].thumb = tests.forms[k].thumb != 0;
    }
    std::map<std::string, u64> oracle_skips, translated_stop_reasons, excepted_cases;
    u64 runtime_cases = 0, runtime_mismatches = 0, run_runtime_encodings = 0;
    u64 cases = 0, mismatches = 0, oracle_rejected = 0, unplaceable = 0, oracle_skipped = 0, translated_stops = 0, host_faults = 0, excepted = 0, undecodable = 0, attempted = 0, run_encodings = 0;

    std::vector<u8> code(kCodeSpan), ref_code(kCodeSpan), ref_window(kWindowSize);
    for (size_t t = 0; t < tests.insn_count; ++t) {
        const InsnTest& test = tests.insns[t];
        if (test.form >= forms.size() || !test.run) fail("invalid CPU test table at entry {}", t);
        FormStats& stats = forms[test.form];
        if (!filter.selects(stats.name)) continue;
        ++stats.encodings;
        ++attempted;
        TestDesc d;
        if (!describe_test(images, test, d)) {
            ++undecodable;
            continue;
        }
        const Image& image = images.images[d.image];
        if (!tests.forms[test.form].probe && std::memcmp(image.bytes.data() + (test.address - image.base), &test.word, test.size) != 0)
            fail("the generated CPU test at 0x{:08x} differs from the extracted image. Regenerate the CPU tests and rebuild", test.address);
        if (test.runtime) {
            check_progress_set(std::format("runtime instruction {} at 0x{:08x}", stats.name, test.address));
            RuntimeResult r;
            check_runtime_test(d, test, runtime_inputs, r);
            runtime_cases += r.cases;
            runtime_mismatches += r.mismatches;
            stats.runtime_cases += r.cases;
            stats.runtime_mismatches += r.mismatches;
            if (r.mismatches && stats.examples.size() < kExamplesPerForm)
                stats.examples.push_back({test.address, test.word, "runtime", disassemble(images, d), {}, {r.first}});
            if (r.cache_cases) {
                excepted_cases["cp15-cache-operations"] += r.cache_cases;
                excepted += r.cache_cases;
                stats.excepted += r.cache_cases;
            }
            if (r.cases) ++stats.exercised, ++run_runtime_encodings;
            continue;
        }
        Side& side = sides[test.cpu == 9 ? 0 : 1];
        const Cpu cpu = test.cpu == 9 ? Cpu::arm9 : Cpu::arm7;
        if (!side.ready) {
            side.oracle = std::make_unique<Oracle>(library, test.cpu);
            side.oracle->map(kWindowBase, kWindowSize);
            side.ready = true;
            if (versions.empty()) versions = side.oracle->version_text();
        }
        Oracle& oracle = *side.oracle;
        // The code around the instruction, from the image, on both sides.
        std::fill(code.begin(), code.end(), u8{0});
        for (u32 i = 0; i < kCodeSpan; ++i) {
            const u32 address = d.code_base + i;
            if (image.contains(address)) code[i] = image.bytes[address - image.base];
        }
        std::memcpy(code.data() + (test.address - d.code_base), &test.word, test.size);  // a probe's word replaces the image's
        oracle.map(d.code_base, kCodeSpan);
        oracle.write(d.code_base, code.data(), kCodeSpan);
        oracle.invalidate_code(d.code_base, kCodeSpan);
        oracle.flush_translations();
        arena_commit(cpu, d.code_base, kCodeSpan);
        arena_commit(cpu, kWindowBase, kWindowSize);
        u8* const arena_code = arena_ptr(cpu, d.code_base);
        u8* const arena_window = arena_ptr(cpu, kWindowBase);
        std::memcpy(arena_code, code.data(), kCodeSpan);

        const std::string pair_note = d.thumb && d.insn.size == 4 ? " (a BL or BLX pair)" : "";
        check_progress_set(std::format("instruction {} of {}: {} at 0x{:08x}{} ({})", t + 1, tests.insn_count, std::format("0x{:08x}", test.word), test.address, pair_note, stats.name));
        Rng rng;
        rng.state = d.seed;
        const u32 count = filter.cases ? filter.cases : kDefaultCases;
        const u64 before = stats.cases;
        for (u32 n = 0; n < count; ++n) {
            watchdog_tick();
            Case k;
            if (!make_case(rng, d, k)) {
                ++stats.unplaceable;
                ++unplaceable;
                continue;
            }
            // The reference: on the input the model handles as the core does where a documented exception says it would not.
            ReferencePlan plan;
            plan_reference(d, k, plan);
            oracle.write_state(plan.input, d.full);
            if (d.memory) oracle.write(kWindowBase, k.window.data(), kWindowSize);
            const u32 run_at = test.address + plan.run_offset;
            const bool rewritten = plan.word_changed || plan.run_offset != 0;
            if (rewritten) {
                oracle.write(run_at, &plan.word, test.size);
                oracle.flush_translations();
            }
            int error = oracle.run_instruction(run_at, d.thumb, d.insn.size);
            if (rewritten) {
                oracle.write(run_at, code.data() + (run_at - d.code_base), test.size);
                oracle.flush_translations();
            }
            if ((error == uc::kErrFetchUnmapped || error == uc::kErrFetchProt) && d.insn.flow != Flow::normal)
                error = uc::kErrOk;  // the fetch after a taken branch: the state is right
            ArchState ref;
            if (error != uc::kErrOk) {
                if (d.stores) oracle.write(d.code_base, code.data(), kCodeSpan);
                if (error == uc::kErrInsnInvalid || error == uc::kErrException) {
                    ++oracle_rejected, ++stats.oracle_rejected;
                    if (stats.examples.size() < kExamplesPerForm) stats.examples.push_back({test.address, test.word, "oracle", disassemble(images, d), arch_describe(k.in, d.full), {"Unicorn raised " + oracle.error_text(error)}});
                } else {
                    ++oracle_skipped, ++stats.oracle_skipped;
                    ++oracle_skips[oracle.error_text(error)];
                }
                continue;
            }
            oracle.read_state(ref, d.full);
            if (d.memory) oracle.read(kWindowBase, ref_window.data(), kWindowSize);
            finish_reference(d, k, plan, ref, ref_window.data());
            if (plan.id) {
                ++excepted_cases[plan.id];
                ++excepted, ++stats.excepted;
            }
            if (d.stores) {
                oracle.read(d.code_base, ref_code.data(), kCodeSpan);
                if (std::memcmp(ref_code.data(), code.data(), kCodeSpan) != 0) oracle.write(d.code_base, code.data(), kCodeSpan);
            }
            // The translated test function.
            Context c;
            arch_to_context(k.in, c, test.cpu);
            if (d.memory) std::memcpy(arena_window, k.window.data(), kWindowSize);
            const GuardOutcome g = guarded_call(test.run, c);
            ++cases, ++stats.cases;
            std::vector<std::string> differences;
            Example example{test.address, test.word, "difference", {}, {}, {}};
            ArchState got;
            const bool invalid_msr = invalid_msr_mode(d, k);
            if (g.kind == GuardOutcome::Kind::faulted) {
                ++host_faults, ++stats.host_faults;
                differences.push_back(std::format("the translated code faulted (host exception 0x{:08x} at 0x{:x})", g.fault_code, g.fault_address));
                example.kind = "fault";
            } else if (g.kind == GuardOutcome::Kind::stopped) {
                const std::string reason = stop_reason_name(g.reason);
                ++translated_stops, ++stats.translated_stops;
                ++translated_stop_reasons[reason];
                if (invalid_msr && g.reason == StopReason::InvalidMsrMode && stop_info().detail.pc == test.address &&
                    stop_info().detail.value == (d.op.imm_operand ? d.op.imm : arch_reg(k.in, d.op.rm))) {
                    ++excepted, ++stats.excepted;
                    ++excepted_cases["msr-invalid-mode"];
                } else differences.push_back(std::format("the translated code stopped: {} ({})", reason, stop_info().text));
                example.kind = "stop";
            } else {
                if (invalid_msr) differences.emplace_back("MSR accepted an invalid processor mode");
                got = arch_from_context(c, g.returned);
                arch_compare(ref, got, d.full, test.cpu, differences);
                if (d.memory && std::memcmp(arena_window, ref_window.data(), kWindowSize) != 0) {
                    u32 at = 0;
                    while (arena_window[at] == ref_window[at]) ++at;
                    differences.push_back(std::format("memory at window+0x{:x}: reference 0x{:02x} translated 0x{:02x}", at, ref_window[at], arena_window[at]));
                }
                if (d.stores && std::memcmp(arena_code, ref_code.data(), kCodeSpan) != 0) {
                    u32 at = 0;
                    while (arena_code[at] == ref_code[at]) ++at;
                    differences.push_back(std::format("code at 0x{:08x}: reference 0x{:02x} translated 0x{:02x}", d.code_base + at, ref_code[at], arena_code[at]));
                }
            }
            if (d.stores) std::memcpy(arena_code, code.data(), kCodeSpan);
            if (differences.empty()) continue;
            ++mismatches, ++stats.mismatches;
            if (stats.examples.size() < kExamplesPerForm) {
                example.text = disassemble(images, d);
                example.input = arch_describe(k.in, d.full);
                example.differences = differences;
                if (differences.size() > 6) {
                    example.differences.resize(6);
                    example.differences.push_back(std::format("... and {} more", differences.size() - 6));
                }
                stats.examples.push_back(std::move(example));
            }
        }
        if (stats.cases != before) {
            ++stats.exercised;
            ++run_encodings;
        }
    }

    // ---- the report -------------------------------------------------------------------------------------------------------------
    // Reached forms and probes are counted apart: the forms are the checklist, the probes extra questions of semantics the game may not reach.
    struct StateTotal {
        u64 forms = 0, forms_with_tests = 0, forms_vs_unicorn = 0, forms_vs_documentation = 0, forms_without_tests = 0;
        u64 encodings = 0, cases = 0, mismatches = 0, documentation_cases = 0, documentation_mismatches = 0;
        u64 probe_forms = 0, probe_tests = 0, probe_cases = 0, probe_mismatches = 0;
    };
    std::map<std::string, StateTotal> by_state;
    u64 forms_vs_unicorn = 0, forms_vs_documentation = 0, reached_forms = 0, failing = 0, probe_cases = 0, probe_mismatches = 0;
    auto failed = [&](size_t k) {
        const FormStats& f = forms[k];
        return f.mismatches || f.runtime_mismatches || f.oracle_rejected || f.oracle_skipped || f.unplaceable || f.exercised != f.encodings ||
               (filter.selects(f.name) && (!f.encodings || f.encodings != tests.forms[k].tests));
    };
    for (size_t k = 0; k < forms.size(); ++k) {
        const FormStats& f = forms[k];
        StateTotal& s = by_state[std::format("arm{} {}", f.cpu, f.thumb ? "thumb" : "arm")];
        if (tests.forms[k].probe) {
            ++s.probe_forms;
            s.probe_tests += f.encodings;
            s.probe_cases += f.cases;
            s.probe_mismatches += f.mismatches;
            probe_cases += f.cases;
            probe_mismatches += f.mismatches;
        } else {
            ++s.forms, ++reached_forms;
            if (tests.forms[k].tests) ++s.forms_with_tests;
            else ++s.forms_without_tests;
            if (f.cases) ++s.forms_vs_unicorn, ++forms_vs_unicorn;
            if (f.runtime_cases) ++s.forms_vs_documentation, ++forms_vs_documentation;
            s.encodings += f.exercised;
            s.cases += f.cases;
            s.mismatches += f.mismatches;
            s.documentation_cases += f.runtime_cases;
            s.documentation_mismatches += f.runtime_mismatches;
        }
        failing += failed(k);
    }
    const bool complete = !filter.narrowed();
    // A full run must have used every rule of knowledge/hints/cpu_reference_exceptions.tsv: one that never applies is dead or wrong.
    std::vector<std::string> unused_rules;
    for (const std::string& id : reference_exception_ids())
        if (!excepted_cases.contains(id)) unused_rules.push_back(id);
    const bool ok = failing == 0 && undecodable == 0 && attempted > 0 && attempted == run_encodings + run_runtime_encodings && (!complete || unused_rules.empty());
    result.key("instructions").begin_object();
    result.field("narrowed", filter.narrowed()).field("unicorn", versions);
    result.field("arm9_model", "UC_CPU_ARM_946 (ARM946E-S, ARMv5TE)").field("arm7_model", "UC_CPU_ARM_TI925T (ARMv4T; Unicorn has no ARM7TDMI)");
    result.field("forms_in_reached_code", reached_forms).field("forms_run_against_unicorn", forms_vs_unicorn).field("forms_checked_against_the_documented_effect", forms_vs_documentation);
    result.field("test_functions", tests.insn_count).field("encodings_run_against_unicorn", run_encodings).field("encodings_checked_against_the_documented_effect", run_runtime_encodings);
    result.field("cases", cases).field("cases_per_encoding", filter.cases ? filter.cases : kDefaultCases).field("probe_cases", probe_cases);
    result.field("documented_effect_cases", runtime_cases).field("documented_effect_cases_per_encoding", runtime_inputs);
    result.field("mismatches", mismatches).field("documented_effect_mismatches", runtime_mismatches).field("probe_mismatches", probe_mismatches);
    result.field("cases_with_a_reference_exception", excepted).field("oracle_rejected", oracle_rejected).field("oracle_skipped", oracle_skipped).field("unplaceable_inputs", unplaceable);
    result.field("translated_stops", translated_stops).field("host_faults", host_faults).field("undecodable_tests", undecodable);
    result.key("reference_exceptions_applied").begin_object();
    for (const auto& [id, n] : excepted_cases) result.field(id, n);
    result.end_object();
    result.key("reference_exception_rules_never_applied").begin_array();
    for (const std::string& id : unused_rules) result.value(id);
    result.end_array();
    result.key("translated_stop_reasons").begin_object();
    for (const auto& [why, n] : translated_stop_reasons) result.field(why, n);
    result.end_object();
    result.key("oracle_skipped_by").begin_object();
    for (const auto& [why, n] : oracle_skips) result.field(why, n);
    result.end_object();
    result.key("by_cpu_and_state").begin_object();
    for (const auto& [state, s] : by_state)
        result.key(state).begin_object().field("forms_reached", s.forms).field("forms_with_tests", s.forms_with_tests).field("forms_run_against_unicorn", s.forms_vs_unicorn)
            .field("forms_checked_against_the_documented_effect", s.forms_vs_documentation).field("forms_without_tests", s.forms_without_tests).field("encodings_run", s.encodings).field("cases", s.cases)
            .field("mismatches", s.mismatches).field("documented_effect_cases", s.documentation_cases).field("documented_effect_mismatches", s.documentation_mismatches).field("probe_forms", s.probe_forms)
            .field("probe_tests", s.probe_tests).field("probe_cases", s.probe_cases).field("probe_mismatches", s.probe_mismatches).end_object();
    result.end_object();
    result.key("forms_without_tests").begin_array();
    for (size_t k = 0; k < tests.form_count; ++k)
        if (tests.forms[k].tests == 0 && !tests.forms[k].probe) result.begin_object().field("form", forms[k].name).field("reached", tests.forms[k].reached).field("reason", tests.forms[k].reason).end_object();
    result.end_array();
    result.field("failing_forms", failing);
    result.key("failing").begin_array();
    for (size_t k = 0; k < forms.size(); ++k) {
        if (!failed(k)) continue;
        const FormStats& f = forms[k];
        result.begin_object().field("form", f.name).field("encodings", f.encodings).field("encodings_run", f.exercised).field("cases", f.cases + f.runtime_cases).field("mismatches", f.mismatches);
        result.field("documented_effect_mismatches", f.runtime_mismatches).field("oracle_rejected", f.oracle_rejected).field("oracle_skipped", f.oracle_skipped);
        result.field("unplaceable_inputs", f.unplaceable).field("translated_stops", f.translated_stops).field("host_faults", f.host_faults);
        result.key("examples").begin_array();
        for (const Example& e : f.examples) write_example(result, e);
        result.end_array().end_object();
    }
    result.end_array();
    if (complete) {
        result.key("per_form").begin_array();
        for (size_t k = 0; k < forms.size(); ++k) {
            const FormStats& f = forms[k];
            if (f.encodings == 0) continue;
            result.begin_object().field("form", f.name).field("probe", tests.forms[k].probe != 0).field("encodings", f.exercised).field("cases", f.cases + f.runtime_cases).field("mismatches", f.mismatches + f.runtime_mismatches);
            result.field("excepted", f.excepted).field("checked_against", f.runtime_cases ? "the documented effect" : "unicorn").end_object();
        }
        result.end_array();
    }
    result.field("seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    result.field("ok", ok);
    result.end_object();
    return ok;
}

}  // namespace ndogs
