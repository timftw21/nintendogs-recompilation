#include "recompiler/spins.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>

#include "cpu/layout.h"

namespace ndogs {

namespace {

constexpr size_t kStateLimit = 20'000;  // states followed for one back edge
constexpr size_t kDepthLimit = 8;       // calls inside calls
constexpr u16 kCallChanges = 0x500F;    // r0-r3, r12 and LR: what a call may change (the callee puts r4-r11 and SP back)

constexpr u16 bit(u32 r) { return r < 15 ? static_cast<u16>(1u << r) : u16{0}; }

// What is known of a register: a constant, an address in the stack frame of a call, or that it still holds what a register held at the loop's head.
struct Value {
    enum class Kind : u8 { unknown, constant, stack, before } kind = Kind::unknown;
    u32 value = 0;  // the constant, the frame's depth, or the register
    auto operator<=>(const Value&) const = default;
};
using Registers = std::array<Value, 15>;

Value constant(u32 v) { return {Value::Kind::constant, v}; }

struct Frame {
    int image = -1;
    u32 function = 0, resume = 0;   // the calling function, and where it goes on
    std::array<Value, 10> kept{};   // its r4-r13
    auto operator<=>(const Frame&) const = default;
};

struct State {
    int image = -1;
    u32 function = 0, at = 0;
    Registers r{};
    s8 n = -1, z = -1, c = -1, v = -1;  // the flags where they are known: 0 or 1
    u16 holds = 0, fails = 0;           // the conditions a conditional instruction settled since the flags were last written
    u16 used = 0;                       // registers whose value from before the head the iteration used
    u32 clock = 0;                      // the clock it read
    std::vector<Frame> frames;
    std::vector<u32> calls;             // the way here

    // What tells two states apart: not the way that led to them.
    auto key() const { return std::tie(image, function, at, r, n, z, c, v, holds, fails, used, clock, frames); }
    bool operator<(const State& o) const { return key() < o.key(); }
};

u16 reads(const Op& op) {
    switch (op.kind) {
        case Kind::dp: return (op.opcode != kMov && op.opcode != kMvn ? bit(op.rn) : 0) | (op.imm_operand ? 0 : bit(op.rm)) | (op.reg_shift ? bit(op.rs) : 0);
        case Kind::mul:
        case Kind::smulxy:
        case Kind::smulwy: return bit(op.rm) | bit(op.rs) | (op.accumulate ? bit(op.rn) : 0);
        case Kind::mull: return bit(op.rm) | bit(op.rs) | (op.accumulate ? bit(op.rdhi) | bit(op.rdlo) : 0);
        case Kind::smlalxy: return bit(op.rm) | bit(op.rs) | bit(op.rdhi) | bit(op.rdlo);
        case Kind::qarith: return bit(op.rm) | bit(op.rn);
        case Kind::ldst: return bit(op.rn) | (op.offset_register ? bit(op.rm) : 0) | (op.load ? 0 : bit(op.rd) | (op.width == 8 ? bit(op.rd + 1) : 0));
        // A push of r4-r12 and LR keeps the caller's values: it does not use them.
        case Kind::ldm: return bit(op.rn) | (op.load ? 0 : op.rn == 13 ? op.reglist & 0x000F : op.reglist & 0x7FFF);
        case Kind::clz:
        case Kind::bx:
        case Kind::blx_reg: return bit(op.rm);
        case Kind::msr: return op.imm_operand ? 0 : bit(op.rm);
        default: return 0;
    }
}

u32 shifted(u32 v, Shift shift, u32 amount) {
    switch (shift) {
        case Shift::lsl: return amount > 31 ? 0u : v << amount;
        case Shift::lsr: return amount > 31 ? 0u : v >> amount;
        case Shift::asr: return static_cast<u32>(static_cast<s32>(v) >> std::min(amount, 31u));
        case Shift::ror: return std::rotr(v, static_cast<int>(amount & 31));
    }
    return v;
}

using Where = std::pair<int, u32>;  // image, address

bool is_clock_register(u32 address) { return (address & ~3u) == 0x04000004 || (address & ~15u) == 0x04000100; }  // DISPSTAT and VCOUNT, TM0-TM3

class Spins {
public:
    Spins(const Program& program, const std::vector<emit::PollingLoop>& polls) : p_(program) {
        for (const emit::PollingLoop& l : polls)
            for (const u32 b : l.back_edges) polls_.insert({l.image, b});
        for (const auto& [function, word] : program.waits)
            if (word) words_.insert(word);
    }

    SpinReport run() {
        find_readers();
        for (const FnBody& f : p_.functions) {
            constants_.clear();
            for (const u32 b : f.addresses) {
                if (polls_.contains({f.image, b})) continue;
                const Program::Successors s = p_.successors(f.image, code(f.image, b));
                for (const u32 head : std::set<u32>(s.targets.begin(), s.targets.end()))
                    if (head <= b && f.contains(head)) loop(f, b, head);
            }
        }
        return std::move(report_);
    }

private:
    const Insn& code(int image, u32 address) const { return p_.x->code[image].at(address); }
    Op op_at(int image, u32 address) const { return decode_op(code(image, address), p_.set->images[image].isa()); }
    int cpu_of(int image) const { return p_.set->images[image].cpu == Cpu::arm7 ? 7 : 9; }
    bool is_clock(u32 address) const { return is_clock_register(address) || words_.contains(address & ~3u); }

    // ---- the functions that can come to read a clock: by a register access the exploration proved, by holding a clock's address, or through what they call
    void find_readers() {
        for (const IoAccess& a : p_.x->io)
            if (a.load && is_clock_register(a.address)) sites_.insert({a.image, a.site});
        for (size_t image = 0; image < p_.x->code.size(); ++image)
            for (const auto& [address, insn] : p_.x->code[image])
                if (const auto word = insn.literal ? p_.word_at(static_cast<int>(image), insn.literal_address) : std::nullopt; word && is_clock(*word)) sites_.insert({static_cast<int>(image), address});
        std::map<Where, std::vector<Where>> callers;
        std::vector<Where> work;
        for (const FnBody& f : p_.functions) {
            const Where here{f.image, f.entry};
            bool site = false;
            for (const u32 a : f.addresses) {
                site = site || sites_.contains({f.image, a});
                if (const auto to = leads_to(f, a)) callers[*to].push_back(here);
            }
            if (site) work.push_back(here);
        }
        while (!work.empty()) {
            const Where w = work.back();
            work.pop_back();
            if (readers_.insert(w).second) work.insert(work.end(), callers[w].begin(), callers[w].end());
        }
    }

    // The function an instruction leads to: a call or a branch out, the next function it runs into, or one whose address it loads (a veneer's BX goes there).
    std::optional<Where> leads_to(const FnBody& f, u32 address) const {
        const Insn& insn = code(f.image, address);
        const u32 next = address + insn.size;
        Resolved r;
        if (insn.flow == Flow::call || (insn.flow == Flow::branch && !f.contains(insn.target))) {
            r = p_.resolve(f.image, insn.target, insn.target_mode);
        } else if (insn.literal) {
            const auto word = p_.word_at(f.image, insn.literal_address);
            if (word) r = p_.resolve(f.image, *word & ~1u, (*word & 1) ? Mode::thumb : Mode::arm);
        } else if (!f.contains(next) && p_.successors(f.image, insn).falls) {
            r = p_.resolve(f.image, next, insn.mode);
        }
        return r.kind == Resolved::Kind::function ? std::optional<Where>({r.image, r.address}) : std::nullopt;
    }
    bool leads_to_clock(const FnBody& f, u32 address) const {
        const auto to = leads_to(f, address);
        return sites_.contains({f.image, address}) || (to && readers_.contains(*to));
    }

    std::vector<u32> next_of(const FnBody& f, u32 at) const {
        const Insn& insn = code(f.image, at);
        const Program::Successors s = p_.successors(f.image, insn);
        std::vector<u32> out;
        for (const u32 t : s.targets)
            if (f.contains(t)) out.push_back(t);
        if (s.falls && f.contains(at + insn.size)) out.push_back(at + insn.size);
        return out;
    }

    void loop(const FnBody& f, u32 back_edge, u32 head) {
        // The loop: what the head reaches and what reaches the back edge without passing the head.
        std::map<u32, std::vector<u32>> next, before;
        for (const u32 a : f.addresses) {
            next[a] = next_of(f, a);
            for (const u32 t : next[a]) before[t].push_back(a);
        }
        std::set<u32> to_edge{head}, body;
        std::vector<u32> work{back_edge};
        while (!work.empty()) {
            const u32 a = work.back();
            work.pop_back();
            if (to_edge.insert(a).second) work.insert(work.end(), before[a].begin(), before[a].end());
        }
        work.push_back(head);
        while (!work.empty()) {
            const u32 a = work.back();
            work.pop_back();
            if (to_edge.contains(a) && body.insert(a).second) work.insert(work.end(), next[a].begin(), next[a].end());
        }
        if (!body.contains(back_edge)) return;
        // It can read a clock: through what it calls, or itself (the address may be in a register since before the loop).
        if (std::ranges::none_of(body, [&](u32 a) { return leads_to_clock(f, a); }) && std::ranges::none_of(f.addresses, [&](u32 a) { return sites_.contains({f.image, a}); })) return;
        ++report_.followed;
        follow(f, back_edge, head, body);
    }

    // The constants the function's own code leaves in its registers at `at`: a call keeps r4-r11, and paths that differ drop the register.
    Registers constants(const FnBody& f, u32 at) {
        if (constants_.empty()) {
            constants_[f.entry] = {};
            std::vector<u32> work{f.entry};
            while (!work.empty()) {
                const u32 a = work.back();
                work.pop_back();
                const Insn& insn = code(f.image, a);
                const Op op = op_at(f.image, a);
                State s;
                s.image = f.image;
                s.r = constants_[a];
                const bool call = insn.flow == Flow::call || insn.flow == Flow::indirect_call || insn.flow == Flow::swi || p_.return_points[f.image].contains(a);
                const Value result = op.kind == Kind::dp ? data(s, op).result : op.kind == Kind::ldst ? literal(s, insn, op) : Value{};
                for (u32 r = 0; r < 15; ++r)
                    if (((insn.writes | (call ? kCallChanges : 0)) >> r) & 1) s.r[r] = {};
                if (!call && !insn.conditional() && result.kind == Value::Kind::constant && op.rd < 15 && ((insn.writes >> op.rd) & 1)) s.r[op.rd] = result;
                for (const u32 t : next_of(f, a)) {
                    const auto [it, first] = constants_.try_emplace(t, s.r);
                    bool changed = first;
                    for (u32 r = 0; r < 15; ++r)
                        if (it->second[r].kind != Value::Kind::unknown && it->second[r] != s.r[r]) {
                            it->second[r] = {};
                            changed = true;
                        }
                    if (changed) work.push_back(t);
                }
            }
        }
        return constants_[at];
    }

    // ---- one iteration, every way it can go
    void follow(const FnBody& f, u32 back_edge, u32 head, const std::set<u32>& body) {
        State first;
        first.image = f.image;
        first.function = f.entry;
        first.at = head;
        first.r = constants(f, head);
        for (u32 r = 0; r < 15; ++r)
            if (first.r[r].kind == Value::Kind::unknown) first.r[r] = {Value::Kind::before, r};
        first.r[13] = {Value::Kind::stack, 0};
        std::set<State> seen{first};
        std::vector<State> work{first};
        while (!work.empty()) {
            if (seen.size() > kStateLimit) {
                report_.undecided.push_back({f.image, f.entry, head, back_edge, 0, {}});
                return;
            }
            const State s = std::move(work.back());
            work.pop_back();
            out_.clear();
            step(s);
            for (State& t : out_) {
                if (t.frames.empty()) {
                    if (s.frames.empty() && s.at == back_edge && t.at == head && t.function == f.entry) {
                        if (!t.clock || carried(t)) continue;
                        SpinLoop l{f.image, f.entry, head, back_edge, t.clock, {}};
                        for (const u32 a : t.calls) l.calls += std::format("{}0x{:08x}", l.calls.empty() ? "" : " ", a);
                        report_.loops.push_back(std::move(l));
                        return;
                    }
                    if (t.at == head || t.function != f.entry || !body.contains(t.at)) continue;  // round by another edge, or out of the loop
                }
                if (seen.insert(t).second) work.push_back(std::move(t));
            }
        }
    }

    // A register the iteration used as the last one left it, and leaves changed: progress.
    static bool carried(const State& s) {
        for (u32 r = 0; r < 15; ++r)
            if (((s.used >> r) & 1) && s.r[r] != Value{Value::Kind::before, r}) return true;
        return false;
    }

    static Value get(const State& s, u32 r, const Op& op) { return r == 15 ? constant(op.pc) : s.r[r]; }

    static void clear_flags(State& s) {
        s.n = s.z = s.c = s.v = -1;
        s.holds = s.fails = 0;
    }

    static std::optional<bool> condition(const State& s, u8 cond) {
        if (cond >= 14 || ((s.holds >> cond) & 1)) return true;
        if ((s.fails >> cond) & 1) return false;
        std::optional<bool> even;  // the condition's even form: the odd one is its opposite
        switch (cond >> 1) {
            case 0: if (s.z >= 0) even = s.z == 1; break;
            case 1: if (s.c >= 0) even = s.c == 1; break;
            case 2: if (s.n >= 0) even = s.n == 1; break;
            case 3: if (s.v >= 0) even = s.v == 1; break;
            case 4: if (s.c >= 0 && s.z >= 0) even = s.c == 1 && s.z == 0; break;
            case 5: if (s.n >= 0 && s.v >= 0) even = s.n == s.v; break;
            default: if (s.n >= 0 && s.v >= 0 && s.z >= 0) even = s.z == 0 && s.n == s.v; break;
        }
        return even ? std::optional<bool>(*even != ((cond & 1) != 0)) : std::nullopt;
    }

    // A data-processing result, and the flags it sets, where the operands are known.
    struct Data {
        Value result;
        s8 n = -1, z = -1, c = -1, v = -1;
    };
    static Data data(const State& s, const Op& op) {
        Data d;
        const Value a = op.opcode == kMov || op.opcode == kMvn ? constant(0) : get(s, op.rn, op);
        Value b = op.imm_operand ? constant(op.imm) : get(s, op.rm, op);
        if (!op.imm_operand && (op.reg_shift || op.rrx || op.shift_amount))
            b = b.kind == Value::Kind::constant && !op.reg_shift && !op.rrx ? constant(shifted(b.value, op.shift, op.shift_amount)) : Value{};
        if (a.kind != Value::Kind::constant || b.kind != Value::Kind::constant || op.opcode == kAdc || op.opcode == kSbc || op.opcode == kRsc) {
            if (op.opcode == kMov) d.result = b;
            else if ((op.opcode == kAdd || op.opcode == kSub) && a.kind == Value::Kind::stack && b.kind != Value::Kind::stack) d.result = a;  // still in that frame
            return d;
        }
        const u32 x = op.opcode == kRsb ? b.value : a.value, y = op.opcode == kRsb ? a.value : b.value;
        const bool difference = op.opcode == kSub || op.opcode == kCmp || op.opcode == kRsb, sum = op.opcode == kAdd || op.opcode == kCmn;
        u32 r = difference ? x - y : sum ? x + y : y;
        switch (op.opcode) {
            case kAnd: case kTst: r = x & y; break;
            case kEor: case kTeq: r = x ^ y; break;
            case kOrr: r = x | y; break;
            case kBic: r = x & ~y; break;
            case kMvn: r = ~y; break;
            default: break;
        }
        d.result = constant(r);
        d.n = static_cast<s8>(r >> 31);
        d.z = r == 0;
        if (difference) d.c = x >= y;
        else if (sum) d.c = r < x;
        if (difference || sum) d.v = static_cast<s8>(((difference ? x ^ y : ~(x ^ y)) & (x ^ r)) >> 31);
        return d;
    }

    // A word of the function's literal pool.
    Value literal(const State& s, const Insn& insn, const Op& op) const {
        if (!insn.literal || op.width != 4) return {};
        const auto word = p_.word_at(s.image, insn.literal_address);
        return word ? constant(*word) : Value{};
    }

    void step(const State& s) {
        const Insn& insn = code(s.image, s.at);
        const Op op = op_at(s.image, s.at);
        const std::optional<bool> taken = condition(s, op.cond);
        auto settled = [&](bool holds) {
            State t = s;
            if (!taken) {
                (holds ? t.holds : t.fails) |= static_cast<u16>(1u << op.cond);
                (holds ? t.fails : t.holds) |= static_cast<u16>(1u << (op.cond ^ 1));
            }
            return t;
        };
        if (!taken.value_or(false)) go(settled(false), s.at + insn.size);
        if (taken.value_or(true)) execute(settled(true), insn, op);
    }

    // Goes on at `at` in the same image: in the function, or in the one that starts there.
    void go(State t, u32 at) {
        if (at != t.function && p_.find(t.image, at)) return enter(std::move(t), t.image, at);
        if (!p_.x->code[t.image].contains(at)) return;
        t.at = at;
        out_.push_back(std::move(t));
    }

    void enter(State t, int image, u32 function) {
        if (p_.binding(cpu_of(image), function) == BindKind::native || p_.waits.contains({cpu_of(image), function})) return;
        t.image = image;
        t.function = t.at = function;
        t.calls.push_back(function);
        if (t.calls.size() <= 4 * kDepthLimit) out_.push_back(std::move(t));
    }

    void call(State t, u32 target, Mode mode, u32 resume) {
        const Resolved r = p_.resolve(t.image, target, mode);
        if (r.kind != Resolved::Kind::function || t.frames.size() >= kDepthLimit) return;  // another overlay's code or none: not followed
        Frame f{t.image, t.function, resume, {}};
        std::copy_n(t.r.begin() + 4, f.kept.size(), f.kept.begin());
        t.frames.push_back(f);
        t.r[13] = {Value::Kind::stack, static_cast<u32>(t.frames.size())};
        t.r[14] = {};
        enter(std::move(t), r.image, target);
    }

    void leave(State t) {
        if (t.frames.empty()) return;  // out of the loop
        const Frame f = std::move(t.frames.back());
        t.frames.pop_back();
        std::copy_n(f.kept.begin(), f.kept.size(), t.r.begin() + 4);
        t.r[2] = t.r[3] = t.r[12] = t.r[14] = {};  // nobody reads what a call leaves in these or in the flags
        clear_flags(t);
        for (Value& v : t.r)
            if (v.kind == Value::Kind::stack && v.value > t.frames.size()) v = {};
        t.image = f.image;
        t.function = f.function;
        t.at = f.resume;
        out_.push_back(std::move(t));
    }

    void jump(State t, u32 target, Mode mode) {
        if (const FnBody* f = p_.find(t.image, t.function); mode == code(t.image, t.at).mode && f && f->contains(target)) return go(std::move(t), target);
        const Resolved r = p_.resolve(t.image, target, mode);
        if (r.kind == Resolved::Kind::function) enter(std::move(t), r.image, target);
    }

    // A load from `address`, where it is known. False: the read is a wait by itself (ROMCTRL gives way while a block transfers, system/card.cpp) or takes a word out of a port.
    bool load(State& t, const Value& base, std::optional<u32> address) const {
        if (base.kind == Value::Kind::stack || !address) return true;
        if ((*address & ~3u) == 0x040001A4 || (*address >> 20) == 0x041) return false;
        if (!t.clock && is_clock(*address)) t.clock = *address;
        return true;
    }
    // A store is no change only in a called function's own frame: the loop's own frame can carry a value to the next iteration.
    static bool store(const State& t, const Value& base) { return base.kind == Value::Kind::stack && base.value == t.frames.size() && !t.frames.empty(); }

    void execute(State t, const Insn& insn, const Op& op) {
        const u32 next = t.at + insn.size;
        const bool copies = op.kind == Kind::dp && op.opcode == kMov && !op.s && !op.imm_operand && !op.reg_shift && !op.rrx && !op.shift_amount;
        if (!copies)
            for (u32 r = 0, regs = reads(op); r < 15; ++r)
                if (((regs >> r) & 1) && t.r[r].kind == Value::Kind::before) t.used |= bit(t.r[r].value);
        switch (op.kind) {
            case Kind::dp: {
                const Data d = data(t, op);
                if (op.s) {
                    clear_flags(t);
                    t.n = d.n;
                    t.z = d.z;
                    t.c = d.c;
                    t.v = d.v;
                }
                if (op.opcode >= kTst && op.opcode <= kCmn) return go(std::move(t), next);
                if (op.rd == 15) break;
                t.r[op.rd] = d.result;
                return go(std::move(t), next);
            }
            case Kind::ldst: {
                const Value base = op.rn == 15 ? constant(op.pc_base) : t.r[op.rn];
                std::optional<u32> address;
                if (base.kind == Value::Kind::constant && (!op.offset_register || !op.pre)) address = !op.pre ? base.value : op.up ? base.value + op.imm : base.value - op.imm;
                if (op.load ? !load(t, base, address) : !store(t, base)) return;
                if (op.writeback && op.rn != 15) t.r[op.rn] = base.kind == Value::Kind::stack ? base : Value{};
                if (op.load) {
                    if (op.rd == 15) break;
                    t.r[op.rd] = literal(t, insn, op);
                    if (op.width == 8) t.r[op.rd + 1] = {};
                }
                return go(std::move(t), next);
            }
            case Kind::ldm: {
                const Value base = t.r[op.rn];
                if (op.s_bit) return;  // a change of context
                if (op.load ? !load(t, base, base.kind == Value::Kind::constant ? std::optional<u32>(base.value) : std::nullopt) : !store(t, base)) return;
                if (op.writeback) t.r[op.rn] = base.kind == Value::Kind::stack ? base : Value{};
                if (op.load)
                    for (u32 r = 0; r < 15; ++r)
                        if ((op.reglist >> r) & 1) t.r[r] = {};
                if (op.load && (op.reglist >> 15)) break;
                return go(std::move(t), next);
            }
            case Kind::bl: return call(std::move(t), op.target, op.target_mode, next);
            case Kind::b:
                if (op.target <= t.at && polls_.contains({t.image, t.at})) return;  // round a polling loop: a wait
                return jump(std::move(t), op.target, op.target_mode);
            case Kind::bx:
            case Kind::blx_reg: break;
            case Kind::swp:
            case Kind::swi:
            case Kind::cop:
            case Kind::bkpt:
            case Kind::lone_half:
            case Kind::undefined: return;  // a store, a BIOS function (which may wait), a cache command or a stop
            case Kind::msr:
                if (!op.spsr) clear_flags(t);
                return go(std::move(t), next);
            default:  // arithmetic, MRS, PLD
                if (op.s) clear_flags(t);
                for (u32 r = 0; r < 15; ++r)
                    if ((insn.writes >> r) & 1) t.r[r] = {};
                return go(std::move(t), next);
        }
        // The PC is written.
        if (insn.flow == Flow::ret) return leave(std::move(t));
        if (p_.tables[t.image].contains(t.at)) {
            const Program::Successors s = p_.successors(t.image, insn);
            for (const u32 target : std::set<u32>(s.targets.begin(), s.targets.end())) go(t, target);
            return;
        }
        if ((op.kind != Kind::bx && op.kind != Kind::blx_reg) || p_.return_points[t.image].contains(t.at)) return;
        const Value target = get(t, op.rm, op);
        if (target.kind != Value::Kind::constant) return;  // a call through a pointer: not followed
        const Mode mode = (target.value & 1) ? Mode::thumb : Mode::arm;
        if (insn.flow == Flow::indirect_call) return call(std::move(t), target.value & ~1u, mode, next);
        jump(std::move(t), target.value & ~1u, mode);
    }

    const Program& p_;
    std::set<Where> polls_;                           // the polling loops' back edges, by image
    std::set<u32> words_;                             // the memory clocks
    std::set<Where> sites_, readers_;                 // where a clock is read or named, and the functions that can come there
    std::map<u32, Registers> constants_;              // the current function's
    std::vector<State> out_;                          // where the last step leads
    SpinReport report_;
};

}  // namespace

SpinReport find_spins(const Program& program, const std::vector<emit::PollingLoop>& polls) { return Spins(program, polls).run(); }

}  // namespace ndogs
