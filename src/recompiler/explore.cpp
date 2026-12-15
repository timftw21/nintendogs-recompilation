#include "recompiler/explore.h"

#include <array>
#include <charconv>
#include <optional>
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
        if (mode == Mode::arm && (address & 3)) return;
        const u64 key = (static_cast<u64>(image) << 32) | address;
        if (!entries_.insert(key).second) return;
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
    void resolve_overlay_references() {
        decided_.resize(deferred_.size(), false);
        for (const bool strong : {true, false}) {
            bool any = false;
            for (size_t n = 0; n < deferred_.size(); ++n) {
                if (decided_[n]) continue;
                const Deferred& d = deferred_[n];
                std::string candidates;
                std::vector<int> seeds;
                for (size_t k = 0; k < set_.images.size(); ++k) {
                    const Image& o = set_.images[k];
                    if (o.overlay < 0 || !o.contains(d.target)) continue;
                    const int index = static_cast<int>(k);
                    const bool known = entries_.contains(key(index, d.target));
                    const bool shape = strong ? has_prologue(index, d.target, d.mode) : starts_function(index, d.target, d.mode, d.source == Source::pointer);
                    if (!known && !(shape && decodes_cleanly(index, d.target, d.mode))) continue;
                    candidates += std::format("{}{}", candidates.empty() ? "" : ",", o.overlay);
                    seeds.push_back(index);
                }
                if (strong && seeds.empty()) continue;
                decided_[n] = true;
                any = true;
                for (const int index : seeds) seed(index, d.target, d.mode, d.source, d.from_image, d.site);
                if (!candidates.empty() || d.source != Source::pointer)
                    result_.overlay_calls.push_back({d.from_image, d.site, d.site_mode, std::format("{}\t{}", source_name(d.source), candidates.empty() ? "none" : candidates),
                                                     d.target | (d.mode == Mode::thumb ? 1u : 0u)});
            }
            if (any) return;
        }
    }

    void mark_data(int image, u32 address) { mark(image, address, 4, kMarkTable, address, Mode::arm); }

    Explored run() {
        for (;;) {
            ++result_.rounds;
            while (!pending_.empty()) {
                const Work w = pending_.back();
                pending_.pop_back();
                trace(w);
            }
            const size_t before = result_.functions.size();
            propagate();
            if (result_.functions.size() == before) {
                pointer_scan();
                if (result_.functions.size() == before) {
                    resolve_overlay_references();
                    if (result_.functions.size() == before) break;
                }
            }
            if (result_.rounds > 64) break;
        }
        for (size_t i = 0; i < decoded_.size(); ++i)
            for (auto& [address, insn] : decoded_[i]) result_.code[i].emplace(address, std::move(insn));
        for (auto* list : {&result_.outside, &result_.overlay_calls, &result_.conflicts, &result_.undefined}) {
            auto order = [](const Site& a, const Site& b) { return std::tie(a.image, a.address, a.value, a.note) < std::tie(b.image, b.address, b.value, b.note); };
            auto same = [](const Site& a, const Site& b) { return a.image == b.image && a.address == b.address && a.value == b.value && a.note == b.note; };
            std::sort(list->begin(), list->end(), order);
            list->erase(std::unique(list->begin(), list->end(), same), list->end());
        }
        // Unresolved indirect transfers: those whose site never got a target.
        for (size_t i = 0; i < result_.code.size(); ++i)
            for (const auto& [address, insn] : result_.code[i]) {
                const bool indirect = insn.flow == Flow::indirect_branch || insn.flow == Flow::indirect_call;
                if (!indirect || resolved_.contains(key(static_cast<int>(i), address))) continue;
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
            u8& m = marks[(a - img.base) / 2];
            if (m == kMarkNone || m == kind) {
                m = kind;
                continue;
            }
            const bool code = kind == kMarkArm || kind == kMarkThumb;
            const bool existing_code = m == kMarkArm || m == kMarkThumb;
            if (!code && !existing_code) continue;  // literal and table words may coincide
            result_.conflicts.push_back({image, site, site_mode, std::format("0x{:08x} reached as {} and as {}", a, kind, m), a});
            return false;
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
        const int image = set_.find(set_.images[from].cpu, address, from);
        if (image < 0) return std::nullopt;
        return word_at(image, address);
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
            Insn insn;
            try {
                insn = decode(img.bytes, img.base, address, mode, img.isa());
            } catch (const Failure& f) {
                result_.outside.push_back({start.image, address, mode, f.what(), address});
                continue;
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
                if (holder >= 0) mark(holder, i.literal_address & ~1u, std::max<u32>(i.literal_width, 2), kMarkLiteral, address, mode);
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
                            const Mode target_mode = (*value & 1) ? Mode::thumb : Mode::arm;
                            follow(start.image, address, mode, *value & ~1u, target_mode, stack, Source::literal_branch);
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

    // Bounds a jump table by a CMP of its index register shortly before it.
    void table(int image, const Insn& i, std::vector<std::pair<u32, Mode>>& stack) {
        const auto& decoded = decoded_[image];
        std::optional<u32> bound;
        u32 at = i.address;
        for (int back = 0; back < 4 && !bound; ++back) {
            at -= i.size;
            const auto it = decoded.find(at);
            if (it == decoded.end() || it->second.mode != i.mode) break;
            if (it->second.compare_reg == i.table_index) bound = it->second.compare_imm;
            else if (it->second.writes & (1u << i.table_index)) break;
        }
        if (!bound || *bound > 1024) return;
        // ARM: ADDLS/LDRLS PC ... (or unconditional after a BHI to the default).
        const u32 table = i.address + 8;
        if (i.table == TableKind::arm_add_pc) {
            for (u32 k = 0; k <= *bound; ++k) {
                leaders_[image].insert(table + 4 * k);
                stack.push_back({table + 4 * k, Mode::arm});
            }
        } else if (i.table == TableKind::arm_ldr_pc) {
            for (u32 k = 0; k <= *bound; ++k) {
                const auto value = word_at(image, table + 4 * k);
                if (!value) return;
                mark(image, table + 4 * k, 4, kMarkTable, i.address, i.mode);
                follow(image, i.address, i.mode, *value & ~1u, (*value & 1) ? Mode::thumb : Mode::arm, stack, Source::jump_table);
            }
        } else {
            return;  // Thumb tables: resolved once their shape is known
        }
        resolved_.insert(key(image, i.address));
        result_.tables.push_back({image, i.address, i.mode, i.table == TableKind::arm_add_pc ? "add pc" : "ldr pc", *bound + 1});
    }

    // Block-local constants: I/O addresses, register branch targets, IRQ vectors.
    void propagate() {
        result_.io.clear();
        result_.irq_handlers.clear();
        for (size_t image = 0; image < decoded_.size(); ++image) {
            const Image& img = set_.images[image];
            std::vector<u32> order;
            order.reserve(decoded_[image].size());
            for (const auto& [address, insn] : decoded_[image]) order.push_back(address);
            std::sort(order.begin(), order.end());
            std::array<std::optional<u32>, 16> regs{};
            const Insn* previous = nullptr;
            for (const u32 address : order) {
                const Insn& i = decoded_[image].at(address);
                const bool contiguous = previous && previous->address + previous->size == address && previous->mode == i.mode && falls_through(*previous);
                if (!contiguous || leaders_[image].contains(address)) regs.fill(std::nullopt);
                if (previous && contiguous && (previous->flow == Flow::call || previous->flow == Flow::indirect_call))
                    for (int r : {0, 1, 2, 3, 12, 14}) regs[r].reset();
                previous = &i;
                const u32 pc = address + (i.mode == Mode::arm ? 8 : 4);
                auto value = [&](u8 r) -> std::optional<u32> {
                    if (r == kNoReg) return std::nullopt;
                    if (r == 15) return pc;
                    return regs[r];
                };

                if (i.memory.valid && !i.literal) {
                    const auto base = value(i.memory.rn);
                    if (base) {
                        std::optional<u32> address_used;
                        bool exact = true;
                        if (i.memory.rm == kNoReg) address_used = i.memory.multiple ? *base : *base + (i.memory.pre ? static_cast<u32>(i.memory.offset) : 0);
                        else {
                            address_used = *base;
                            exact = false;
                        }
                        if (address_used && is_io(*address_used))
                            result_.io.push_back({static_cast<int>(image), address, i.mode, *address_used, i.memory.load,
                                                  static_cast<u8>(i.memory.multiple ? 4 * std::popcount(i.memory.reglist) : i.memory.width), exact});
                        if (address_used && exact && !i.memory.load && !i.memory.multiple && i.memory.width == 4 && is_irq_vector(img.cpu, *address_used)) {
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
                        resolved_.insert(key(static_cast<int>(image), address));
                        const Mode mode = interworks ? ((*target & 1) ? Mode::thumb : Mode::arm) : i.mode;
                        const u32 aligned = mode == Mode::arm ? *target & ~3u : *target & ~1u;
                        seed_target(static_cast<int>(image), address, i.mode, aligned, mode, Source::register_target);
                    }
                }

                for (int r = 0; r < 16; ++r)
                    if (i.writes & (1u << r)) regs[r].reset();
                const u8 rd = i.literal ? i.memory.rt : i.value.rd;
                if (result && rd != kNoReg && rd != 15) regs[rd] = result;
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
            const bool ends = before.flow == Flow::ret || before.flow == Flow::exception_return ||
                              ((before.flow == Flow::branch || before.flow == Flow::indirect_branch) && !before.conditional());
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
            if (here != kMarkNone) continue;  // joins known code of the same state
            Insn i;
            try {
                i = decode(img.bytes, img.base, a, m, img.isa());
            } catch (const Failure&) {
                return false;
            }
            if (i.flow == Flow::undefined || i.flow == Flow::trap || i.unusual) return false;
            if (i.flow == Flow::branch && img.contains(i.target)) stack.push_back({i.target, i.target_mode});
            if (falls_through(i)) stack.push_back({a + i.size, m});
        }
        return stack.empty();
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
                if (!has_prologue(image, target, mode)) continue;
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
    std::unordered_set<u64> entries_, resolved_, checked_, pointers_seen_;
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
    }
    return "?";
}

Entries load_entries(const fs::path& local) {
    const auto bytes = read_file(local / "rom" / "entries.tsv");
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Entries e;
    size_t start = text.find('\n') + 1;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = text.substr(start, end - start);
        start = end + 1;
        const size_t t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        if (t1 == std::string_view::npos || t2 == std::string_view::npos) continue;
        const Cpu cpu = line.substr(0, t1) == "arm9" ? Cpu::arm9 : Cpu::arm7;
        const Source source = line.substr(t1 + 1, t2 - t1 - 1) == "entry" ? Source::entry : Source::autoload_hook;
        u32 address = 0;
        const auto digits = line.substr(t2 + 1);
        std::from_chars(digits.data(), digits.data() + digits.size(), address, 16);
        e.list.emplace_back(cpu, source, address);
    }
    return e;
}

Explored explore(const ImageSet& images, const Entries& entries) {
    Explorer x(images);
    for (const auto& [cpu, source, address] : entries.list) {
        const int image = images.find(cpu, address & ~1u, -1);
        if (image >= 0) x.seed(image, address & ~1u, (address & 1) ? Mode::thumb : Mode::arm, source, -1, 0);
    }
    for (size_t i = 0; i < images.images.size(); ++i) {
        const Image& img = images.images[i];
        if (img.overlay < 0) continue;
        for (u32 at = img.sinit_start; at + 4 <= img.sinit_end; at += 4) {
            if (!img.contains(at)) break;
            const u32 value = load<u32>(img.bytes.data() + (at - img.base));
            x.mark_data(static_cast<int>(i), at);
            if (value) x.seed_target(static_cast<int>(i), at, Mode::arm, value & ~1u, (value & 1) ? Mode::thumb : Mode::arm, Source::sinit);
        }
    }
    return x.run();
}

}  // namespace ndogs
