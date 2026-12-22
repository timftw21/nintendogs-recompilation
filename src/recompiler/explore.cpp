#include "recompiler/explore.h"

#include <array>
#include <charconv>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ndogs {

namespace {

constexpr u8 kMarkNone = 0, kMarkArm = 1, kMarkThumb = 2, kMarkLiteral = 3, kMarkTable = 4;
constexpr u32 kIoStart = 0x04000000, kIoEnd = 0x05000000;

bool is_io(u32 address) { return address >= kIoStart && address < kIoEnd; }

u32 shift_value(u32 value, Shift shift, u32 amount) {
    switch (shift) {
        case Shift::lsl: return amount >= 32 ? 0 : value << amount;
        case Shift::lsr: return amount >= 32 ? 0 : value >> amount;
        case Shift::asr: return amount >= 32 ? static_cast<u32>(static_cast<s32>(value) >> 31) : static_cast<u32>(static_cast<s32>(value) >> amount);
        case Shift::ror: return std::rotr(value, static_cast<int>(amount & 31));
    }
    return value;
}

// Does control continue to the next instruction?
bool falls_through(const Insn& i) {
    switch (i.flow) {
        case Flow::normal:
        case Flow::call:
        case Flow::indirect_call:
        case Flow::swi:
            return true;
        case Flow::branch:
        case Flow::indirect_branch:
        case Flow::ret:
        case Flow::exception_return:
            return i.conditional();
        case Flow::trap:
        case Flow::undefined:
            return false;
    }
    return false;
}

struct Work {
    int image;
    u32 address;
    Mode mode;
};

class Explorer {
public:
    Explorer(const ImageSet& set) : set_(set) {
        result_.code.resize(set.images.size());
        result_.marks.resize(set.images.size());
        decoded_.resize(set.images.size());
        leaders_.resize(set.images.size());
        for (size_t i = 0; i < set.images.size(); ++i) result_.marks[i].assign((set.images[i].size + 1) / 2, kMarkNone);
    }

    void seed(int image, u32 address, Mode mode, Source source, int from_image, u32 from) {
        if (image < 0 || !set_.images[image].code()) return;
        if ((address & 1) || (mode == Mode::arm && (address & 3))) {
            result_.conflicts.push_back({image, address, mode, "misaligned function entry", address});
            return;
        }
        const u64 key = (static_cast<u64>(image) << 32) | address;
        if (const auto [it, added] = entries_.emplace(key, mode); !added) {
            if (it->second != mode) result_.conflicts.push_back({image, address, mode, "function entered as ARM and Thumb", address});
            return;
        }
        result_.functions.push_back({image, address, mode, source, from_image, from});
        leaders_[image].insert(address);
        pending_.push_back({image, address, mode});
    }

    // Seeds a target seen from (image, site): resolves which image holds it.
    void seed_target(int from_image, u32 site, Mode site_mode, u32 target, Mode mode, Source source) {
        const Image& from = set_.images[from_image];
        bool overlay_region = false;
        const int image = set_.find(from.cpu, target, from_image, &overlay_region);
        if (image < 0 && overlay_region) {
            // From outside the overlay region the resident overlay is unknown: decided
            // once everything else is explored (resolve_overlay_references).
            if (deferred_keys_.insert(std::format("{}:{:08x}:{:08x}:{}", from_image, site, target, static_cast<int>(mode))).second)
                deferred_.push_back({from_image, site, site_mode, target, mode, source});
            return;
        }
        if (image < 0) {
            result_.outside.push_back({from_image, site, site_mode, std::string(source_name(source)), target | (mode == Mode::thumb ? 1u : 0u)});
            return;
        }
        if (!set_.images[image].code()) {
            result_.outside.push_back({from_image, site, site_mode, "target in a data image", target});
            return;
        }
        seed(image, target, mode, source, from_image, site);
    }

    // Seeds every overlay where a reference from outside the region starts a
    // plausible function, and records the candidates. Strong evidence goes first
    // (the target saves LR), and exploration runs again before weaker references
    // (a call to code that only follows a return) are judged, so literal pools
    // found meanwhile rule them out.
    // Returns whether it decided any reference (a decision that seeds nothing new must not end the exploration while
    // others wait for the weaker pass).
    bool resolve_overlay_references() {
        decided_.resize(deferred_.size(), false);
        for (const bool strong : {true, false}) {
            bool any = false;
            for (size_t n = 0; n < deferred_.size(); ++n) {
                if (decided_[n]) continue;
                const Deferred& d = deferred_[n];
                std::vector<int> seeds;
                for (size_t k = 0; k < set_.images.size(); ++k) {
                    const Image& o = set_.images[k];
                    if (o.overlay < 0 || !o.contains(d.target)) continue;
                    const int index = static_cast<int>(k);
                    const auto entry = entries_.find(key(index, d.target));
                    const bool known = entry != entries_.end() && entry->second == d.mode;
                    const bool shape = strong ? has_prologue(index, d.target, d.mode) : starts_function(index, d.target, d.mode, d.source == Source::pointer);
                    if (!known && !(shape && decodes_cleanly(index, d.target, d.mode))) continue;
                    seeds.push_back(index);
                }
                if (strong && seeds.empty()) continue;
                decided_[n] = true;
                any = true;
                for (const int index : seeds) seed(index, d.target, d.mode, d.source, d.from_image, d.site);
                if (!seeds.empty() || d.source != Source::pointer)
                    result_.overlay_calls.push_back({d.from_image, d.site, d.site_mode, std::string(source_name(d.source)),
                                                     d.target | (d.mode == Mode::thumb ? 1u : 0u)});
            }
            if (any) return true;
        }
        return false;
    }

    void mark_data(int image, u32 address) { mark(image, address, 4, kMarkTable, address, Mode::arm); }

    Explored run() {
        for (;;) {
            if (++result_.rounds > 512) fail("code exploration did not converge");
            while (!pending_.empty()) {
                const Work w = pending_.back();
                pending_.pop_back();
                trace(w);
            }
            const size_t before = result_.functions.size();
            propagate();
            if (!pending_.empty()) continue;  // a return point to trace
            if (result_.functions.size() == before) {
                pointer_scan();
                if (result_.functions.size() == before) {
                    const bool decided = resolve_overlay_references();
                    if (result_.functions.size() == before && !decided) {
                        gap_scan();
                        if (result_.functions.size() == before) break;
                    }
                }
            }
        }
        for (size_t i = 0; i < decoded_.size(); ++i)
            for (auto& [address, insn] : decoded_[i]) result_.code[i].emplace(address, std::move(insn));
        for (auto* list : {&result_.outside, &result_.overlay_calls, &result_.conflicts, &result_.undefined, &result_.return_points}) {
            auto order = [](const Site& a, const Site& b) { return std::tie(a.image, a.address, a.value, a.note) < std::tie(b.image, b.address, b.value, b.note); };
            auto same = [](const Site& a, const Site& b) { return a.image == b.image && a.address == b.address && a.value == b.value && a.note == b.note; };
            std::sort(list->begin(), list->end(), order);
            list->erase(std::unique(list->begin(), list->end(), same), list->end());
        }
        // Later pointer and gap passes can find additional entries for earlier references.
        for (const Site& ref : result_.overlay_calls) result_.overlay_candidates.try_emplace(ref.value);
        for (const FunctionEntry& fn : result_.functions) {
            const int overlay = set_.images[fn.image].overlay;
            if (overlay < 0) continue;
            const auto it = result_.overlay_candidates.find(fn.address | (fn.mode == Mode::thumb ? 1u : 0u));
            if (it != result_.overlay_candidates.end()) it->second.push_back(overlay);
        }
        for (auto& [address, candidates] : result_.overlay_candidates) std::ranges::sort(candidates);
        // Unresolved indirect transfers: those whose site never got a target.
        for (size_t i = 0; i < result_.code.size(); ++i)
            for (const auto& [address, insn] : result_.code[i]) {
                const bool indirect = insn.flow == Flow::indirect_branch || insn.flow == Flow::indirect_call;
                if (!indirect || resolved_.contains(key(static_cast<int>(i), address)) || register_targets_.contains(key(static_cast<int>(i), address))) continue;
                std::string kind = insn.flow == Flow::indirect_call ? "indirect call" : "indirect branch";
                if (insn.table != TableKind::none) kind += " (unbounded table)";
                result_.unresolved.push_back({static_cast<int>(i), address, insn.mode, kind, 0});
            }
        return std::move(result_);
    }

private:
    static u64 key(int image, u32 address) { return (static_cast<u64>(image) << 32) | address; }

    bool mark(int image, u32 address, u32 size, u8 kind, u32 site, Mode site_mode) {
        const Image& img = set_.images[image];
        if (!img.contains(address) || address - img.base + size > img.size) return false;
        auto& marks = result_.marks[image];
        for (u32 a = address; a < address + size; a += 2) {
            const u8 m = marks[(a - img.base) / 2];
            if (m == kMarkNone) continue;
            const bool code = kind == kMarkArm || kind == kMarkThumb;
            const bool existing_code = m == kMarkArm || m == kMarkThumb;
            if (!code && !existing_code) continue;  // literal and table words may coincide
            result_.conflicts.push_back({image, site, site_mode, std::format("0x{:08x} reached as {} and as {}", a, kind, m), a});
            return false;
        }
        for (u32 a = address; a < address + size; a += 2) {
            u8& m = marks[(a - img.base) / 2];
            if (!m) m = kind;
        }
        return true;
    }

    std::optional<u32> word_at(int image, u32 address) const {
        const Image& img = set_.images[image];
        if (address < img.base || address - img.base + 4 > img.size) return std::nullopt;
        return load<u32>(img.bytes.data() + (address - img.base));
    }

    // The word at `address` as code at `from` sees it (any image of the CPU).
    std::optional<u32> word_seen(int from, u32 address) const {
        return set_.load_word(from, address);
    }

    void trace(const Work& start) {
        const Image& img = set_.images[start.image];
        std::vector<std::pair<u32, Mode>> stack{{start.address, start.mode}};
        auto& decoded = decoded_[start.image];
        while (!stack.empty()) {
            auto [address, mode] = stack.back();
            stack.pop_back();
            if (!img.contains(address)) {
                result_.outside.push_back({start.image, address, mode, "flow runs past the image", address});
                continue;
            }
            if (auto it = decoded.find(address); it != decoded.end()) {
                if (it->second.mode != mode)
                    result_.conflicts.push_back({start.image, address, mode, "reached as ARM and as Thumb", address});
                continue;
            }
            if (result_.marks[start.image][(address - img.base) / 2] != kMarkNone) {
                result_.conflicts.push_back({start.image, address, mode, "control reaches data or the middle of an instruction", address});
                continue;
            }
            Insn insn;
            try {
                insn = decode(img.bytes, img.base, address, mode, img.isa());
            } catch (const Failure& f) {
                result_.outside.push_back({start.image, address, mode, f.what(), address});
                continue;
            }
            // The ARMv4T indirect call: MOV LR, PC; BX Rn (or MOV PC / LDR PC through a register). Control returns to the
            // instruction after the transfer, so it is a call, and that instruction is code.
            if (mode == Mode::arm && insn.flow == Flow::indirect_branch && !insn.literal && insn.table == TableKind::none && address >= img.base + 4) {
                if (const auto before = decoded.find(address - 4); before != decoded.end() && links_from_pc(before->second) &&
                    (!before->second.conditional() || (before->second.cond == insn.cond && !before->second.sets_flags)))
                    insn.flow = Flow::indirect_call;
            }
            if (!mark(start.image, address, insn.size, mode == Mode::arm ? kMarkArm : kMarkThumb, address, mode)) continue;
            const Insn& i = decoded.emplace(address, insn).first->second;
            const u32 next = address + i.size;

            if (i.flow == Flow::undefined) {
                result_.undefined.push_back({start.image, address, mode, std::string(i.why), i.word});
                continue;
            }
            if (i.literal) {
                const int holder = set_.find(img.cpu, i.literal_address, start.image);
                if (holder >= 0) mark(holder, i.literal_start(), std::max<u32>(i.literal_width, 2), kMarkLiteral, address, mode);
            }
            switch (i.flow) {
                case Flow::branch:
                    follow(start.image, address, mode, i.target, i.target_mode, stack, Source::tail);
                    break;
                case Flow::call:
                    seed_target(start.image, address, mode, i.target, i.target_mode, Source::call);
                    break;
                case Flow::indirect_branch:
                    if (i.literal && i.literal_width == 4) {
                        if (const auto value = word_seen(start.image, i.literal_address)) {
                            resolved_.insert(key(start.image, address));
                            const u32 target = load_pc_target(img.isa(), mode, *value);
                            follow(start.image, address, mode, target & ~1u, (target & 1) ? Mode::thumb : Mode::arm, stack, Source::literal_branch);
                        }
                    } else if (i.table != TableKind::none) {
                        table(start.image, i, stack);
                    }
                    break;
                default:
                    break;
            }
            if (falls_through(i)) stack.push_back({next, mode});
        }
    }

    // A direct branch: inside the image it continues this trace; elsewhere it is a tail call.
    void follow(int image, u32 site, Mode site_mode, u32 target, Mode mode, std::vector<std::pair<u32, Mode>>& stack, Source source) {
        const Image& img = set_.images[image];
        if (img.contains(target)) {
            if (mode == Mode::arm && (target & 3)) {
                result_.outside.push_back({image, site, site_mode, "misaligned ARM target", target});
                return;
            }
            leaders_[image].insert(target);
            stack.push_back({target, mode});
            return;
        }
        seed_target(image, site, site_mode, target, mode, source);
    }

    // How many entries a jump table has, from the shapes compilers and the SDK's assembly use:
    //   1. a CMP of the index register within four instructions (ADDLS PC ... after CMP Rn, #N: N + 1 entries);
    //   2. the same CMP further back, with nothing in between that sets flags, writes the index or is a branch target
    //      (flags would reach the ADDLS from elsewhere);
    //   3. SUBS Rd, Rs, #C; ADDPL PC, PC, Rd, LSL #2 after CMP Rs, #U; BGT/BHI/BGE/BHS default: the switch's range (U - C + 1 entries,
    //      one fewer for BGE and BHS), which must also be a run of unconditional branches;
    //   4. an unconditional ADD PC, PC, Rn, LSL #2 followed by a NOP (MOV Rm, Rm): a computed jump into a straight-line
    //      run (the unrolled division loop), one entry per instruction of the run up to its end.
    std::optional<u32> table_entries(int image, const Insn& i, std::string& shape) {
        const auto& decoded = decoded_[image];
        auto previous = [&](u32 at) -> const Insn* {
            const auto it = decoded.find(at - i.size);
            return it == decoded.end() || it->second.mode != i.mode || !falls_through(it->second) ? nullptr : &it->second;
        };
        if (i.table != TableKind::arm_add_pc && i.table != TableKind::arm_ldr_pc) return std::nullopt;
        // An unsigned upper bound: ADDLS after CMP Rn, #N is N + 1 entries, ADDLO N; unconditional after a BHI to the default as well.
        // A signed condition (GE, PL) after CMP Rn, #0 only says the index is not negative: shape 3 finds its upper bound.
        const bool unsigned_bound = i.cond == 14 || i.cond == 9 || i.cond == 3;
        u32 extra = i.cond == 3 ? 0 : 1;
        bool guarded = i.conditional();
        // The same proof is required even for a nearby CMP.
        u32 at = i.address;
        for (int back = 0; back < 24 && unsigned_bound; ++back) {
            const Insn* p = previous(at);
            if (!p) break;
            at = p->address;
            if (leaders_[image].contains(at + p->size)) break;
            if (!guarded && p->flow == Flow::branch && (p->cond == 8 || p->cond == 2) && p->target > i.address) {
                guarded = true;
                extra = p->cond == 8 ? 1 : 0;
                continue;
            }
            if (guarded && !p->conditional() && p->compare_reg == i.table_index) {
                shape = "compare";
                return p->compare_imm > 1024 ? std::nullopt : std::optional<u32>(p->compare_imm + extra);
            }
            if ((p->writes & (1u << i.table_index)) || p->sets_flags || p->flow != Flow::normal) break;
        }
        // 3: the bounds are immediates, or registers a literal load just set
        auto literal_before = [&](u32 at, u32 reg) -> std::optional<u32> {
            for (int back = 0; back < 3; ++back) {
                const auto it = decoded.find(at - 4 * (back + 1));
                if (it == decoded.end() || it->second.mode != Mode::arm || it->second.flow != Flow::normal || it->second.conditional()) return std::nullopt;
                if (it->second.literal && it->second.literal_width == 4 && it->second.memory.rt == reg && !it->second.memory.writeback) return word_seen(image, it->second.literal_address);
                if (it->second.writes & (1u << reg)) return std::nullopt;
            }
            return std::nullopt;
        };
        if (i.table == TableKind::arm_add_pc && (i.cond == 5 || i.cond == 10)) {
            const Insn* subs = previous(i.address);
            std::optional<u32> low_bound;
            u32 source = kNoReg;
            if (subs && subs->compare_reg == i.table_index && subs->compare_imm == 0) {  // CMP Rn, #0; ADDGE PC, PC, Rn, LSL #2
                source = i.table_index;
                low_bound = 0u;
            } else if (subs && subs->sets_flags && subs->value.op == Alu::sub && subs->value.rd == i.table_index && subs->value.rn != kNoReg) {
                source = subs->value.rn;
                if (subs->value.rm == kNoReg) low_bound = subs->value.imm;
                else if (subs->value.shift_amount == 0 && (subs->word & 0x0FF00FF0) == 0x00500000) low_bound = literal_before(subs->address, subs->value.rm);  // SUBS Rd, Rn, Rm
            }
            if (low_bound && !subs->conditional()) {
                const u32 low = *low_bound;
                u32 cursor = subs->address;
                for (int back = 0; back < 10; ++back) {
                    const auto it = decoded.find(cursor - 4);
                    if (it == decoded.end() || it->second.mode != Mode::arm) break;
                    cursor -= 4;
                    std::optional<u32> high_bound;
                    if (it->second.compare_reg == source) high_bound = it->second.compare_imm;
                    else if ((it->second.word & 0x0FFFFFF0) == (0x01500000u | (source << 16)) && it->second.mode == Mode::arm) high_bound = literal_before(cursor, it->second.word & 15);  // CMP Rs, Rm
                    if (!high_bound) {
                        if ((it->second.writes & (1u << source)) || (it->second.flow != Flow::normal && it->second.flow != Flow::branch)) break;
                        continue;
                    }
                    if (it->second.conditional()) break;
                    // The branch that sends out-of-range values to the default follows the CMP (instructions that leave the flags alone may sit between).
                    auto next = decoded.find(cursor + 4);
                    for (int skip = 0; skip < 3 && next != decoded.end() && next->second.flow != Flow::branch && !next->second.sets_flags; ++skip) next = decoded.find(next->first + 4);
                    if (next == decoded.end() || next->first >= subs->address || next->second.flow != Flow::branch) break;
                    const u8 c = next->second.cond;
                    const u32 high = *high_bound;
                    if (high < low || high - low > 1024) break;
                    if (c == 12 || c == 8) {  // BGT, BHI: the index is at most `high`
                        shape = "range";
                        return high - low + 1;
                    }
                    if (c == 10 || c == 2) {  // BGE, BHS: below `high`
                        shape = "range";
                        return high - low;
                    }
                    break;
                }
            }
        }
        // 4
        if (i.table == TableKind::arm_add_pc && i.cond == 14 && i.mode == Mode::arm) {
            const Image& image_ref = set_.images[image];
            Insn nop_insn;
            bool have_nop = false;
            if (image_ref.contains(i.address + 4)) {
                try {
                    nop_insn = decode(image_ref.bytes, image_ref.base, i.address + 4, Mode::arm, image_ref.isa());
                    have_nop = true;
                } catch (const Failure&) {
                }
            }
            if (have_nop && nop_insn.value.op == Alu::mov && nop_insn.value.rd == nop_insn.value.rm && nop_insn.value.rm != kNoReg && nop_insn.value.shift_amount == 0 && nop_insn.cond == 14) {
                u32 count = 0;
                const Image& img = set_.images[image];
                for (u32 a = i.address + 8; img.contains(a) && count < 1024; a += 4) {
                    ++count;
                    Insn j;
                    try {
                        j = decode(img.bytes, img.base, a, Mode::arm, img.isa());
                    } catch (const Failure&) {
                        return std::nullopt;
                    }
                    if (j.flow == Flow::undefined || j.unusual) return std::nullopt;
                    if (!falls_through(j)) {
                        shape = "unrolled run";
                        return count;
                    }
                }
            }
        }
        return std::nullopt;
    }

    void table(int image, const Insn& i, std::vector<std::pair<u32, Mode>>& stack) {
        std::string shape;
        const std::optional<u32> counted = table_entries(image, i, shape);
        if (!counted || *counted == 0) return;
        u32 entries = *counted;
        const u32 table = i.address + 8;
        // A table bounded by a range is a run of unconditional branches: a shorter run bounds it.
        if (i.table == TableKind::arm_add_pc && shape == "range") {
            const Image& img = set_.images[image];
            u32 run = 0;
            for (; run < entries; ++run) {
                if (!img.contains(table + 4 * run)) break;
                Insn j;
                try {
                    j = decode(img.bytes, img.base, table + 4 * run, Mode::arm, img.isa());
                } catch (const Failure&) {
                    break;
                }
                if (j.flow != Flow::branch || j.cond != 14) break;
            }
            if (run != entries) entries = run;
            if (entries == 0) return;
        }
        // ARM: ADDLS/LDRLS PC ... (or unconditional after a BHI to the default).
        const u32 bound_last = entries - 1;
        if (i.table == TableKind::arm_add_pc) {
            for (u32 k = 0; k <= bound_last; ++k) {
                leaders_[image].insert(table + 4 * k);
                stack.push_back({table + 4 * k, Mode::arm});
            }
        } else if (i.table == TableKind::arm_ldr_pc) {
            for (u32 k = 0; k <= bound_last; ++k) {
                const auto value = word_at(image, table + 4 * k);
                if (!value) return;
                mark(image, table + 4 * k, 4, kMarkTable, i.address, i.mode);
                const u32 target = load_pc_target(set_.images[image].isa(), i.mode, *value);
                follow(image, i.address, i.mode, target & ~1u, (target & 1) ? Mode::thumb : Mode::arm, stack, Source::jump_table);
            }
        } else {
            return;  // Thumb tables: resolved once their shape is known
        }
        resolved_.insert(key(image, i.address));
        result_.tables.push_back({image, i.address, i.mode, i.table == TableKind::arm_add_pc ? "add pc" : "ldr pc", entries});
        if (shape != "compare") result_.table_shapes.push_back({image, i.address, i.mode, shape, entries});
    }

    // Block-local constants: I/O addresses, register branch targets, IRQ vectors.
    void propagate() {
        result_.io.clear();
        result_.irq_handlers.clear();
        result_.return_points.clear();
        register_targets_.clear();
        for (size_t image = 0; image < decoded_.size(); ++image) {
            const Image& img = set_.images[image];
            std::vector<u32> order;
            order.reserve(decoded_[image].size());
            for (const auto& [address, insn] : decoded_[image]) order.push_back(address);
            std::sort(order.begin(), order.end());
            std::array<std::optional<u32>, 16> regs{};
            std::array<u8, 16> predicates{};
            const Insn* previous = nullptr;
            for (const u32 address : order) {
                const Insn& i = decoded_[image].at(address);
                const bool contiguous = previous && previous->address + previous->size == address && previous->mode == i.mode && falls_through(*previous);
                if (!contiguous || leaders_[image].contains(address) || previous->flow == Flow::swi ||
                    return_points_seen_.contains(key(static_cast<int>(image), previous->address)))
                    regs.fill(std::nullopt);
                else if (previous->flow == Flow::call || previous->flow == Flow::indirect_call) {
                    // Only unconditional, callee-saved values survive an SDK call in this census.
                    for (int r = 0; r < 15; ++r)
                        if (r < 4 || r == 12 || r == 14 || predicates[r] != 14) regs[r].reset();
                }
                previous = &i;
                const u32 pc = address + (i.mode == Mode::arm ? 8 : 4);
                auto value = [&](u8 r) -> std::optional<u32> {
                    if (r == kNoReg) return std::nullopt;
                    if (r == 15) return pc;
                    if (predicates[r] != 14 && predicates[r] != i.cond) return std::nullopt;
                    return regs[r];
                };

                if (i.memory.valid && !i.literal) {
                    const auto base = value(i.memory.rn);
                    if (base) {
                        const MemoryOp& m = i.memory;
                        u32 first = *base;
                        bool exact = true;
                        if (m.multiple || (m.pre && m.rm == kNoReg)) first += static_cast<u32>(m.offset);
                        else if (m.pre) {
                            const auto index = value(m.rm);
                            if (!index || (m.shift == Shift::ror && !m.shift_amount)) exact = false;
                            else {
                                const u32 offset = shift_value(*index, m.shift, m.shift_amount);
                                first += m.up ? offset : -offset;
                            }
                        }
                        const u32 count = m.multiple ? std::popcount(m.reglist) : m.width == 8 ? 2 : 1;
                        const u8 width = m.width == 8 ? 4 : img.cpu == Cpu::arm7 && m.sign && (first & 1) ? 1 : m.width;
                        first &= ~(width - 1u);
                        for (u32 n = 0; n < count; ++n) {
                            const u32 bus = first + 4 * n;
                            if (!is_io(bus)) continue;
                            result_.io.push_back({static_cast<int>(image), address, i.mode, bus, m.load, width, exact});
                            if (m.swap) result_.io.push_back({static_cast<int>(image), address, i.mode, bus, false, width, exact});
                        }
                        if (exact && !m.load && !m.multiple && m.width == 4 && is_irq_vector(img.cpu, first)) {
                            if (const auto handler = value(i.memory.rt); handler && *handler) {
                                result_.irq_handlers.push_back({static_cast<int>(image), address, i.mode, "store to the IRQ vector", *handler});
                                seed_target(static_cast<int>(image), address, i.mode, *handler & ~1u, (*handler & 1) ? Mode::thumb : Mode::arm, Source::irq_handler);
                            }
                        }
                    }
                }

                // The value the instruction writes (to rd, or to PC for MOV/ADD PC).
                std::optional<u32> result;
                if (i.literal && i.literal_width == 4 && i.memory.rt != kNoReg) {
                    result = word_seen(static_cast<int>(image), i.literal_address);
                } else if (i.value.op != Alu::none && i.value.rd != kNoReg) {
                    std::optional<u32> operand;
                    if (i.value.rm == kNoReg) operand = i.value.imm;
                    else if (const auto m = value(i.value.rm)) operand = shift_value(*m, i.value.shift, i.value.shift_amount);
                    const auto n = value(i.value.rn);
                    if (operand && (i.value.rn == kNoReg || n)) {
                        switch (i.value.op) {
                            case Alu::mov: result = *operand; break;
                            case Alu::mvn: result = ~*operand; break;
                            case Alu::add: result = *n + *operand; break;
                            case Alu::sub: result = *n - *operand; break;
                            case Alu::rsb: result = *operand - *n; break;
                            case Alu::and_: result = *n & *operand; break;
                            case Alu::orr: result = *n | *operand; break;
                            case Alu::eor: result = *n ^ *operand; break;
                            case Alu::bic: result = *n & ~*operand; break;
                            case Alu::none: break;
                        }
                    }
                }

                const bool register_transfer = (i.flow == Flow::indirect_branch || i.flow == Flow::indirect_call) && !i.literal && i.table == TableKind::none;
                if (register_transfer) {
                    // BX and BLX interwork; MOV/ADD PC stay in the current state.
                    const bool interworks = i.table_index != kNoReg;
                    const std::optional<u32> target = interworks ? value(i.table_index) : (i.value.rd == 15 ? result : std::nullopt);
                    if (target) {
                        register_targets_.insert(key(static_cast<int>(image), address));
                        const Mode mode = interworks ? ((*target & 1) ? Mode::thumb : Mode::arm) : i.mode;
                        const u32 aligned = mode == Mode::arm ? *target & ~3u : *target & ~1u;
                        seed_target(static_cast<int>(image), address, i.mode, aligned, mode, Source::register_target);
                    }
                }

                // LDR LR, =K; BX Rn: a call whose callee returns to K, not to the next instruction. K is code
                // that follows this transfer in the same function, or another function.
                if (i.flow == Flow::indirect_branch && !i.literal && i.table == TableKind::none) {
                    if (const auto lr = value(14); lr && (*lr & ~1u) != address + i.size) {
                        const Mode return_mode = (*lr & 1) ? Mode::thumb : Mode::arm;
                        const u32 return_to = *lr & (return_mode == Mode::thumb ? ~1u : ~3u);
                        if (return_points_seen_.insert(key(static_cast<int>(image), address)).second) {
                            bool overlay_region = false;
                            const int holder = set_.find(img.cpu, return_to, static_cast<int>(image), &overlay_region);
                            if (holder == static_cast<int>(image)) {
                                leaders_[image].insert(return_to);
                                pending_.push_back({holder, return_to, return_mode});
                            } else if (holder >= 0 || overlay_region) {
                                seed_target(static_cast<int>(image), address, i.mode, return_to, return_mode, Source::register_target);
                            }  // else: a return into the BIOS (the boot code's LR), which is never translated
                        }
                        result_.return_points.push_back({static_cast<int>(image), address, i.mode, "LR is a constant", return_to | (return_mode == Mode::thumb ? 1u : 0u)});
                    }
                }

                // A predicated definition is usable under the same condition only until NZCV changes.
                // MSR CPSR_c can also switch the bank holding r8-r14.
                for (int r = 0; r < 16; ++r)
                    if ((i.writes & (1u << r)) || (i.sets_flags && predicates[r] != 14) || (i.writes_control && r >= 8)) regs[r].reset();
                const u8 rd = i.literal ? i.memory.rt : i.value.rd;
                if (result && rd != kNoReg && rd != 15 && !(i.conditional() && i.sets_flags)) {
                    regs[rd] = result;
                    predicates[rd] = i.cond;
                }
            }
        }
    }

    static bool is_irq_vector(Cpu cpu, u32 address) {
        if (cpu == Cpu::arm9) return address == 0x027C3FFC;  // the top of DTCM, where this build places it
        return address == 0x0380FFFC || address == 0x03FFFFFC;
    }

    // A function pointer must point at a push that saves LR...
    bool has_prologue(int image, u32 address, Mode mode) const {
        const Image& img = set_.images[image];
        if (mode == Mode::thumb) {
            if ((address & 1) || !img.contains(address) || address - img.base + 2 > img.size) return false;
            return (load<u16>(img.bytes.data() + (address - img.base)) & 0xFF00) == 0xB500;
        }
        const auto w = word_at(image, address);
        return w && !(address & 3) && ((*w & 0xFFFF4000) == 0xE92D4000 || *w == 0xE52DE004);
    }

    // Where the resident overlay is unknown, a target counts as a function start
    // in an overlay when it saves LR, or (for calls) begins the overlay or follows
    // an unconditional return or branch.
    bool starts_function(int image, u32 address, Mode mode, bool pointer) const {
        if (has_prologue(image, address, mode)) return true;
        if (pointer) return false;
        const Image& img = set_.images[image];
        if (address == img.base) return true;
        const u32 size = mode == Mode::arm ? 4 : 2;
        if (address - img.base < size) return false;
        try {
            const Insn before = decode(img.bytes, img.base, address - size, mode, img.isa());
            const bool ends = !before.conditional() && (before.flow == Flow::ret || before.flow == Flow::exception_return ||
                                                       before.flow == Flow::branch || before.flow == Flow::indirect_branch);
            return ends;
        } catch (const Failure&) {
            return false;
        }
    }

    // ...and its body must decode and stay clear of data and of known code in the other state.
    bool decodes_cleanly(int image, u32 address, Mode mode) const {
        const Image& img = set_.images[image];
        std::vector<std::pair<u32, Mode>> stack{{address, mode}};
        std::unordered_set<u32> seen;
        const auto& marks = result_.marks[image];
        while (!stack.empty() && seen.size() < 20000) {
            auto [a, m] = stack.back();
            stack.pop_back();
            if (!seen.insert(a).second) continue;
            if (!img.contains(a)) return false;
            const u8 here = marks[(a - img.base) / 2];
            if (here == kMarkLiteral || here == kMarkTable) return false;
            if (here != kMarkNone && here != (m == Mode::arm ? kMarkArm : kMarkThumb)) return false;
            if (here != kMarkNone) {
                if (!decoded_[image].contains(a)) return false;  // second half of a Thumb pair
                continue;
            }
            Insn i;
            try {
                i = decode(img.bytes, img.base, a, m, img.isa());
            } catch (const Failure&) {
                return false;
            }
            if (i.flow == Flow::undefined || i.flow == Flow::trap || i.unusual) return false;
            if (i.size == 4 && marks[(a - img.base) / 2 + 1] != kMarkNone) return false;
            if (i.flow == Flow::branch && img.contains(i.target)) stack.push_back({i.target, i.target_mode});
            if (falls_through(i)) stack.push_back({a + i.size, m});
        }
        return stack.empty();
    }

    // Runs of unreached bytes that are functions: see judge_gap_code. A candidate starts at the first word of a gap, or after
    // a word that ends a function (a return or an unconditional branch) inside it. Accepted candidates become entries with
    // the source `gap`; the scan repeats until nothing new is accepted, since a call to an accepted function validates its callers.
    bool gap_scan() {
        bool any = false;
        const IsEntry is_entry = [&](int image, u32 address) { return entries_.contains(key(image, address)); };
        for (bool progress = true; progress;) {
            progress = false;
            for (size_t index = 0; index < set_.images.size(); ++index) {
                const Image& img = set_.images[index];
                if (!img.code()) continue;
                const auto& marks = result_.marks[index];
                const size_t n = marks.size();
                for (size_t h = 0; h < n;) {
                    if (marks[h] != kMarkNone) {
                        ++h;
                        continue;
                    }
                    size_t end = h;
                    while (end < n && marks[end] == kMarkNone) ++end;
                    const u32 gap_begin = img.base + static_cast<u32>(h) * 2, gap_end = img.base + static_cast<u32>(end) * 2;
                    u32 skip_to = 0;
                    for (u32 a = (gap_begin + 3) & ~3u; a + 4 <= gap_end; a += 4) {
                        if (a <= skip_to) continue;
                        // Every word of a gap may start a function: a run of unreached bytes can begin with the literal pool of the
                        // function before it, and the judge's rules (an unconditional start, no conditional before the flags are set,
                        // every path ending in a return or a branch to a known entry) keep data out.
                        if (entries_.contains(key(static_cast<int>(index), a))) continue;
                        const GapVerdict verdict = judge_gap_code(set_, result_.marks, is_entry, static_cast<int>(index), a);
                        if (!verdict.ok) {
                            // A call into another run of unreached code: that run is a function if it is code on its own.
                            if (verdict.missing && !entries_.contains(key(static_cast<int>(index), verdict.missing)) && judge_gap_code(set_, result_.marks, is_entry, static_cast<int>(index), verdict.missing).ok) {
                                seed(static_cast<int>(index), verdict.missing, Mode::arm, Source::gap, -1, 0);
                                any = progress = true;
                            }
                            continue;
                        }
                        seed(static_cast<int>(index), start_before(static_cast<int>(index), (gap_begin + 3) & ~3u, a, is_entry), Mode::arm, Source::gap, -1, 0);
                        skip_to = verdict.last;
                        any = progress = true;
                    }
                    h = end;
                }
            }
            while (!pending_.empty()) {
                const Work w = pending_.back();
                pending_.pop_back();
                trace(w);
            }
        }
        return any;
    }

    // The judge refuses a function that branches into the middle of another and then accepts a word of it past those branches. Its start is the first word of the run
    // from which control comes straight down to `found`.
    u32 start_before(int image, u32 run_begin, u32 found, const IsEntry& is_entry) const {
        const Image& img = set_.images[image];
        u32 first = found;
        while (first > run_begin && falls_through(decode(img.bytes, img.base, first - 4, Mode::arm, img.isa()))) first -= 4;
        for (; first < found; first += 4)
            if (judge_gap_code(set_, result_.marks, is_entry, image, first, true).ok) return first;
        return found;
    }

    // A pointer in a table of proven function pointers (a vtable, a callback array) may name a leaf function that never saves LR.
    bool in_pointer_table(size_t source, u32 offset) const {
        const Image& img = set_.images[source];
        auto pointer_at = [&](long long o, bool& proven) {
            proven = false;
            if (o < 0 || o + 4 > static_cast<long long>(img.size)) return false;
            const u32 value = load<u32>(img.bytes.data() + o);
            if (value & 1) return false;
            const int target = set_.find(img.cpu, value, static_cast<int>(source));
            if (target < 0 || !set_.images[target].code() || set_.images[target].overlay >= 0) return false;
            proven = entries_.contains(key(target, value));
            return true;
        };
        u32 run = 1, proven_count = 0;
        for (const int direction : {-1, 1}) {
            for (int step = 1; step <= 8; ++step) {
                bool proven;
                if (!pointer_at(static_cast<long long>(offset) + 4LL * direction * step, proven)) break;
                ++run;
                proven_count += proven;
            }
        }
        return run >= 3 && proven_count >= 2;
    }

    void pointer_scan() {
        for (size_t source = 0; source < set_.images.size(); ++source) {
            const Image& img = set_.images[source];
            const auto& marks = result_.marks[source];
            for (u32 off = 0; off + 4 <= img.size; off += 4) {
                const u8 m0 = marks[off / 2], m1 = marks[off / 2 + 1];
                if (m0 == kMarkArm || m0 == kMarkThumb || m1 == kMarkArm || m1 == kMarkThumb) continue;
                const u32 value = load<u32>(img.bytes.data() + off);
                const Mode mode = (value & 1) ? Mode::thumb : Mode::arm;
                const u32 target = value & ~1u;
                bool overlay_region = false;
                const int image = set_.find(img.cpu, target, static_cast<int>(source), &overlay_region);
                if (image < 0 && overlay_region) {
                    if (pointers_seen_.insert(key(static_cast<int>(source), off)).second && (value & (mode == Mode::arm ? 3u : 0u)) == 0)
                        seed_target(static_cast<int>(source), img.base + off, Mode::arm, target, mode, Source::pointer);
                    continue;
                }
                if (image < 0 || !set_.images[image].code()) continue;
                if (entries_.contains(key(image, target))) continue;
                const u8 there = result_.marks[image][(target - set_.images[image].base) / 2];
                if (there != kMarkNone) continue;  // inside known code or data
                if (!has_prologue(image, target, mode)) {
                    // A leaf in a table of other proven function pointers.
                    if (mode != Mode::arm || !in_pointer_table(source, off)) continue;
                    const IsEntry is_entry = [&](int im, u32 address) { return entries_.contains(key(im, address)); };
                    if (!judge_gap_code(set_, result_.marks, is_entry, image, target).ok) continue;
                    seed(image, target, mode, Source::pointer, static_cast<int>(source), img.base + off);
                    continue;
                }
                if (!decodes_cleanly(image, target, mode)) {
                    if (checked_.insert(key(image, value)).second)
                        result_.rejected_pointers.push_back({static_cast<int>(source), img.base + off, mode, "starts with a push of LR but does not decode cleanly", value});
                    continue;
                }
                seed(image, target, mode, Source::pointer, static_cast<int>(source), img.base + off);
            }
        }
    }

    const ImageSet& set_;
    Explored result_;
    std::vector<std::unordered_map<u32, Insn>> decoded_;
    std::vector<std::unordered_set<u32>> leaders_;
    std::unordered_map<u64, Mode> entries_;
    std::unordered_set<u64> resolved_, register_targets_, checked_, pointers_seen_, return_points_seen_;
    std::vector<Work> pending_;
    struct Deferred {
        int from_image;
        u32 site;
        Mode site_mode;
        u32 target;
        Mode mode;
        Source source;
    };
    std::vector<Deferred> deferred_;
    std::vector<bool> decided_;
    std::unordered_set<std::string> deferred_keys_;
};

}  // namespace

GapVerdict judge_gap_code(const ImageSet& set, const std::vector<std::vector<u8>>& marks, const IsEntry& is_entry, int image_index, u32 start, bool shares_tails) {
    GapVerdict v;
    auto reject = [&](std::string reason) {
        v.ok = false;
        v.reason = std::move(reason);
        return v;
    };
    const Image& img = set.images[image_index];
    if (start & 3) return reject("misaligned");
    std::vector<u32> stack{start};
    std::unordered_set<u32> seen;
    std::unordered_set<u32> literals;
    u32 first_flag_setter = 0xFFFFFFFFu, first_conditional = 0xFFFFFFFFu;
    while (!stack.empty()) {
        const u32 a = stack.back();
        stack.pop_back();
        if (!seen.insert(a).second) continue;
        if (literals.contains(a)) return reject("branch into a literal");
        if (!img.contains(a) || a + 4 > img.base + img.size) return reject("runs past the image");
        const size_t half = (a - img.base) / 2;
        if (marks[image_index][half] != kMarkNone || marks[image_index][half + 1] != kMarkNone) {
            if (a != start && is_entry(image_index, a) && marks[image_index][half] == kMarkArm) continue;  // a tail call into a known function
            return reject("runs into code, a literal or a table that is already marked");
        }
        Insn i;
        try {
            i = decode(img.bytes, img.base, a, Mode::arm, img.isa());
        } catch (const Failure&) {
            return reject("undecodable");
        }
        if (i.flow == Flow::undefined) return reject("undefined word");
        if (i.flow == Flow::trap || i.unusual) return reject("trap or lone Thumb half");
        if (i.coprocessor.valid && !(img.cpu == Cpu::arm9 && i.coprocessor.cp == 15 && i.coprocessor.transfer)) return reject("coprocessor instruction");
        ++v.instructions;
        if (i.cond != 14) {
            ++v.conditional;
            first_conditional = std::min(first_conditional, a);
        }
        if (i.sets_flags) first_flag_setter = std::min(first_flag_setter, a);
        v.last = std::max(v.last, a);
        if (v.instructions > 4000) return reject("longer than any function");
        if (i.literal) {
            const int holder = set.find(img.cpu, i.literal_start(), image_index);
            if (holder < 0) return reject("a literal outside every image");
            for (u32 n = 0; n < i.literal_width; n += 2) {
                const u32 at = i.literal_start() + n;
                if (!set.images[holder].contains(at)) return reject("literal runs past the image");
                const u8 lm = marks[holder][(at - set.images[holder].base) / 2];
                if (lm == kMarkArm || lm == kMarkThumb) return reject("a literal on code");
                if (holder == image_index) {
                    if (seen.contains(at & ~3u)) return reject("a literal on candidate code");
                    literals.insert(at & ~3u);
                }
            }
        }
        switch (i.flow) {
            case Flow::branch: {
                const int t = set.find(img.cpu, i.target, image_index);
                if (t == image_index) {
                    const size_t th = (i.target - img.base) / 2;
                    if (i.target_mode != Mode::arm) return reject("branch to Thumb state");
                    if (marks[image_index][th] == kMarkNone) stack.push_back(i.target);
                    else if (!((shares_tails || is_entry(image_index, i.target)) && marks[image_index][th] == kMarkArm)) return reject("branch into the middle of code");
                } else if (t < 0 || !is_entry(t, i.target)) {
                    bool overlay_region = false;
                    set.find(img.cpu, i.target, image_index, &overlay_region);
                    if (!overlay_region) return reject("branch to no known function");
                }
                break;
            }
            case Flow::call: {
                bool overlay_region = false;
                const int t = set.find(img.cpu, i.target, image_index, &overlay_region);
                if (!overlay_region && (t < 0 || !is_entry(t, i.target))) {
                    if (t == image_index && !(i.target & 3) && i.target_mode == Mode::arm) v.missing = i.target;
                    return reject("call to something that is not a known function");
                }
                break;
            }
            default:
                break;
        }
        const bool falls = i.flow == Flow::normal || i.flow == Flow::call || i.flow == Flow::indirect_call || i.flow == Flow::swi || ((i.flow == Flow::branch || i.flow == Flow::indirect_branch || i.flow == Flow::ret || i.flow == Flow::exception_return) && i.conditional());
        if (falls) stack.push_back(a + 4);
    }
    if (v.instructions == 0) return reject("empty");
    // Compiler output is conditional only after something set the flags; data that decodes as code is conditional anywhere.
    if (v.conditional && first_conditional <= first_flag_setter) return reject("a conditional instruction before any sets the flags");
    if (v.conditional * 10 > v.instructions * 6) return reject("too many conditional instructions for compiler output");
    v.ok = true;
    return v;
}

std::string_view source_name(Source s) {
    switch (s) {
        case Source::entry: return "entry";
        case Source::autoload_hook: return "autoload_hook";
        case Source::sinit: return "sinit";
        case Source::call: return "call";
        case Source::tail: return "tail";
        case Source::literal_branch: return "literal_branch";
        case Source::register_target: return "register_target";
        case Source::jump_table: return "jump_table";
        case Source::irq_handler: return "irq_handler";
        case Source::pointer: return "pointer";
        case Source::gap: return "gap";
    }
    return "?";
}

Entries load_entries(const fs::path& local) {
    const auto bytes = read_file(local / "rom" / "entries.tsv");
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Entries e;
    if (!text.starts_with("cpu\tkind\taddress\n") && !text.starts_with("cpu\tkind\taddress\r\n")) fail("entries.tsv: unexpected header");
    size_t start = text.find('\n') + 1;
    std::set<std::pair<Cpu, Source>> seen;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty()) continue;
        const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        if (t1 == std::string_view::npos || t2 == std::string_view::npos) fail("entries.tsv: malformed row");
        if (line.substr(0, t1) != "arm9" && line.substr(0, t1) != "arm7") fail("entries.tsv: unknown CPU");
        const auto kind = line.substr(t1 + 1, t2 - t1 - 1);
        if (kind != "entry" && kind != "autoload_hook") fail("entries.tsv: unknown entry kind");
        const Cpu cpu = line.substr(0, t1) == "arm9" ? Cpu::arm9 : Cpu::arm7;
        const Source source = kind == "entry" ? Source::entry : Source::autoload_hook;
        if (!seen.emplace(cpu, source).second) fail("entries.tsv: duplicate entry");
        u32 address = 0;
        const auto digits = line.substr(t2 + 1);
        const auto [last, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), address, 16);
        if (ec != std::errc{} || last != digits.data() + digits.size()) fail("entries.tsv: invalid address");
        e.list.emplace_back(cpu, source, address);
    }
    if (seen.size() != 4) fail("entries.tsv: expected an entry and an autoload hook for each CPU");
    return e;
}

Explored explore(const ImageSet& images, const Entries& entries) {
    Explorer x(images);
    for (const auto& [cpu, source, address] : entries.list) {
        const int image = images.find(cpu, address & ~1u, -1);
        if (image < 0 || !images.images[image].code()) fail("invalid {} {} at 0x{:08x}", cpu_name(cpu), source_name(source), address);
        x.seed(image, address & ~1u, (address & 1) ? Mode::thumb : Mode::arm, source, -1, 0);
    }
    for (size_t i = 0; i < images.images.size(); ++i) {
        const Image& img = images.images[i];
        if (img.overlay < 0) continue;
        for (u32 at = img.sinit_start; at < img.sinit_end; at += 4) {
            if (!img.contains(at) || img.sinit_end > img.base + img.size || (img.sinit_end - at) % 4) fail("bad initializer table in {}", img.label());
            const u32 value = load<u32>(img.bytes.data() + (at - img.base));
            x.mark_data(static_cast<int>(i), at);
            if (value) x.seed_target(static_cast<int>(i), at, Mode::arm, value & ~1u, (value & 1) ? Mode::thumb : Mode::arm, Source::sinit);
        }
    }
    return x.run();
}

}  // namespace ndogs
