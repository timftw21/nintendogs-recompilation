#include "recompiler/census.h"

#include <map>
#include <print>
#include <set>

#include "install/assets.h"
#include "recompiler/analysis.h"
#include "recompiler/disasm.h"
#include "recompiler/explore.h"
#include "recompiler/gaps.h"
#include "system/hardware_names.h"

namespace ndogs {

namespace {

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

// Columns of the instruction tables: each CPU's code by state, overlays apart.
constexpr std::string_view kColumns[] = {"arm9.arm", "arm9.thumb", "overlays.arm", "overlays.thumb", "arm7.arm", "arm7.thumb"};
constexpr size_t kColumnCount = std::size(kColumns);

size_t column(const Image& image, Mode mode) {
    const size_t group = image.cpu == Cpu::arm7 ? 2 : image.overlay >= 0 ? 1 : 0;
    return group * 2 + (mode == Mode::thumb ? 1 : 0);
}

using Table = std::map<std::string, std::array<u64, kColumnCount>>;

std::string table_text(const Table& table, std::string_view first) {
    std::vector<std::pair<std::string, std::array<u64, kColumnCount>>> rows(table.begin(), table.end());
    auto total = [](const std::array<u64, kColumnCount>& r) {
        u64 t = 0;
        for (u64 n : r) t += n;
        return t;
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return total(a.second) > total(b.second); });
    std::string out(first);
    for (auto c : kColumns) out += std::format("\t{}", c);
    out += "\ttotal\n";
    for (const auto& [key, row] : rows) {
        out += key;
        for (u64 n : row) out += std::format("\t{}", n);
        out += std::format("\t{}\n", total(row));
    }
    return out;
}

std::string_view cp15_meaning(const Coprocessor& c) {
    const auto k = std::tuple(c.crn, c.opc1, c.crm, c.opc2);
    if (k == std::tuple(0, 0, 0, 0)) return "main ID";
    if (k == std::tuple(0, 0, 0, 1)) return "cache type";
    if (k == std::tuple(0, 0, 0, 2)) return "TCM size";
    if (k == std::tuple(1, 0, 0, 0)) return "control register";
    if (k == std::tuple(2, 0, 0, 0)) return "data cachable bits";
    if (k == std::tuple(2, 0, 0, 1)) return "instruction cachable bits";
    if (k == std::tuple(3, 0, 0, 0)) return "data write-buffer bits";
    if (k == std::tuple(5, 0, 0, 0)) return "data access permissions";
    if (k == std::tuple(5, 0, 0, 1)) return "instruction access permissions";
    if (k == std::tuple(5, 0, 0, 2)) return "data access permissions (extended)";
    if (k == std::tuple(5, 0, 0, 3)) return "instruction access permissions (extended)";
    if (c.crn == 6 && c.opc1 == 0 && c.opc2 == 0) return "protection region";
    if (k == std::tuple(7, 0, 0, 4)) return "wait for interrupt";
    if (k == std::tuple(7, 0, 5, 0)) return "invalidate instruction cache";
    if (k == std::tuple(7, 0, 5, 1)) return "invalidate instruction cache line";
    if (k == std::tuple(7, 0, 6, 0)) return "invalidate data cache";
    if (k == std::tuple(7, 0, 6, 1)) return "invalidate data cache line";
    if (k == std::tuple(7, 0, 6, 2)) return "invalidate data cache line by index";
    if (k == std::tuple(7, 0, 8, 2)) return "wait for interrupt";
    if (k == std::tuple(7, 0, 10, 1)) return "clean data cache line";
    if (k == std::tuple(7, 0, 10, 2)) return "clean data cache line by index";
    if (k == std::tuple(7, 0, 10, 4)) return "drain write buffer";
    if (k == std::tuple(7, 0, 13, 1)) return "prefetch instruction cache line";
    if (k == std::tuple(7, 0, 14, 1)) return "clean and invalidate data cache line";
    if (k == std::tuple(7, 0, 14, 2)) return "clean and invalidate data cache line by index";
    if (k == std::tuple(9, 0, 0, 0)) return "data cache lockdown";
    if (k == std::tuple(9, 0, 0, 1)) return "instruction cache lockdown";
    if (k == std::tuple(9, 0, 1, 0)) return "DTCM region";
    if (k == std::tuple(9, 0, 1, 1)) return "ITCM region";
    if (c.crn == 13) return "trace process ID";
    return "";
}

}  // namespace

bool write_code_census(const InstallPaths& paths, JsonWriter& summary) {
    const CodeAnalysis analysis = analyze_code(paths);
    const ImageSet& set = analysis.set;
    const Explored& x = analysis.x;

    const Disassembler dis[2][2] = {{Disassembler(Isa::v5te, Mode::arm), Disassembler(Isa::v5te, Mode::thumb)},
                                    {Disassembler(Isa::v4t, Mode::arm), Disassembler(Isa::v4t, Mode::thumb)}};
    u64 multiply_fallbacks = 0;
    auto text_of = [&](const Image& image, const Insn& i, std::string& text, bool count = false) {
        const auto& d = dis[image.cpu == Cpu::arm7][i.mode == Mode::thumb];
        bool fallback = false;
        const size_t size = d.disassemble(std::span(image.bytes).subspan(i.address - image.base, i.size), i.address, text, &fallback);
        if (count && fallback) ++multiply_fallbacks;
        return size;
    };

    Table mnemonics, forms;
    std::array<u64, kColumnCount> instructions{}, bytes{};
    std::string anomalies = "kind\tcpu\timage\taddress\tmode\tvalue\tnote\tdisassembly\n";
    u64 llvm_disagreements = 0;
    std::string swi = "cpu\timage\taddress\tmode\tswi\tfunction\n";
    std::map<std::tuple<int, u32>, u64> swi_counts;  // (cpu, what the SVC calls)
    struct Cp15 {
        u64 count = 0;
        std::vector<std::string> sites;
    };
    std::map<std::tuple<bool, u8, u8, u8, u8>, Cp15> cp15;
    std::map<std::pair<int, u8>, u64> other_coprocessor;  // (cpu, cp)
    std::string text;

    for (size_t index = 0; index < set.images.size(); ++index) {
        const Image& image = set.images[index];
        for (const auto& [address, i] : x.code[index]) {
            const size_t col = column(image, i.mode);
            const size_t size = text_of(image, i, text, true);
            if (i.flow == Flow::undefined) {
                if (size) ++llvm_disagreements;
                anomalies += std::format("undefined\t{}\t{}\t{}\t{}\t{:0{}x}\t{}{}\t{}\n", cpu_name(image.cpu), image.name, hex32(address), mode_name(i.mode),
                                         i.word, i.size * 2, i.why, size ? "; LLVM decodes it" : "", text);
                continue;
            }
            ++instructions[col];
            bytes[col] += i.size;
            if (!size || size != i.size) {
                ++llvm_disagreements;
                anomalies += std::format("llvm_disagrees\t{}\t{}\t{}\t{}\t{:0{}x}\t{}\t{}\n", cpu_name(image.cpu), image.name, hex32(address), mode_name(i.mode),
                                         i.word, i.size * 2, size ? std::format("LLVM size {}", size) : "LLVM cannot decode it", text);
                if (!size) continue;
            }
            mnemonics[instruction_mnemonic(text, i.cond)][col]++;
            forms[instruction_form(text, i.cond)][col]++;
            if (i.flow == Flow::swi) {
                const u32 called = swi_called(i.swi, i.word & 0xFFFFFF);   // a semihosting call is not a BIOS function
                swi += std::format("{}\t{}\t{}\t{}\t0x{:02x}\t{}\n", cpu_name(image.cpu), image.name, hex32(address), mode_name(i.mode), called, swi_name(image.cpu, called));
                swi_counts[{static_cast<int>(image.cpu), called}]++;
            }
            if (i.coprocessor.valid) {
                if (i.coprocessor.cp == 15 && i.coprocessor.transfer) {
                    auto& c = cp15[{i.coprocessor.read, i.coprocessor.opc1, i.coprocessor.crn, i.coprocessor.crm, i.coprocessor.opc2}];
                    ++c.count;
                    if (c.sites.size() < 6) c.sites.push_back(std::format("{}:{:08x}", image.name, address));
                } else {
                    other_coprocessor[{static_cast<int>(image.cpu), i.coprocessor.cp}]++;
                }
            }
        }
    }

    auto site_row = [&](std::string_view kind, const Site& s) {
        const Image& image = set.images[s.image];
        std::string dis_text;
        if (auto it = x.code[s.image].find(s.address); it != x.code[s.image].end()) text_of(image, it->second, dis_text);
        anomalies += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", kind, cpu_name(image.cpu), image.name, hex32(s.address), mode_name(s.mode), hex32(s.value), s.note, dis_text);
    };
    for (const auto& s : x.conflicts) site_row("conflict", s);
    for (const auto& s : x.outside) site_row("outside", s);
    // References into the shared overlay region from outside it: which overlays could be meant.
    {
        struct Target {
            u64 calls = 0, pointers = 0, other = 0;
            std::string candidates, first;
        };
        std::map<u32, Target> targets;
        for (const auto& s : x.overlay_calls) {
            Target& t = targets[s.value];
            (s.note == "call" ? t.calls : s.note == "pointer" ? t.pointers : t.other)++;
            if (t.first.empty()) {
                t.first = std::format("{}:{:08x}", set.images[s.image].name, s.address);
                for (int id : x.overlay_candidates.at(s.value)) t.candidates += std::format("{}{}", t.candidates.empty() ? "" : ",", id);
                if (t.candidates.empty()) t.candidates = "none";
            }
        }
        std::string out = "target\tmode\tcalls\tpointers\tother\tcandidate_overlays\tfirst_site\n";
        for (const auto& [target, t] : targets)
            out += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\n", hex32(target & ~1u), (target & 1) ? "thumb" : "arm", t.calls, t.pointers, t.other, t.candidates, t.first);
        write_text(paths.knowledge / "overlay_references.tsv", out);
    }
    for (const auto& s : x.rejected_pointers) site_row("rejected_pointer", s);

    write_text(paths.knowledge / "instruction_mnemonics.tsv", table_text(mnemonics, "mnemonic"));
    write_text(paths.knowledge / "instruction_forms.tsv", table_text(forms, "form"));
    write_text(paths.knowledge / "swi_sites.tsv", swi);
    write_text(paths.knowledge / "code_anomalies.tsv", anomalies);

    // Unresolved indirect transfers: the ranked queue for step 2.
    std::string unresolved = "cpu\timage\taddress\tmode\tkind\tdisassembly\n";
    for (const auto& s : x.unresolved) {
        const Image& image = set.images[s.image];
        text_of(image, x.code[s.image].at(s.address), text);
        unresolved += std::format("{}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(image.cpu), image.name, hex32(s.address), mode_name(s.mode), s.note, text);
    }
    write_text(paths.knowledge / "unresolved_transfers.tsv", unresolved);

    std::string tables = "cpu\timage\taddress\tmode\tkind\tentries\n";
    for (const auto& s : x.tables)
        tables += std::format("{}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(set.images[s.image].cpu), set.images[s.image].name, hex32(s.address), mode_name(s.mode), s.note, s.value);
    write_text(paths.knowledge / "jump_tables.tsv", tables);

    // Functions.
    std::vector<FunctionEntry> functions = x.functions;
    std::sort(functions.begin(), functions.end(), [](const auto& a, const auto& b) { return std::tie(a.image, a.address) < std::tie(b.image, b.address); });
    std::string fn = "cpu\timage\taddress\tmode\tfound_by\tfrom\n";
    std::map<std::string, std::map<std::string, u64>> by_source;  // image group -> source -> count
    for (const auto& f : functions) {
        const Image& image = set.images[f.image];
        const std::string from = f.from_image >= 0 ? std::format("{}:{:08x}", set.images[f.from_image].name, f.from) : "";
        fn += std::format("{}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(image.cpu), image.name, hex32(f.address), mode_name(f.mode), source_name(f.source), from);
        by_source[image.cpu == Cpu::arm7 ? "arm7" : image.overlay >= 0 ? "overlays" : "arm9"][std::string(source_name(f.source))]++;
    }
    write_text(paths.knowledge / "functions.tsv", fn);

    // Coverage per image.
    std::string coverage = "cpu\timage\tbase\tsize\tarm_bytes\tthumb_bytes\tliteral_bytes\ttable_bytes\tother_bytes\tcode_share\tfunctions\n";
    for (size_t index = 0; index < set.images.size(); ++index) {
        const Image& image = set.images[index];
        u64 counts[5]{};
        for (const u8 m : x.marks[index]) counts[m] += 2;
        if (image.size & 1) counts[x.marks[index].back()] -= 1;
        const u64 nfunctions = std::count_if(functions.begin(), functions.end(), [&](const auto& f) { return f.image == static_cast<int>(index); });
        coverage += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{:.1f}%\t{}\n", cpu_name(image.cpu), image.name, hex32(image.base), image.size, counts[1], counts[2], counts[3],
                                counts[4], counts[0], image.size ? 100.0 * static_cast<double>(counts[1] + counts[2]) / image.size : 0.0, nfunctions);
    }
    write_text(paths.knowledge / "code_coverage.tsv", coverage);
    GapSummary gaps;
    write_text(paths.knowledge / "code_gaps.tsv", gap_table(set, x, gaps));

    // I/O registers reached through constant addresses.
    struct IoStats {
        u64 loads = 0, stores = 0, sites = 0;
        std::set<u8> widths;
        std::string first;
    };
    std::map<std::tuple<int, u32, bool>, IoStats> io;  // (cpu, address, exact)
    for (const IoAccess& a : x.io) {
        const Image& image = set.images[a.image];
        auto& s = io[{static_cast<int>(image.cpu), a.address, a.exact}];
        (a.load ? s.loads : s.stores)++;
        ++s.sites;
        s.widths.insert(a.width);
        if (s.first.empty()) s.first = std::format("{}:{:08x}", image.name, a.site);
    }
    std::string io_text = "cpu\taddress\tregister\taccess\tloads\tstores\twidths\tfirst_site\n";
    std::set<std::pair<int, u32>> registers;
    std::set<std::pair<int, u32>> sites;
    for (const IoAccess& access : x.io) sites.emplace(access.image, access.site);
    for (const auto& [k, s] : io) {
        const auto [cpu, address, exact] = k;
        const std::string label = io_register_label(static_cast<Cpu>(cpu), address);
        std::string widths;
        for (u8 w : s.widths) widths += std::format("{}{}", widths.empty() ? "" : ",", w);
        io_text += std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\n", cpu_name(static_cast<Cpu>(cpu)), hex32(address), label, exact ? "exact" : "base+register", s.loads, s.stores,
                               widths, s.first);
        if (exact) registers.insert({cpu, address});
    }
    write_text(paths.knowledge / "io_registers.tsv", io_text);

    std::string cp15_text = "operation\topc1\tcrn\tcrm\topc2\tmeaning\tsites\tfirst_sites\n";
    for (const auto& [k, c] : cp15) {
        const auto [read, opc1, crn, crm, opc2] = k;
        std::string sites;
        for (const auto& s : c.sites) sites += (sites.empty() ? "" : ",") + s;
        cp15_text += std::format("{}\t{}\tc{}\tc{}\t{}\t{}\t{}\t{}\n", read ? "mrc" : "mcr", opc1, crn, crm, opc2,
                                 cp15_meaning({.valid = true, .read = read, .cp = 15, .opc1 = opc1, .crn = crn, .crm = crm, .opc2 = opc2}), c.count, sites);
    }
    write_text(paths.knowledge / "cp15_operations.tsv", cp15_text);

    // Summary.
    summary.key("code").begin_object();
    summary.field("rounds", x.rounds);
    summary.key("instructions").begin_object();
    for (size_t c = 0; c < kColumnCount; ++c) summary.field(kColumns[c], instructions[c]);
    summary.end_object();
    summary.key("code_bytes").begin_object();
    for (size_t c = 0; c < kColumnCount; ++c) summary.field(kColumns[c], bytes[c]);
    summary.end_object();
    summary.key("functions").begin_object();
    for (const auto& [group, sources] : by_source) {
        summary.key(group).begin_object();
        u64 total = 0;
        for (const auto& [source, n] : sources) {
            summary.field(source, n);
            total += n;
        }
        summary.field("total", total).end_object();
    }
    summary.end_object();
    summary.field("distinct_mnemonics", mnemonics.size()).field("distinct_forms", forms.size());
    summary.key("swi").begin_object();
    for (const auto& [k, n] : swi_counts) {
        const auto [cpu, number] = k;
        summary.field(std::format("{} 0x{:02x} {}", cpu_name(static_cast<Cpu>(cpu)), number, swi_name(static_cast<Cpu>(cpu), number)), n);
    }
    summary.end_object();
    u64 arm9_registers = 0, arm7_registers = 0;
    for (const auto& [cpu, address] : registers) (cpu == static_cast<int>(Cpu::arm9) ? arm9_registers : arm7_registers)++;
    summary.field("io_registers_arm9", arm9_registers).field("io_registers_arm7", arm7_registers).field("io_access_sites", sites.size());
    summary.field("io_bus_accesses", x.io.size());
    summary.field("cp15_operations", cp15.size());
    summary.key("other_coprocessor_instructions").begin_object();
    for (const auto& [k, n] : other_coprocessor) summary.field(std::format("{} p{}", cpu_name(static_cast<Cpu>(k.first)), k.second), n);
    summary.end_object();
    summary.key("gaps").begin_object();
    summary.field("runs", gaps.runs).field("bytes", gaps.bytes);
    for (const auto& [kind, c] : gaps.by_kind) summary.key(kind).begin_object().field("runs", c.runs).field("bytes", c.bytes).end_object();
    summary.end_object();
    summary.key("jump_table_shapes").begin_object();
    {
        std::map<std::string, u64> shapes;
        for (const auto& t : x.table_shapes) ++shapes[t.note];
        for (const auto& [shape, n] : shapes) summary.field(shape, n);
    }
    summary.end_object();
    summary.field("jump_tables", x.tables.size()).field("irq_handler_stores", x.irq_handlers.size()).field("return_points", x.return_points.size());
    summary.field("unresolved_transfers", x.unresolved.size()).field("undefined_reached", x.undefined.size()).field("conflicts", x.conflicts.size());
    summary.field("outside_targets", x.outside.size()).field("overlay_references_from_outside", x.overlay_calls.size());
    summary.field("rejected_pointers", x.rejected_pointers.size()).field("llvm_disagreements", llvm_disagreements);
    summary.field("llvm_multiply_fallbacks", multiply_fallbacks);
    summary.field("llvm_c", Disassembler::library_path());
    summary.field("files", "instruction_mnemonics.tsv, instruction_forms.tsv, functions.tsv, code_coverage.tsv, code_gaps.tsv, swi_sites.tsv, io_registers.tsv, cp15_operations.tsv, jump_tables.tsv, overlay_references.tsv, unresolved_transfers.tsv, code_anomalies.tsv");
    summary.end_object();
    return !llvm_disagreements && x.undefined.empty() && x.conflicts.empty() && x.outside.empty();
}

int command_census(const InstallPaths& paths, JsonWriter& result) {
    JsonWriter summary;
    summary.begin_object();
    summary.field("game", "Nintendogs: Best Friends (USA)").field("note", "Generated by nintendogs-tool census from the extracted files. Do not edit by hand.");
    const bool ok = write_code_census(paths, summary);
    write_asset_census(paths, summary);
    summary.end_object();
    write_text(paths.knowledge / "census.json", summary.text());
    result.field("ok", ok).field("census", "knowledge/census.json");
    result.key("summary").json(summary.text());
    return ok ? 0 : 1;
}

}  // namespace ndogs
