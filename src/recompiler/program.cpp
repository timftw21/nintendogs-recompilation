#include "recompiler/program.h"

#include <set>
#include <unordered_set>

namespace ndogs {

std::string Program::tag(int image) const {
    const Image& im = set->images[image];
    if (im.cpu == Cpu::arm7) return "a7";
    return im.overlay >= 0 ? std::format("a9o{:02}", im.overlay) : "a9";
}

std::string Program::shard_tag(int image) const {
    const Image& im = set->images[image];
    if (im.cpu == Cpu::arm7) return std::format("a7_{}", im.name);
    return im.overlay >= 0 ? std::format("a9_ov{:02}", im.overlay) : std::format("a9_{}", im.name);
}

std::optional<u32> Program::word_at(int from_image, u32 address) const {
    const int image = set->find(set->images[from_image].cpu, address, from_image);
    if (image < 0) return std::nullopt;
    const Image& im = set->images[image];
    if (address < im.base || address - im.base + 4 > im.size) return std::nullopt;
    return load<u32>(im.bytes.data() + (address - im.base));
}

Resolved Program::resolve(int from_image, u32 address, Mode mode) const {
    Resolved r;
    r.address = address;
    r.mode = mode;
    bool overlay_region = false;
    const Image& from = set->images[from_image];
    const int image = set->find(from.cpu, address, from_image, &overlay_region);
    if (image >= 0) {
        r.image = image;
        if (const FnBody* f = find(image, address); f && f->mode == mode) {
            r.kind = Resolved::Kind::function;
        } else {
            r.kind = Resolved::Kind::not_entry;
            r.note = f ? std::format("0x{:08x} is a function entry in the other state", address) : std::format("0x{:08x} is not a function entry", address);
        }
        return r;
    }
    if (overlay_region) {
        r.kind = Resolved::Kind::overlay_stub;
        // The overlays that define a function there: the exploration's judgement of a reference can predate entries found
        // later (a function in a gap, a leaf in a pointer table), so the entries decide, not the recorded candidates.
        for (size_t k = 0; k < set->images.size(); ++k) {
            const Image& o = set->images[k];
            if (o.overlay < 0) continue;
            if (const FnBody* f = find(static_cast<int>(k), address); f && f->mode == mode) r.overlays.push_back(o.overlay);
        }
        return r;
    }
    r.kind = Resolved::Kind::outside;
    r.note = std::format("0x{:08x} is in no program image of the {}", address, cpu_name(from.cpu));
    return r;
}

Program::Successors Program::successors(int image, const Insn& i) const {
    Successors s;
    const Image& im = set->images[image];
    auto add_target = [&](u32 target) {
        if (im.contains(target)) s.targets.push_back(target);
    };
    switch (i.flow) {
        case Flow::normal:
        case Flow::call:
        case Flow::indirect_call:
        case Flow::swi:
            s.falls = true;
            break;
        case Flow::branch:
            add_target(i.target);
            s.falls = i.conditional();
            break;
        case Flow::ret:
        case Flow::exception_return:
            s.falls = i.conditional();
            break;
        case Flow::indirect_branch: {
            s.falls = i.conditional();
            if (i.literal && i.literal_width == 4) {
                if (const auto value = word_at(image, i.literal_address)) add_target(*value & ~1u);
            } else if (const auto it = tables[image].find(i.address); it != tables[image].end()) {
                const u32 table = i.address + 8;
                if (it->second.kind == TableKind::arm_add_pc) {
                    for (u32 k = 0; k < it->second.entries; ++k) add_target(table + 4 * k);
                } else if (it->second.kind == TableKind::arm_ldr_pc) {
                    for (u32 k = 0; k < it->second.entries; ++k)
                        if (const auto value = word_at(image, table + 4 * k)) add_target(*value & ~1u);
                }
            } else if (const auto rp = return_points[image].find(i.address); rp != return_points[image].end()) {
                add_target(rp->second & ~1u);
            }
            break;
        }
        case Flow::trap:
        case Flow::undefined:
            break;
    }
    return s;
}

Program build_program(const ImageSet& set, const Explored& x) {
    Program p;
    p.set = &set;
    p.x = &x;
    p.tables.resize(set.images.size());
    p.return_points.resize(set.images.size());

    for (const Site& t : x.tables) {
        TableInfo info;
        info.kind = t.note == "add pc" ? TableKind::arm_add_pc : TableKind::arm_ldr_pc;
        info.entries = t.value;
        p.tables[t.image][t.address] = info;
    }
    for (const Site& r : x.return_points) p.return_points[r.image][r.address] = r.value;

    // Overlay-region references: "<kind>\t<candidate overlays, comma separated, or none>".
    for (const Site& s : x.overlay_calls) {
        const size_t tab = s.note.find('\t');
        const std::string_view list = std::string_view(s.note).substr(tab + 1);
        std::vector<int> overlays;
        if (list != "none") {
            for (size_t at = 0; at < list.size();) {
                size_t end = list.find(',', at);
                if (end == std::string_view::npos) end = list.size();
                overlays.push_back(std::atoi(std::string(list.substr(at, end - at)).c_str()));
                at = end + 1;
            }
        }
        p.overlay_candidates[s.value] = overlays;
    }

    // Function entries, sorted.
    std::vector<FunctionEntry> entries = x.functions;
    std::sort(entries.begin(), entries.end(), [](const FunctionEntry& a, const FunctionEntry& b) { return std::tie(a.image, a.address) < std::tie(b.image, b.address); });
    for (const FunctionEntry& e : entries) {
        FnBody f;
        f.image = e.image;
        f.entry = e.address;
        f.mode = e.mode;
        f.source = e.source;
        p.index[Program::key(e.image, e.address)] = static_cast<u32>(p.functions.size());
        p.functions.push_back(std::move(f));
    }

    // Bodies: from each entry, follow the instructions that do not start another function.
    std::vector<std::unordered_map<u32, u32>> holders(set.images.size());  // image -> address -> number of bodies
    for (FnBody& f : p.functions) {
        const auto& code = x.code[f.image];
        std::vector<u32> stack{f.entry};
        std::unordered_set<u32> seen;
        while (!stack.empty()) {
            const u32 at = stack.back();
            stack.pop_back();
            if (!seen.insert(at).second) continue;
            if (at != f.entry && p.find(f.image, at)) continue;  // another function's entry: a tail call, not part of this body
            const auto it = code.find(at);
            if (it == code.end()) continue;  // not code the exploration reached: the emitter stops there
            f.addresses.push_back(at);
            const Insn& insn = it->second;
            const Program::Successors s = p.successors(f.image, insn);
            for (const u32 t : s.targets) stack.push_back(t);
            if (s.falls) stack.push_back(at + insn.size);
        }
        std::sort(f.addresses.begin(), f.addresses.end());
        p.body_instructions += f.addresses.size();
        for (const u32 a : f.addresses) ++holders[f.image][a];
    }
    for (size_t image = 0; image < set.images.size(); ++image) {
        for (const auto& [address, insn] : x.code[image]) {
            (void)insn;
            const auto it = holders[image].find(address);
            if (it == holders[image].end()) {
                ++p.orphan_instructions;
                if (p.orphans.size() < 16) p.orphans.emplace_back(static_cast<int>(image), address);
            } else {
                ++p.unique_instructions;
                if (it->second > 1) ++p.shared_instructions;
            }
        }
    }
    return p;
}

}  // namespace ndogs
