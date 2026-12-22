// nintendogs-tool boot --plan (DESIGN.txt section 8): the static boot path of both CPUs. From each CPU's entry point (and its autoload hook) the
// plan follows every direct call and tail branch through the program map, collecting the BIOS calls and the I/O registers the functions on the way
// touch, and ranks the registers nothing implements yet by device. What the path reaches through run-time dispatches is counted, not followed:
// the targets are known only at run time (nintendogs-tool run lists the ones taken).

#include <algorithm>
#include <deque>
#include <map>
#include <set>

#include "recompiler/analysis.h"
#include "recompiler/emit.h"
#include "recompiler/program.h"
#include "system/bios.h"
#include "system/devices.h"
#include "system/hardware_names.h"
#include "system/io.h"
#include "system/run.h"

namespace ndogs {

int command_boot_plan(const InstallPaths& paths, JsonWriter& result) {
    const CodeAnalysis analysis = analyze_code(paths);
    const Program program = build_program(analysis.set, analysis.x);
    const std::vector<IoReg> table = make_io_table();

    struct Node {
        int image;
        u32 entry;
    };
    std::map<std::string, std::pair<int, u32>> by_name;
    for (const FnBody& f : program.functions) by_name[program.function_name(f.image, f.entry)] = {f.image, f.entry};
    std::set<std::pair<int, u32>> seen;
    std::deque<Node> queue;
    std::vector<std::string> entry_names;
    // Entry points of the two CPUs: the functions found as entries (the header's entry addresses) and their autoload hooks.
    for (const FnBody& f : program.functions) {
        if (f.source != Source::entry && f.source != Source::autoload_hook) continue;
        const Image& image = analysis.set.images[f.image];
        if (image.overlay >= 0) continue;
        queue.push_back({f.image, f.entry});
        seen.insert({f.image, f.entry});
        entry_names.push_back(std::format("{} 0x{:08x} ({})", cpu_name(image.cpu), f.entry, f.source == Source::entry ? "entry" : "autoload hook"));
    }

    struct SwiUse {
        std::string first_function;
        u64 sites = 0;
    };
    struct RegUse {
        u64 loads = 0, stores = 0;
        std::string first_function;
        std::set<u8> widths;
    };
    std::map<std::pair<int, u32>, SwiUse> swis;               // (cpu index, what the SVC calls: hardware_names.h swi_called)
    std::map<std::pair<int, u32>, RegUse> registers;          // (cpu index, register address)
    u64 reached[2] = {0, 0}, dynamic[2] = {0, 0}, overlay_calls[2] = {0, 0};
    std::vector<std::string> order;
    emit::Stats stats;
    while (!queue.empty()) {
        const Node n = queue.front();
        queue.pop_front();
        const FnBody* f = program.find(n.image, n.entry);
        if (!f) continue;
        const Image& image = analysis.set.images[f->image];
        const int cpu = image.cpu == Cpu::arm9 ? 0 : 1;
        ++reached[cpu];
        const std::string where = std::format("{} 0x{:08x}", cpu_name(image.cpu), f->entry);
        if (order.size() < 60) order.push_back(where);
        for (const u32 address : f->addresses) {
            const Insn& insn = analysis.x.code[f->image].at(address);
            if (insn.flow == Flow::swi) {
                SwiUse& u = swis[{cpu, swi_called(insn.swi, insn.word & 0xFFFFFF)}];
                if (u.sites++ == 0) u.first_function = where;
            }
        }
        const size_t dispatched_before = stats.transfers.size();
        const emit::FunctionOut out = emit::emit_function(program, *f, stats);
        dynamic[cpu] += stats.transfers.size() - dispatched_before;  // the transfers the emitter could not resolve: dispatched at run time
        // The calls the emitter generated direct calls for: direct calls, tail calls and indirect transfers whose target it proved constant.
        for (const std::string& name : out.externs) {
            if (name.starts_with("ovs_")) {
                ++overlay_calls[cpu];
                continue;
            }
            const auto it = by_name.find(name);
            if (it != by_name.end() && seen.insert(it->second).second) queue.push_back({it->second.first, it->second.second});
        }
        for (const auto& [stub_cpu, address, width, store] : out.io_stubs) {
            RegUse& u = registers[{stub_cpu == 9 ? 0 : 1, address}];
            if (u.first_function.empty()) u.first_function = where;
            (store ? u.stores : u.loads) += 1;
            u.widths.insert(width);
        }
    }

    result.key("entries").begin_array();
    for (const std::string& e : entry_names) result.value(e);
    result.end_array();
    result.key("functions_reached_by_direct_calls").begin_object().field("arm9", reached[0]).field("arm7", reached[1]).end_object();
    result.key("run_time_dispatches_on_the_path").begin_object().field("arm9", dynamic[0]).field("arm7", dynamic[1]).end_object();
    result.key("calls_into_the_overlay_region").begin_object().field("arm9", overlay_calls[0]).field("arm7", overlay_calls[1]).end_object();
    result.key("first_functions_in_breadth_first_order").begin_array();
    for (const std::string& o : order) result.value(o);
    result.end_array();

    result.key("bios_calls").begin_array();
    for (const auto& [key, u] : swis) {
        const auto [cpu, number] = key;
        result.begin_object().field("cpu", cpu == 0 ? "arm9" : "arm7").field("swi", std::format("0x{:02x}", number)).field("name", std::string(swi_name(cpu == 0 ? Cpu::arm9 : Cpu::arm7, number)));
        result.field("status", bios_status(cpu, number)).field("sites", u.sites).field("first_function", u.first_function).end_object();
    }
    result.end_array();

    struct DeviceRow {
        u64 registers = 0, implemented = 0, loads = 0, stores = 0;
        std::vector<std::string> missing;
    };
    std::map<std::string, DeviceRow> devices;
    result.key("registers").begin_array();
    for (const auto& [key, u] : registers) {
        const auto [cpu, address] = key;
        bool implemented = false;
        for (const IoReg& r : table)
            if ((r.cpus & (1u << cpu)) && address >= r.address && address < r.address + r.width && (!u.loads || r.read) && (!u.stores || r.write)) implemented = true;
        if (cpu == 1 && address >= 0x04800000 && address < 0x04810000 && (!u.loads || wifi_models(address, false)) && (!u.stores || wifi_models(address, true))) implemented = true;
        const std::string device = io_device_of(cpu, address);
        const std::string name = io_register_label(cpu == 0 ? Cpu::arm9 : Cpu::arm7, address);
        DeviceRow& d = devices[device];
        ++d.registers;
        d.loads += u.loads;
        d.stores += u.stores;
        if (implemented) ++d.implemented;
        else if (d.missing.size() < 30) d.missing.push_back(std::format("{} {}", cpu == 0 ? "arm9" : "arm7", name));
        result.begin_object().field("cpu", cpu == 0 ? "arm9" : "arm7").field("address", std::format("0x{:08x}", address)).field("name", name).field("device", device);
        result.field("implemented", implemented).field("read_sites", u.loads).field("write_sites", u.stores).field("first_function", u.first_function).end_object();
    }
    result.end_array();

    std::vector<std::pair<std::string, DeviceRow>> ranked(devices.begin(), devices.end());
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        const u64 ua = a.second.registers - a.second.implemented, ub = b.second.registers - b.second.implemented;
        return ua != ub ? ua > ub : a.first < b.first;
    });
    result.key("hardware_frontier_by_device").begin_array();
    for (const auto& [device, d] : ranked) {
        result.begin_object().field("device", device).field("registers_reached", d.registers).field("implemented", d.implemented).field("unimplemented", d.registers - d.implemented);
        result.field("read_sites", d.loads).field("write_sites", d.stores);
        result.key("unimplemented_registers").begin_array();
        for (const std::string& m : d.missing) result.value(m);
        result.end_array().end_object();
    }
    result.end_array();
    result.key("frontier_of_the_whole_census").json([&] {
        JsonWriter w;
        write_static_frontier(w, paths);
        return w.text();
    }());
    result.field("ok", true);
    return 0;
}

}  // namespace ndogs
