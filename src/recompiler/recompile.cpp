#include "recompiler/recompile.h"

#include <chrono>
#include <print>

#include "cpu/layout.h"
#include "recompiler/analysis.h"
#include "recompiler/disasm.h"
#include "recompiler/emit_program.h"
#include "recompiler/emit_tests.h"
#include "system/hardware_names.h"
#include "recompiler/program.h"

namespace ndogs {

namespace {

double seconds_since(std::chrono::steady_clock::time_point start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

std::string group_of(const Image& image, Mode mode) {
    return std::format("{}.{}", image.cpu == Cpu::arm7 ? "arm7" : image.overlay >= 0 ? "overlays" : "arm9", mode_name(mode));
}

void write_counts(JsonWriter& json, std::string_view name, const std::map<std::string, u64>& counts) {
    json.key(name).begin_object();
    for (const auto& [k, v] : counts) json.field(k, v);
    json.end_object();
}

// The parts of the result both the data/local report and the deterministic summary carry.
struct UnsupportedRow {
    std::string image, state, bytes, llvm, why;
    u32 address = 0;
};

void write_summary(JsonWriter& json, const CodeAnalysis& a, const Program& program, const emit::Stats* stats, const GenerateSummary* gen,
                   const std::vector<UnsupportedRow>& unsupported_rows, const std::map<std::string, u64>& explored_by_group) {
    json.key("functions").begin_object();
    std::map<std::string, u64> functions, by_image;
    for (const FnBody& f : program.functions) {
        const Image& im = a.set.images[f.image];
        ++functions[im.cpu == Cpu::arm7 ? "arm7" : im.overlay >= 0 ? "overlays" : "arm9"];
        ++by_image[im.label()];
    }
    u64 total = 0;
    for (const auto& [k, v] : functions) {
        json.field(k, v);
        total += v;
    }
    json.field("total", total);
    write_counts(json, "by_image", by_image);
    json.end_object();

    json.key("instructions").begin_object();
    u64 explored = 0;
    for (const auto& [k, v] : explored_by_group) explored += v;
    write_counts(json, "explored_by_cpu_and_state", explored_by_group);
    json.field("explored", explored);
    json.field("covered_by_a_function", program.unique_instructions);
    json.field("not_covered", program.orphan_instructions);
    json.field("shared_by_several_functions", program.shared_instructions);
    json.field("held_by_function_bodies", program.body_instructions);
    if (stats) {
        write_counts(json, "emitted_by_cpu_and_state", stats->by_image);
        json.field("emitted", stats->instructions);
        write_counts(json, "emitted_by_operation", stats->ops);
    }
    json.end_object();

    if (stats) {
        json.key("sites").begin_object();
        json.field("direct_calls", stats->direct_calls).field("tail_calls", stats->tail_calls).field("internal_branches", stats->internal_branches).field("back_edges", stats->back_edges);
        json.field("indirect_calls_dispatched", stats->indirect_calls).field("indirect_tail_calls_dispatched", stats->indirect_tail_calls);
        json.field("indirect_transfers_resolved_to_constants", stats->constant_indirect).field("calls_with_an_explicit_return_address", stats->return_point_calls);
        json.field("jump_table_switches", stats->jump_table_switches).field("jump_table_cases", stats->jump_table_cases);
        json.field("overlay_dispatch_calls", stats->overlay_stub_calls).field("overlay_dispatch_tail_calls", stats->overlay_stub_tail_calls);
        json.field("overlay_dispatch_without_candidate", stats->overlay_calls_without_candidate);
        json.field("returns", stats->returns).field("exception_returns", stats->exception_returns);
        json.field("static_stops_not_an_entry", stats->not_entry_stops).field("static_stops_outside_every_image", stats->outside_stops).field("static_stops_flow_off_end", stats->flow_off_end_stops);
        json.field("block_transfers", stats->block_transfers);
        json.end_object();

        // The ranked queue: calls into the overlay region the exploration could match with no overlay (they stop when executed).
        json.key("overlay_targets_without_candidate").begin_array();
        std::vector<std::pair<u32, emit::Stats::UnresolvedOverlay>> queue(stats->overlay_targets_without_candidate.begin(), stats->overlay_targets_without_candidate.end());
        std::stable_sort(queue.begin(), queue.end(), [](const auto& x, const auto& y) { return x.second.calls > y.second.calls; });
        for (const auto& [target, info] : queue) {
            std::string holders;
            for (const Image& im : a.set.images)
                if (im.overlay >= 0 && (target & ~1u) >= im.base && (target & ~1u) - im.base < im.size) holders += std::format("{}{}", holders.empty() ? "" : ",", im.overlay);
            json.begin_object().field("target", std::format("0x{:08x}", target & ~1u)).field("mode", (target & 1) ? "thumb" : "arm").field("calls", info.calls).field("first_site", info.first_site);
            json.field("overlays_that_contain_the_address", holders).end_object();
        }
        json.end_array();

        // What each of those addresses is in every overlay whose image covers it, and whether the two-candidate addresses conflict.
        std::set<std::pair<int, u32>> entry_set;
        for (const FnBody& f : program.functions) entry_set.insert({f.image, f.entry});
        const IsEntry is_entry = [&](int image, u32 address) { return entry_set.contains({image, address}); };
        std::map<std::string, u64> finding_classes;
        // How many direct calls reach each function (a function nothing calls is plausibly dead code).
        std::map<std::pair<int, u32>, u32> call_counts;
        for (size_t k = 0; k < a.set.images.size(); ++k)
            for (const auto& [address, insn] : a.x.code[k]) {
                (void)address;
                if (insn.flow != Flow::call) continue;
                const Resolved r = program.resolve(static_cast<int>(k), insn.target, insn.target_mode);
                if (r.kind == Resolved::Kind::function) ++call_counts[{r.image, r.address}];
            }
        json.key("overlay_target_findings").begin_array();
        for (const auto& [target, info] : queue) {
            const u32 t = target & ~1u;
            std::string verdict;
            std::string caller;
            u32 caller_calls = 0;
            const char* caller_source = "";
            for (const FnBody& f : program.functions)
                if (f.image == info.image && f.contains(info.site)) {
                    caller = std::format("{}:{:08x}", a.set.images[f.image].label(), f.entry);
                    caller_source = source_name(f.source).data();
                    if (const auto it = call_counts.find({f.image, f.entry}); it != call_counts.end()) caller_calls = it->second;
                }
            json.begin_object().field("target", std::format("0x{:08x}", t)).field("calls", info.calls).field("first_site", info.first_site);
            json.field("caller_function", caller).field("caller_found_by", caller_source).field("caller_direct_calls", caller_calls).key("overlays").begin_array();
            bool mid = false, any_code = false, only_data = true;
            for (size_t k = 0; k < a.set.images.size(); ++k) {
                const Image& im = a.set.images[k];
                if (im.overlay < 0 || t < im.base || t - im.base >= im.size) continue;
                static constexpr const char* kStates[] = {"unreached bytes", "ARM code", "Thumb code", "literal pool word", "table word"};
                const u8 m = a.x.marks[k][(t - im.base) / 2];
                std::string inside, reason;
                for (const FnBody& f : program.functions)
                    if (f.image == static_cast<int>(k) && f.contains(t)) inside = std::format("0x{:08x}", f.entry);
                if (m == 0) reason = judge_gap_code(a.set, a.x.marks, is_entry, static_cast<int>(k), t).reason;
                if (m == 1 && !inside.empty()) mid = any_code = true;
                if (m == 1 || m == 2) only_data = false;
                json.begin_object().field("overlay", im.overlay).field("bytes_are", kStates[m]).field("inside_function", inside).field("gap_rule_failed", reason).end_object();
            }
            json.end_array();
            verdict = mid ? "inside an existing function: no overlay has a function entry there" : only_data ? "data in every overlay that covers it" : any_code ? "code without an entry" : "unreached bytes that do not decode as a function";
            ++finding_classes[verdict];
            json.field("verdict", verdict).end_object();
        }
        json.end_array();
        write_counts(json, "overlay_target_finding_classes", finding_classes);

        // Every overlay-region target code outside the region references, by how many overlays define a function there.
        int outside = 0;
        for (size_t i = 0; i < a.set.images.size(); ++i)
            if (a.set.images[i].cpu == Cpu::arm9 && a.set.images[i].overlay < 0 && a.set.images[i].code()) {
                outside = static_cast<int>(i);
                break;
            }
        std::map<std::string, u64> by_candidates;
        std::vector<std::pair<u32, std::vector<int>>> two;
        for (const auto& [target, recorded] : program.overlay_candidates) {
            (void)recorded;
            const Resolved r = program.resolve(outside, target & ~1u, (target & 1) ? Mode::thumb : Mode::arm);
            ++by_candidates[r.overlays.size() > 3 ? "more than three" : std::format("{}", r.overlays.size())];
            if (r.overlays.size() == 2) two.emplace_back(target, r.overlays);
        }
        write_counts(json, "overlay_reference_targets_by_number_of_overlays_that_define_them", by_candidates);
        json.key("overlay_addresses_with_two_candidates").begin_array();
        for (const auto& [target, overlays] : two) {
            const u32 t = target & ~1u;
            std::vector<std::vector<u8>> heads;
            for (const int o : overlays)
                for (size_t k = 0; k < a.set.images.size(); ++k)
                    if (a.set.images[k].overlay == o) {
                        const Image& im = a.set.images[k];
                        const size_t n = std::min<size_t>(32, im.size - (t - im.base));
                        heads.emplace_back(im.bytes.begin() + (t - im.base), im.bytes.begin() + (t - im.base) + n);
                    }
            json.begin_object().field("target", std::format("0x{:08x}", t)).field("overlays", std::format("{},{}", overlays[0], overlays[1]));
            json.field("first_32_bytes_identical", heads.size() == 2 && heads[0] == heads[1]).end_object();
        }
        json.end_array();

        if (gen) json.key("generated").begin_object().field("files", gen->files).field("sha256", gen->sha256).end_object();
        json.key("io").begin_object();
        json.field("constant_sites_direct_handler_calls", stats->io_constant_sites);
        json.field("checked_sites_inline_range_check", stats->io_checked_sites);
        json.field("constant_sites_ordinary_memory", stats->plain_constant_sites);
        json.field("literal_loads_folded_to_immediates", stats->literal_loads_folded);
        json.field("byte_stores_to_palette_oam_vram_constants", stats->byte_stores_to_video);
        if (gen) json.field("handler_stubs", gen->io_stubs);
        json.end_object();

        json.key("system").begin_object();
        json.field("swi_sites", stats->swi_sites).field("cp15_sites", stats->cp15_sites).field("cp15_cache_maintenance_noops", stats->cp15_noops);
        json.field("mode_changes_msr", stats->mode_changes).field("psr_transfers", stats->psr_transfers);
        json.field("flag_setting_instructions", stats->flag_defs).field("flag_setting_that_compute_a_flag", stats->flag_defs_computed);
        write_counts(json, "swi_by_number", stats->swi_by_number);
        write_counts(json, "cp15_by_operation", stats->cp15_by_op);
        json.end_object();

        json.key("indirect_transfers").begin_object();
        json.field("dispatched_at_run_time", stats->transfers.size());
        write_counts(json, "by_class_of_target", stats->transfer_classes);
        std::map<std::string, u64> by_kind;
        for (const auto& t : stats->transfers) ++by_kind[t.kind];
        write_counts(json, "by_kind", by_kind);
        json.field("proven_constant_targets", stats->constant_indirect).field("jump_table_switches", stats->jump_table_switches);
        std::map<std::string, u64> shapes;
        for (const auto& t : a.x.table_shapes) ++shapes[t.note];
        write_counts(json, "jump_tables_bounded_by_shape_other_than_a_compare", shapes);
        json.end_object();

        json.key("polling_loops").begin_object();
        std::map<std::string, u64> poll_kinds;
        u64 bounded = 0;
        for (const auto& p : stats->polling_loops) {
            ++poll_kinds[std::format("{}.{}", a.set.images[p.image].cpu == Cpu::arm7 ? "arm7" : "arm9", p.kind)];
            bounded += p.bounded;
        }
        json.field("loops", stats->polling_loops.size()).field("also_ended_by_a_counter", bounded);
        write_counts(json, "by_cpu_and_kind", poll_kinds);
        json.end_object();

        json.key("unpredictable_flags").begin_object();
        json.field("arm7_multiplies_that_set_flags", stats->unpredictable_flag_defs);
        json.key("consumers").begin_array();
        for (const auto& u : stats->unpredictable_uses) json.value(std::format("{}:{:08x} {}", a.set.images[u.image].label(), u.address, u.what));
        json.end_array().end_object();

        json.key("decoder_agreement").begin_object();
        json.field("disagreements", stats->decoder_disagreements);
        json.key("examples").begin_array();
        for (const std::string& e : stats->decoder_disagreement_examples) json.value(e);
        json.end_array().end_object();
    }

    json.key("unsupported").begin_array();
    for (const UnsupportedRow& row : unsupported_rows)
        json.begin_object().field("image", row.image).field("address", std::format("0x{:08x}", row.address)).field("state", row.state).field("bytes", row.bytes).field("llvm", row.llvm).field("why", row.why).end_object();
    json.end_array();
}

// knowledge/hints/bindings.tsv (hand-written, each row with its evidence): the SDK functions the runtime takes part in. A row names a
// function by CPU and address; the emitter then calls bind_<tag>_<address> from that function (see BindKind). A row for an address that
// is not a function entry of the program is an error: the evidence went stale.
void load_bindings(const fs::path& file, Program& program) {
    if (!fs::exists(file)) return;
    const std::vector<u8> bytes = read_file(file);
    const std::string text(bytes.begin(), bytes.end());
    size_t at = text.find('\n');
    if (at == std::string::npos) return;
    ++at;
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
        if (cells.size() < 5 || cells[0].empty()) continue;
        const int cpu = cells[0] == "arm7" ? 7 : cells[0] == "arm9" ? 9 : 0;
        const u32 address = static_cast<u32>(std::strtoul(cells[1].c_str(), nullptr, 0));
        const BindKind kind = cells[2] == "wrap" ? BindKind::wrap : cells[2] == "native" ? BindKind::native : BindKind::none;
        if (cpu == 0 || kind == BindKind::none) fail("{}: a binding row names '{}' '{}' (the CPU is arm9 or arm7, the kind wrap or native)", display(file), cells[0], cells[2]);
        bool found = false;
        for (const FnBody& f : program.functions) {
            const Cpu fcpu = program.set->images[f.image].cpu;
            if (f.entry == address && (fcpu == Cpu::arm7 ? 7 : 9) == cpu) found = true;
        }
        if (!found) fail("{}: no function of the {} program starts at 0x{:08x} (binding '{}')", display(file), cells[0], address, cells[3]);
        program.bindings[{cpu, address}] = kind;
    }
}

// knowledge/hints/outer_frame_returns.tsv (hand-written, each row with its disassembly evidence): the indirect calls whose callee is known to leave through an outer frame instead of
// coming back to the call's return address. A row names the CPU, the address of the call instruction and the address the call goes to; both must be code the exploration reached
// (a stale row is an error), and the call must be an indirect call there. Only these sites emit unwind_return (cpu/runtime.h).
void load_outer_returns(const fs::path& file, Program& program, const Explored& x) {
    if (!fs::exists(file)) return;
    const std::vector<u8> bytes = read_file(file);
    const std::string text(bytes.begin(), bytes.end());
    size_t at = text.find('\n');
    if (at == std::string::npos) return;
    ++at;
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
        if (cells.size() < 5 || cells[0].empty()) continue;
        const int cpu = cells[0] == "arm7" ? 7 : cells[0] == "arm9" ? 9 : 0;
        const u32 site = static_cast<u32>(std::strtoul(cells[1].c_str(), nullptr, 0)), callee = static_cast<u32>(std::strtoul(cells[2].c_str(), nullptr, 0));
        if (cpu == 0) fail("{}: a row names the CPU '{}' (arm9 or arm7)", display(file), cells[0]);
        if (cells[3] != "irq_entry") fail("{}: row 0x{:08x}: unwinds_to '{}' is not one the runtime has a frame for (irq_entry)", display(file), site, cells[3]);
        bool call_found = false, callee_found = false;
        for (size_t i = 0; i < program.set->images.size(); ++i) {
            if ((program.set->images[i].cpu == Cpu::arm7 ? 7 : 9) != cpu) continue;
            if (const auto it = x.code[i].find(site); it != x.code[i].end() && it->second.flow == Flow::indirect_call) call_found = true;
            if (x.code[i].contains(callee & ~1u)) callee_found = true;
        }
        if (!call_found) fail("{}: no indirect call of the {} program at 0x{:08x}: the evidence went stale", display(file), cells[0], site);
        if (!callee_found) fail("{}: 0x{:08x} is not code the {} exploration reached (the callee of the call at 0x{:08x})", display(file), callee, cells[0], site);
        program.outer_returns[{cpu, site}] = callee;
    }
}

}  // namespace

int command_recompile(const InstallPaths& paths, const RecompileOptions& options, JsonWriter& result) {
    if (options.stage != "analysis" && options.stage != "generate" && options.stage != "all" && options.stage != "tests") fail("unknown stage '{}': use analysis, generate, tests or all", options.stage);
    const bool generate = options.stage != "analysis" && options.stage != "tests";
    const auto start = std::chrono::steady_clock::now();

    const CodeAnalysis analysis = analyze_code(paths);
    std::println(stderr, "recompile: explored in {:.1f} s; building the function bodies", seconds_since(start));
    Program program = build_program(analysis.set, analysis.x);
    load_bindings(paths.knowledge / "hints" / "bindings.tsv", program);
    load_outer_returns(paths.knowledge / "hints" / "outer_frame_returns.tsv", program, analysis.x);
    if (options.stage == "tests") {
        // The CPU tests against Unicorn (emit_tests.cpp): they come from the same program map and emitter as the game code.
        TestsOptions to;
        to.out_dir = paths.local / "generated_tests";
        result.field("stage", options.stage);
        const bool ok = generate_tests(program, to, result);
        result.field("seconds", seconds_since(start));
        result.field("ok", ok);
        return ok ? 0 : 1;
    }

    std::map<std::string, u64> explored_by_group;
    for (size_t i = 0; i < analysis.set.images.size(); ++i)
        for (const auto& [address, insn] : analysis.x.code[i]) {
            (void)address;
            ++explored_by_group[group_of(analysis.set.images[i], insn.mode)];
        }

    emit::Stats stats;
    GenerateSummary gen;
    if (generate) {
        std::println(stderr, "recompile: generating C++ for {} functions in {:.1f} s", program.functions.size(), seconds_since(start));
        GenerateOptions go;
        go.out_dir = paths.local / "generated";
        go.shard_window = options.shard_window;
        gen = generate_program(program, go, stats);
        std::println(stderr, "recompile: generated {} files in {:.1f} s", gen.files, seconds_since(start));
    }

    // Unsupported instructions: image, address, state, bytes and LLVM's text.
    std::vector<UnsupportedRow> unsupported_rows;
    for (const emit::Unsupported& u : stats.unsupported) {
        const Image& im = analysis.set.images[u.image];
        std::string text = "(undecodable)";
        const std::span<const u8> bytes = std::span(im.bytes).subspan(u.address - im.base, std::min<size_t>(u.mode == Mode::thumb ? 4 : 4, im.size - (u.address - im.base)));
        try {
            const Disassembler d(im.isa(), u.mode);
            std::string t;
            if (d.disassemble(bytes, u.address, t)) text = t;
        } catch (const Failure&) {
        }
        unsupported_rows.push_back({im.label(), std::string(mode_name(u.mode)), hex(bytes.first(u.mode == Mode::thumb ? 2 : 4)), text, u.why, u.address});
    }

    if (generate) {
        auto text_at = [&](int image, u32 address) -> std::string {
            if (!address) return "";
            const Image& im = analysis.set.images[image];
            const auto it = analysis.x.code[image].find(address);
            if (it == analysis.x.code[image].end()) return "";
            std::string text;
            try {
                const Disassembler d(im.isa(), it->second.mode);
                d.disassemble(std::span(im.bytes).subspan(address - im.base, std::min<size_t>(4, im.size - (address - im.base))), address, text);
            } catch (const Failure&) {
            }
            return text;
        };
        // The indirect transfers dispatched at run time, by where the target comes from.
        std::vector<emit::TransferRecord> transfers = stats.transfers;
        std::sort(transfers.begin(), transfers.end(), [](const auto& x, const auto& y) { return std::tie(x.image, x.address) < std::tie(y.image, y.address); });
        std::string tsv = "cpu\timage\taddress\tmode\tkind\tclass\tdetail\tinstruction\n";
        for (const emit::TransferRecord& t : transfers) {
            const Image& im = analysis.set.images[t.image];
            tsv += std::format("{}\t{}\t0x{:08x}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(im.cpu), im.name, t.address, mode_name(t.mode), t.kind, t.target, t.detail, text_at(t.image, t.address));
        }
        write_text(paths.knowledge / "transfer_classes.tsv", tsv);
        // Polling loops.
        std::vector<emit::PollingLoop> polls = stats.polling_loops;
        std::sort(polls.begin(), polls.end(), [](const auto& x, const auto& y) { return std::tie(x.image, x.head) < std::tie(y.image, y.head); });
        std::string loops = "cpu\timage\tfunction\thead\tback_edges\tkind\tpolled\tregister\tread_by\texit_condition\talso_ended_by_a_counter\n";
        for (const emit::PollingLoop& p : polls) {
            const Image& im = analysis.set.images[p.image];
            std::string edges;
            for (const u32 b : p.back_edges) edges += std::format("{}0x{:08x}", edges.empty() ? "" : ",", b);
            std::string exit = text_at(p.image, p.flag_setter);
            if (!exit.empty()) exit += " ; ";
            exit += text_at(p.image, p.exit_branch);
            loops += std::format("{}\t{}\t0x{:08x}\t0x{:08x}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(im.cpu), im.name, p.function, p.head, edges, p.kind, p.address ? std::format("0x{:08x}", p.address) : std::string("computed address"),
                                p.address && layout::is_io(p.address) ? io_register_label(im.cpu, p.address) : std::string(), text_at(p.image, p.load), exit, p.bounded ? "yes" : "no");
        }
        write_text(paths.knowledge / "polling_loops.tsv", loops);
        // Constant accesses to the palette and OAM addresses the machine does not mirror (platform-bindings.tsv): the generator's evidence.
        std::vector<emit::Stats::MirrorSite> mirrors = stats.video_mirror_sites;
        std::sort(mirrors.begin(), mirrors.end(), [](const auto& x, const auto& y) { return std::tie(x.image, x.site, x.address, x.store) < std::tie(y.image, y.site, y.address, y.store); });
        mirrors.erase(std::unique(mirrors.begin(), mirrors.end(), [](const auto& x, const auto& y) { return std::tie(x.image, x.site, x.address, x.store) == std::tie(y.image, y.site, y.address, y.store); }), mirrors.end());
        std::string mirror_tsv = "cpu\timage\tsite\taddress\taccess\n";
        for (const auto& s : mirrors) {
            const Image& im = analysis.set.images[s.image];
            mirror_tsv += std::format("{}\t{}\t0x{:08x}\t0x{:08x}\t{}\n", cpu_name(im.cpu), im.name, s.site, s.address, s.store ? "store" : "load");
        }
        write_text(paths.knowledge / "video_mirror_sites.tsv", mirror_tsv);
    }

    const bool covered = program.orphan_instructions == 0;
    bool ok = unsupported_rows.empty() && covered;
    if (generate) ok = ok && stats.decoder_disagreements == 0 && stats.instructions >= program.unique_instructions;

    // data/local/reports/recompile.json (written by the tool from `result`).
    result.field("stage", options.stage);
    result.key("analysis").begin_object();
    result.field("functions", program.functions.size()).field("explored_instructions", program.unique_instructions + program.orphan_instructions);
    result.field("covered_by_function_bodies", program.unique_instructions).field("not_covered", program.orphan_instructions);
    result.field("shared_by_several_bodies", program.shared_instructions).field("body_instruction_total", program.body_instructions);
    result.key("not_covered_examples").begin_array();
    for (const auto& [image, address] : program.orphans) result.value(std::format("{}:{:08x}", analysis.set.images[image].label(), address));
    result.end_array();
    result.field("return_points", analysis.x.return_points.size()).field("unresolved_transfers_in_exploration", analysis.x.unresolved.size());
    result.end_object();

    JsonWriter summary;
    summary.begin_object();
    summary.field("game", "Nintendogs: Best Friends (USA)").field("note", "Generated by nintendogs-tool recompile from the extracted files. Do not edit by hand.");
    write_summary(summary, analysis, program, generate ? &stats : nullptr, generate ? &gen : nullptr, unsupported_rows, explored_by_group);
    summary.end_object();

    result.key("summary").json(summary.text());
    if (generate) {
        result.key("generated").begin_object();
        result.field("directory", display(paths.local / "generated"));
        result.field("shard_window_bytes", options.shard_window).field("shards", gen.shards).field("dispatch_tables", gen.dispatch_tables).field("dispatch_entries", gen.dispatch_entries);
        result.field("overlay_stubs", gen.overlay_stubs).field("overlay_stub_candidates_dropped", gen.stub_candidates_dropped).field("io_stubs", gen.io_stubs);
        result.field("files", gen.files).field("files_written", gen.files_written).field("files_unchanged", gen.files_unchanged).field("stale_files_removed", gen.stale_removed).field("bytes", gen.bytes);
        result.field("sha256", gen.sha256);
        result.key("foreign_files_left_alone").begin_array();
        for (const std::string& f : gen.foreign_files) result.value(f);
        result.end_array();
        result.end_object();
        // The summary is the only part of the report committed to knowledge/: deterministic, without timings or paths.
        write_text(paths.knowledge / "recompile_summary.json", summary.text());
    }
    result.field("seconds", seconds_since(start));
    result.field("ok", ok);
    return ok ? 0 : 1;
}

}  // namespace ndogs
