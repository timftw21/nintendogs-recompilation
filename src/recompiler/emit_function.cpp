// The function frame of the C++ emitter: the instructions of a body, constant flow, flag liveness,
// dirty-register tracking, labels, and the assembly of the final text.

#include <deque>

#include "cpu/layout.h"
#include "cpu/runtime.h"
#include "recompiler/disasm.h"
#include "recompiler/emit_internal.h"

namespace ndogs::emit {

bool ConstState::operator==(const ConstState& o) const {
    if (valid != o.valid || known != o.known) return false;
    for (int r = 0; r < 16; ++r)
        if (((known >> r) & 1) && value[r] != o.value[r]) return false;
    return true;
}

std::string overlay_stub_name(u32 address, Mode mode) { return std::format("ovs_{:08x}{}", address, mode == Mode::thumb ? "t" : ""); }

std::string io_stub_name(const IoStub& s) {
    const auto& [cpu, address, width, store] = s;
    return std::format("io{}_{}{}_{:08x}", cpu, store ? 'w' : 'r', width * 8, address);
}

FunctionEmitter::FunctionEmitter(const Program& program, const FnBody& function, Stats& stats, const std::string* test_name, const Insn* synthetic)
    : prog_(program), fn_(function), stats_(stats), image_(program.set->images[function.image]), image_index_(function.image), synthetic_(synthetic) {
    arm7_ = image_.cpu == Cpu::arm7;
    mem_ = arm7_ ? "M7" : "M9";
    if (test_name) {
        test_ = true;
        test_name_ = *test_name;
    }
}

// ---------------------------------------------------------------------------------------------
// Registers and write-back
// ---------------------------------------------------------------------------------------------

std::string FunctionEmitter::R(u32 r) {
    if (r == 15) return lit(cur_->op.pc);
    cur_->use |= static_cast<u16>(1u << r);
    return std::format("r{}", r);
}

void FunctionEmitter::line(const std::string& s) { lines_.push_back(s); }

void FunctionEmitter::W(u32 r, const std::string& expr) {
    if (expr == std::format("r{}", r)) return;  // MOV R0, R0 and its kind: a no-op
    const u16 b = static_cast<u16>(1u << r);
    cur_->def |= b;
    if (cur_->op.cond != 14 && cur_->op.kind != Kind::b) cur_->cdef |= b;
    if (synced_) cur_->def_post |= b;
    running_dirty_ |= b;
    line(std::format("r{} = {};", r, expr));
}

std::string FunctionEmitter::cond_text(u8 cond) {
    switch (cond) {
        case 0: flag_use(kZ); return "zf";
        case 1: flag_use(kZ); return "!zf";
        case 2: flag_use(kC); return "cf";
        case 3: flag_use(kC); return "!cf";
        case 4: flag_use(kN); return "nf";
        case 5: flag_use(kN); return "!nf";
        case 6: flag_use(kV); return "vf";
        case 7: flag_use(kV); return "!vf";
        case 8: flag_use(kC | kZ); return "cf && !zf";
        case 9: flag_use(kC | kZ); return "!cf || zf";
        case 10: flag_use(kN | kV); return "nf == vf";
        case 11: flag_use(kN | kV); return "nf != vf";
        case 12: flag_use(kZ | kN | kV); return "!zf && nf == vf";
        case 13: flag_use(kZ | kN | kV); return "zf || nf != vf";
        default: return "true";
    }
}

void FunctionEmitter::flag_def(u8 mask, bool kills) {
    cur_->fdef |= mask;
    if (!kills || cur_->op.cond != 14) cur_->fcdef |= mask;
    if (synced_) cur_->fdef_post |= mask;
    running_fdirty_ = true;
}

std::string FunctionEmitter::pack_flags() const { return "((u32)nf << 31) | ((u32)zf << 30) | ((u32)cf << 29) | ((u32)vf << 28) | ((u32)qf << 27)"; }
std::string FunctionEmitter::unpack_flags() const { return "nf = (c.flags >> 31) & 1; zf = (c.flags >> 30) & 1; cf = (c.flags >> 29) & 1; vf = (c.flags >> 28) & 1; qf = (c.flags >> 27) & 1;"; }

std::string FunctionEmitter::spill(bool clear) {
    cur_->syncs_flags = true;  // includes conditional I/O paths and IRQ safe points
    std::string s;
    for (int r = 0; r < 15; ++r)
        if ((running_dirty_ >> r) & 1) s += std::format("c.r[{}] = r{}; ", r, r);
    if (has_fdefs_ && running_fdirty_) s += "c.flags = " + pack_flags() + "; ";
    if (clear) {
        running_dirty_ = 0;
        running_fdirty_ = false;
    }
    return s;
}

std::string FunctionEmitter::reload_text() const {
    std::string s;
    for (int r = 0; r < 15; ++r)
        // A join can spill a register dirtied on a different path, even if this path never reads it.
        if (((used_ | defd_) >> r) & 1) s += std::format("r{} = c.r[{}]; ", r, r);
    if (flags_used_) s += unpack_flags() + " ";
    return s;
}

void FunctionEmitter::after_reload() {
    running_dirty_ = 0;
    running_fdirty_ = false;
}

void FunctionEmitter::begin_sync() {
    synced_ = true;
    cur_->sync = true;
    cur_->syncs_flags = true;
}

void FunctionEmitter::begin_exit() {
    cur_->exits = true;
    cur_->syncs_flags = true;
}

// ---------------------------------------------------------------------------------------------
// Building the body
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::build() {
    const auto& code = prog_.x->code[image_index_];
    insts_.reserve(fn_.addresses.size());
    for (const u32 address : fn_.addresses) {
        Inst in;
        in.addr = address;
        in.insn = synthetic_ ? synthetic_ : &code.at(address);
        in.op = decode_op(*in.insn, image_.isa());
        if (const std::string d = check_agreement(*in.insn, in.op); !d.empty()) {
            ++stats_.decoder_disagreements;
            if (stats_.decoder_disagreement_examples.size() < 20) stats_.decoder_disagreement_examples.push_back(std::format("{} 0x{:08x}: {}", image_.label(), address, d));
        }
        index_of_[address] = static_cast<int>(insts_.size());
        insts_.push_back(std::move(in));
    }
    for (Inst& in : insts_) {
        const Program::Successors s = prog_.successors(image_index_, *in.insn);
        for (const u32 t : s.targets) {
            const int k = index_at(t);
            if (k < 0) continue;
            in.succ.push_back(k);
            labels_.insert(t);
        }
        in.falls = s.falls;
        if (s.falls) {
            if (const int k = index_at(in.addr + in.insn->size); k >= 0) in.succ.push_back(k);
        }
    }
    labels_.insert(fn_.entry);
}

// ---------------------------------------------------------------------------------------------
// Constant flow
// ---------------------------------------------------------------------------------------------

namespace {

std::optional<u32> shift_value(u32 v, Shift shift, u32 amount) {
    switch (shift) {
        case Shift::lsl: return amount >= 32 ? 0u : v << amount;
        case Shift::lsr: return amount >= 32 ? 0u : v >> amount;
        case Shift::asr: return amount >= 32 ? static_cast<u32>(static_cast<s32>(v) >> 31) : static_cast<u32>(static_cast<s32>(v) >> amount);
        case Shift::ror: return std::rotr(v, static_cast<int>(amount & 31));
    }
    return std::nullopt;
}

}  // namespace

std::optional<u32> FunctionEmitter::known(u32 r) const {
    if (r == 15) return cur_->op.pc;
    if ((cur_->cs.known >> r) & 1) return cur_->cs.value[r];
    return std::nullopt;
}

void FunctionEmitter::transfer(ConstState& s, const Inst& in) const {
    const Op& op = in.op;
    const Insn& insn = *in.insn;
    auto val = [&](u32 r) -> std::optional<u32> {
        if (r == 15) return op.pc;
        if ((s.known >> r) & 1) return s.value[r];
        return std::nullopt;
    };
    std::optional<u32> result;
    int dest = -1;
    if (op.kind == Kind::dp && !(op.opcode >= kTst && op.opcode <= kCmn) && op.rd != 15) {
        std::optional<u32> b;
        if (op.imm_operand) b = op.imm;
        else if (const auto m = val(op.rm); m && !op.rrx) {
            if (!op.reg_shift) {
                if (op.shift_amount == 0) b = m;
                else b = shift_value(*m, op.shift, op.shift_amount);
            } else if (const auto amount = val(op.rs)) {
                b = shift_value(*m, op.shift, *amount & 255);
            }
        }
        const bool needs_a = op.opcode != kMov && op.opcode != kMvn;
        const auto a = needs_a ? val(op.rn) : std::optional<u32>(0);
        if (b && a) {
            const u32 x = *a, y = *b;
            switch (op.opcode) {
                case kAnd: result = x & y; break;
                case kEor: result = x ^ y; break;
                case kSub: result = x - y; break;
                case kRsb: result = y - x; break;
                case kAdd: result = x + y; break;
                case kOrr: result = x | y; break;
                case kMov: result = y; break;
                case kBic: result = x & ~y; break;
                case kMvn: result = ~y; break;
                default: break;  // the carry-using operations are not tracked
            }
            dest = op.rd;
        }
    } else if (op.kind == Kind::ldst && op.load && op.width == 4 && op.rn == 15 && !op.offset_register && op.pre && !op.writeback && op.rd != 15) {
        const u32 address = op.pc_base + (op.up ? op.imm : 0u - op.imm);
        result = prog_.word_at(image_index_, address);
        dest = op.rd;
    }
    // Registers the instruction writes become unknown; a call, SWI or mode change forgets everything.
    u16 writes = insn.writes;
    if (insn.flow == Flow::call || insn.flow == Flow::indirect_call || insn.flow == Flow::swi || op.kind == Kind::msr ||
        prog_.return_points[image_index_].contains(in.addr)) writes = 0x7FFF;
    if (op.kind == Kind::ldm && op.s_bit) writes = 0x7FFF;
    if (op.kind == Kind::cop) writes = 0x7FFF;
    s.known &= static_cast<u16>(~writes);
    if (result && dest >= 0 && dest != 15 && op.cond == 14) {
        s.known |= static_cast<u16>(1u << dest);
        s.value[dest] = *result;
    }
}

void FunctionEmitter::constant_flow() {
    const int entry = index_at(fn_.entry);
    std::deque<int> work;
    insts_[entry].cs.valid = true;
    work.push_back(entry);
    while (!work.empty()) {
        const int i = work.front();
        work.pop_front();
        ConstState out = insts_[i].cs;
        transfer(out, insts_[i]);
        for (const int s : insts_[i].succ) {
            ConstState& in = insts_[s].cs;
            if (!in.valid) {
                in = out;
                work.push_back(s);
                continue;
            }
            ConstState merged = in;
            merged.known = 0;
            for (int r = 0; r < 16; ++r)
                if (((in.known & out.known) >> r & 1) && in.value[r] == out.value[r]) {
                    merged.known |= static_cast<u16>(1u << r);
                }
            if (!(merged == in)) {
                in = merged;
                work.push_back(s);
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Polling loops
// ---------------------------------------------------------------------------------------------

namespace {

// The registers an operation of the kinds a polling loop may hold reads.
u16 operation_reads(const Op& op) {
    auto bit = [](u32 r) { return r < 15 ? static_cast<u16>(1u << r) : u16{0}; };
    u16 r = 0;
    switch (op.kind) {
        case Kind::dp:
            if (op.opcode != kMov && op.opcode != kMvn) r |= bit(op.rn);
            if (!op.imm_operand) r |= bit(op.rm);
            if (op.reg_shift) r |= bit(op.rs);
            break;
        case Kind::mul:
            r |= bit(op.rm) | bit(op.rs);
            if (op.accumulate) r |= bit(op.rn);
            break;
        case Kind::ldst:
            r |= bit(op.rn);
            if (op.offset_register) r |= bit(op.rm);
            if (!op.load) r |= bit(op.rd);
            break;
        case Kind::swp:
            r |= bit(op.rn) | bit(op.rm);
            break;
        default:
            break;
    }
    return r;
}

PollKind kind_of_register(Cpu cpu, u32 address) {
    // Halfword registers by their halfword address (DISPSTAT and VCOUNT share a word), the others by their word.
    switch (address & ~1u) {
        case 0x04000004: return PollKind::dispstat;
        case 0x04000006: return PollKind::vcount;
        case 0x04000100: case 0x04000104: case 0x04000108: case 0x0400010C: return PollKind::timer;
        case 0x04000180: return PollKind::ipcsync;
        case 0x04000184: return PollKind::ipcfifo;
        case 0x040001A0: return PollKind::spi;
        case 0x040001C0: return cpu == Cpu::arm7 ? PollKind::spi : PollKind::io;
        default: break;
    }
    switch (address & ~3u) {
        case 0x04000600: return PollKind::gxstat;
        case 0x040001A4: return PollKind::card;
        case 0x04000280: case 0x040002B0: return PollKind::divsqrt;
        default: return PollKind::io;
    }
}

}  // namespace

bool FunctionEmitter::is_reading_call(const Inst& call) const {
    if (call.insn->flow != Flow::call) return false;
    const Resolved r = prog_.resolve(image_index_, call.insn->target, call.insn->target_mode);
    if (r.kind != Resolved::Kind::function) return false;
    const FnBody* body = prog_.find(r.image, r.address);
    if (!body) return false;
    const Image& im = prog_.set->images[r.image];
    bool loads = false;
    for (const u32 address : body->addresses) {
        const Insn& insn = prog_.x->code[r.image].at(address);
        if (insn.flow == Flow::call || insn.flow == Flow::indirect_call || insn.flow == Flow::indirect_branch || insn.flow == Flow::swi || insn.flow == Flow::exception_return || insn.flow == Flow::trap) return false;
        if (insn.flow == Flow::branch && !body->contains(insn.target)) return false;
        const Op op = decode_op(insn, im.isa());
        switch (op.kind) {
            case Kind::dp: case Kind::mul: case Kind::b: case Kind::mrs: break;
            case Kind::bx:
                if (insn.flow != Flow::ret) return false;
                break;
            case Kind::ldst:
                if (!op.load || op.width == 8) return false;
                if (!insn.literal && op.rn != 13) loads = true;
                break;
            case Kind::ldm:
                if (!op.load) return false;
                if (op.rn != 13) loads = true;
                break;
            default: return false;
        }
    }
    return loads;
}

// The I/O register a called function polls before it does anything else: the SDK's G3X_GetClipMtx and its kind return -1 when GXSTAT says the geometry engine is busy and only
// otherwise go on (to read the result registers). A loop that calls such a function until it returns 0 is a wait on that register, and the iterations that go round the loop
// do nothing but read it. Found by following the callee from its entry through plain operations (the entry's push, literal loads and register moves, a compare) until the
// first call, store or branch it cannot follow: the register must be read through a literal pool address of the I/O area, and every instruction before the first
// load must be an operation that changes nothing but registers.
std::optional<u32> FunctionEmitter::polling_call_register(const Inst& call) const {
    if (call.insn->flow != Flow::call) return std::nullopt;
    const Resolved r = prog_.resolve(image_index_, call.insn->target, call.insn->target_mode);
    if (r.kind != Resolved::Kind::function) return std::nullopt;
    const FnBody* body = prog_.find(r.image, r.address);
    if (!body) return std::nullopt;
    const Image& im = prog_.set->images[r.image];
    std::map<u32, u32> constant;   // register -> the constant it holds (a literal pool word)
    u32 next = body->entry;
    for (const u32 address : body->addresses) {
        if (address < body->entry) continue;
        const Insn& insn = prog_.x->code[r.image].at(address);
        if (address != next || insn.conditional() || insn.flow != Flow::normal) return std::nullopt;
        next += insn.size;
        const Op op = decode_op(insn, im.isa());
        switch (op.kind) {
            case Kind::ldst: {
                if (!op.load || op.width == 8) return std::nullopt;
                if (op.rn == 15) {   // a literal pool load: remember the word
                    if (!insn.literal || op.width != 4) return std::nullopt;
                    const auto w = prog_.word_at(r.image, insn.literal_address);
                    if (!w) return std::nullopt;
                    constant[op.rd] = *w;
                    break;
                }
                const auto base = constant.find(op.rn);
                if (base == constant.end() || op.offset_register) return std::nullopt;
                if (!op.pre) return std::nullopt;
                const u32 a = op.up ? base->second + op.imm : base->second - op.imm;
                if (!layout::is_io(a)) return std::nullopt;
                return a;
            }
            case Kind::dp:
                if (op.rd < 15 && (insn.writes & (1u << op.rd))) {
                    // A move of a known register keeps it known; anything else makes the destination unknown.
                    if (op.opcode == kMov && !op.imm_operand && !op.reg_shift && !op.rrx && op.shift_amount == 0 && constant.contains(op.rm)) constant[op.rd] = constant[op.rm];
                    else constant.erase(op.rd);
                }
                break;
            case Kind::ldm:   // the entry's PUSH: the stack frame is balanced on the way out, whichever way the function leaves
                if (op.load || op.rn != 13 || !op.writeback) return std::nullopt;
                break;
            case Kind::mul: case Kind::mrs: constant.erase(op.rd); break;
            default: return std::nullopt;
        }
    }
    return std::nullopt;
}

void FunctionEmitter::find_polling_loops() {
    const size_t n = insts_.size();
    std::vector<std::vector<int>> preds(n);
    for (size_t i = 0; i < n; ++i)
        for (const int s : insts_[i].succ) preds[s].push_back(static_cast<int>(i));
    std::map<int, std::vector<int>> by_head;  // loop head -> the instructions that branch back to it
    for (size_t i = 0; i < n; ++i)
        for (const int s : insts_[i].succ)
            if (insts_[s].addr <= insts_[i].addr) by_head[s].push_back(static_cast<int>(i));
    // A head several back-edges return to may hold a wait inside a larger loop (an inner polling loop whose exit continues the outer one): the union of the
    // loops is tried first, then each back-edge's own loop.
    std::vector<std::pair<int, std::vector<int>>> groups;
    for (const auto& [head, sources] : by_head) {
        groups.emplace_back(head, sources);
        if (sources.size() > 1)
            for (const int one : sources) groups.emplace_back(head, std::vector<int>{one});
    }
    for (const auto& [head, sources] : groups) {
        bool already = true;
        for (const int b : sources) already = already && insts_[b].poll >= 0;
        if (already) continue;
        // A branch into the middle of a loop can also reach the back-edge. Exclude that
        // entry path, whose loads execute only once, by checking reachability both ways.
        std::set<int> loop{head};
        std::vector<int> work(sources.begin(), sources.end());
        while (!work.empty()) {
            const int m = work.back();
            work.pop_back();
            if (!loop.insert(m).second) continue;
            for (const int p : preds[m]) work.push_back(p);
        }
        std::set<int> members;
        work.push_back(head);
        while (!work.empty()) {
            const int m = work.back();
            work.pop_back();
            if (!loop.contains(m) || !members.insert(m).second) continue;
            for (const int s : insts_[m].succ) work.push_back(s);
        }
        loop.swap(members);
        if (std::ranges::any_of(sources, [&](int b) { return !loop.contains(b); })) continue;
        // Only reads, arithmetic and conditional branches: no store, call, SWI, coprocessor or PSR write.
        bool pure = true, exit_by_condition = false;
        std::vector<int> loads, reading_calls, polling_calls;
        u16 written = 0;
        for (const int m : loop) {
            const Inst& in = insts_[m];
            switch (in.op.kind) {
                case Kind::dp: case Kind::mul: case Kind::b: case Kind::mrs: break;
                case Kind::bl: break;  // a call: below, where it must be a call that only reads memory
                case Kind::bx: pure = pure && in.insn->flow == Flow::ret; break;  // a conditional return: an exit, below
                case Kind::ldst:
                    if (!in.op.load || in.op.width == 8) pure = false;
                    else loads.push_back(m);
                    break;
                case Kind::swp: {
                    // An acquire loop tests the old lock word. A discarded SWP result is a
                    // store, so a loop writing its own exit value must keep executing.
                    bool used = false;
                    for (auto it = loop.upper_bound(m); it != loop.end(); ++it) {
                        const Inst& after = insts_[*it];
                        if (operation_reads(after.op) & (1u << in.op.rd)) {
                            used = true;
                            break;
                        }
                        if (after.insn->writes & (1u << in.op.rd)) break;
                    }
                    if (used) loads.push_back(m);
                    else pure = false;
                    break;
                }
                default: pure = false; break;
            }
            if (in.insn->flow == Flow::call && polling_call_register(in)) polling_calls.push_back(m);
            else if (in.insn->flow == Flow::call && is_reading_call(in)) reading_calls.push_back(m);
            else if (in.insn->flow == Flow::call || in.insn->flow == Flow::indirect_call || in.insn->flow == Flow::swi) pure = false;
            if (in.op.kind == Kind::dp && in.op.rd == 15) pure = false;
            written |= in.insn->writes;
            // An exit: a successor outside the loop from a conditional instruction.
            for (const int s : in.succ)
                if (!loop.contains(s) && in.op.cond != 14) exit_by_condition = true;
            if (in.op.cond != 14 && in.falls && !loop.contains(index_at(in.addr + in.insn->size))) exit_by_condition = true;
            if (in.op.cond != 14 && (in.insn->flow == Flow::ret || (in.insn->flow == Flow::branch && !loop.contains(index_at(in.insn->target))))) exit_by_condition = true;
        }
        if (!pure || (loads.empty() && reading_calls.empty() && polling_calls.empty()) || !exit_by_condition) continue;
        // Registers the loop carries from one iteration to the next: read before the loop's first write of them, in address order.
        u16 carried = 0, seen_written = 0;
        for (const int m : loop) {
            const Inst& in = insts_[m];
            carried |= static_cast<u16>(operation_reads(in.op) & written & ~seen_written);
            seen_written |= static_cast<u16>(in.insn->writes & 0x7FFF);
        }
        // The polled location: the first load whose address does not change from one iteration to the next.
        PollingLoop p;
        p.image = image_index_;
        p.function = fn_.entry;
        p.head = insts_[head].addr;
        bool found = false;
        for (const int m : loads) {
            Inst& in = insts_[m];
            const Op& op = in.op;
            cur_ = &in;
            std::optional<u32> address;
            bool invariant;
            if (op.kind == Kind::swp) {
                address = known(op.rn);
                invariant = address || !((written >> op.rn) & 1);
            } else {
                address = constant_address();
                invariant = address || (!((written >> op.rn) & 1) && (!op.offset_register || !((written >> op.rm) & 1)));
            }
            if (op.kind == Kind::ldst && op.rn == 15) continue;  // a literal: not a poll
            if (!invariant) continue;
            if (address && layout::is_io(*address)) {
                const PollKind pk = kind_of_register(image_.cpu, *address);
                p.kind = poll_kind_name(pk);
                p.kind_id = static_cast<u32>(pk);
                p.address = *address;
            } else if (address && *address >= 0x02000000 && *address < 0x03000000) {
                p.kind = "memory";
                p.kind_id = static_cast<u32>(PollKind::memory);
                p.address = *address;
            } else if (!address) {
                p.kind = "memory";
                p.kind_id = static_cast<u32>(PollKind::memory);
                p.address = 0;
            } else {
                continue;  // constant outside main RAM and I/O: not shared with the other CPU
            }
            p.load = in.addr;
            found = true;
            break;
        }
        cur_ = nullptr;
        if (!found && !polling_calls.empty()) {
            // The loop calls a function that polls an I/O register for it: a wait on that register.
            const u32 a = *polling_call_register(insts_[polling_calls.front()]);
            const PollKind pk = kind_of_register(image_.cpu, a);
            p.kind = poll_kind_name(pk);
            p.kind_id = static_cast<u32>(pk);
            p.address = a;
            p.load = insts_[polling_calls.front()].addr;
            found = true;
        }
        if (!found && !reading_calls.empty()) {
            // The loop calls a function that reads the shared word for it (the SDK's PXI_IsCallbackReady, for one): a wait on memory.
            p.kind = "memory";
            p.kind_id = static_cast<u32>(PollKind::memory);
            p.address = 0;
            p.load = insts_[reading_calls.front()].addr;
            found = true;
        }
        if (!found) continue;
        p.bounded = carried != 0;
        if (p.bounded && p.kind == "memory") continue;  // a counted loop over memory is not a wait
        // The exit: the first conditional branch that can leave, and the flag setter before it.
        for (const int m : loop) {
            const Inst& in = insts_[m];
            const bool leaves = in.op.cond != 14 && (!in.falls || in.insn->flow == Flow::ret || (in.insn->flow == Flow::branch && !loop.contains(index_at(in.insn->target))) || !loop.contains(index_at(in.addr + in.insn->size)) || [&] {
                for (const int s : in.succ)
                    if (!loop.contains(s)) return true;
                return false;
            }());
            if (!leaves) continue;
            p.exit_branch = in.addr;
            for (const int q : loop)
                if (insts_[q].addr < in.addr && insts_[q].insn->sets_flags) p.flag_setter = std::max(p.flag_setter, insts_[q].addr);
            break;
        }
        for (const int b : sources) {
            p.back_edges.push_back(insts_[b].addr);
            insts_[b].poll = static_cast<int>(polls_.size());
        }
        polls_.push_back(std::move(p));
    }
}

// ---------------------------------------------------------------------------------------------
// Harvest, liveness and dirtiness
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::harvest() {
    harvesting_ = true;
    for (Inst& in : insts_) {
        in.need = in.need_true = kAllFlags;
        in.dirty_in = 0x7FFF;
        in.fdirty_in = true;
        emit_one(in);
        if (in.falls && index_at(in.addr + in.insn->size) < 0) fallthrough_text(in);
    }
    harvesting_ = false;
    for (const Inst& in : insts_) {
        used_ |= static_cast<u16>(in.use | in.cdef);
        defd_ |= in.def;
        if (in.fuse || in.fdef) flags_used_ = true;
        if (in.fdef) has_fdefs_ = true;
    }
}

void FunctionEmitter::liveness() {
    const size_t n = insts_.size();
    const u8 exit_mask = has_fdefs_ ? kAllFlags : 0;
    for (const bool truth : {false, true}) {
        std::vector<u8> live_in(n, 0);
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t k = n; k-- > 0;) {
                Inst& in = insts_[k];
                u8 out = 0;
                for (const int s : in.succ) out |= live_in[s];
                // A fall-through into a different function exposes the flags *after* this instruction.
                if (!truth && (test_ || (in.falls && index_at(in.addr + in.insn->size) < 0))) out |= exit_mask;
                u8& slot = truth ? in.need_true : in.need;
                slot = out;
                u8 use = in.fuse;
                if (!truth && (in.exits || in.syncs_flags)) use |= exit_mask;
                const u8 kill = static_cast<u8>(in.fdef & ~in.fcdef);
                const u8 live = static_cast<u8>((out & ~kill) | use);
                if (live != live_in[k]) {
                    live_in[k] = live;
                    changed = true;
                }
            }
        }
    }
}

void FunctionEmitter::dirtiness() {
    const size_t n = insts_.size();
    std::vector<bool> reached(n, false);
    for (Inst& in : insts_) {
        in.dirty_in = 0;
        in.fdirty_in = false;
    }
    std::deque<int> work;
    const int entry = index_at(fn_.entry);
    reached[entry] = true;
    work.push_back(entry);
    while (!work.empty()) {
        const int i = work.front();
        work.pop_front();
        const Inst& in = insts_[i];
        u16 out;
        bool fout;
        const bool unconditional_sync = in.sync && in.op.cond == 14;
        if (unconditional_sync) {
            out = in.def_post;
            fout = in.syncs_flags ? in.fdef_post != 0 : (in.fdirty_in || in.fdef != 0);
        } else {
            out = static_cast<u16>(in.dirty_in | in.def | in.def_post);
            fout = in.fdirty_in || in.fdef != 0 || in.fdef_post != 0;
        }
        for (const int s : in.succ) {
            Inst& next = insts_[s];
            const u16 merged = static_cast<u16>(next.dirty_in | out);
            const bool fmerged = next.fdirty_in || fout;
            if (!reached[s] || merged != next.dirty_in || fmerged != next.fdirty_in) {
                reached[s] = true;
                next.dirty_in = merged;
                next.fdirty_in = fmerged;
                work.push_back(s);
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Emission
// ---------------------------------------------------------------------------------------------

void FunctionEmitter::emit_one(Inst& in) {
    cur_ = &in;
    lines_.clear();
    running_dirty_ = in.dirty_in;
    running_fdirty_ = in.fdirty_in;
    synced_ = false;
    if (!harvesting_) {
        ++stats_.instructions;
        ++stats_.by_image[std::format("{}.{}", image_.cpu == Cpu::arm7 ? "arm7" : image_.overlay >= 0 ? "overlays" : "arm9", mode_name(in.op.mode))];
    }
    const Op& op = in.op;
    switch (op.kind) {
        case Kind::dp: emit_dp(); break;
        case Kind::mul: emit_mul(); break;
        case Kind::mull: emit_mull(); break;
        case Kind::smulxy:
        case Kind::smulwy:
        case Kind::smlalxy: emit_dsp(); break;
        case Kind::qarith: emit_qarith(); break;
        case Kind::clz: W(op.rd, std::format("clz({})", R(op.rm))); break;
        case Kind::ldst: emit_ldst(); break;
        case Kind::ldm: emit_ldm(); break;
        case Kind::swp: emit_swp(); break;
        case Kind::b: emit_b(); break;
        case Kind::bl: emit_bl(); break;
        case Kind::bx: emit_bx(); break;
        case Kind::blx_reg: emit_blx_reg(); break;
        case Kind::mrs:
        case Kind::msr: emit_psr(); break;
        case Kind::swi: emit_swi(); break;
        case Kind::bkpt:
            begin_exit();
            line(std::format("{}stop_breakpoint(c, {});", spill(true), site()));
            break;
        case Kind::cop: emit_cop(); break;
        case Kind::pld: break;
        case Kind::lone_half: emit_unsupported("a Thumb BL/BLX half without its other half"); break;
        case Kind::undefined:
            begin_exit();
            line(std::format("{}stop_undefined(c, {}, 0x{:x}u);", spill(true), site(), op.word));
            if (!harvesting_) stats_.unsupported.push_back({image_index_, in.addr, op.mode, op.word, std::string("undefined: ") + std::string(op.why)});
            break;
    }
    if (!harvesting_) ++stats_.ops[kind_name(op)];
    in.conditional_wrap = op.cond != 14 && op.kind != Kind::undefined;

    // Temporaries are scoped to their instruction (a label must never be crossed by one): a block of its own unless the lines are one already.
    bool declares = false;
    int depth = 0;
    for (const std::string& l : lines_) {
        if (l == "{") ++depth;
        else if (l == "}") --depth;
        else if (depth == 0 && (l.starts_with("u32 ") || l.starts_with("u64 ") || l.starts_with("s64 ") || l.starts_with("bool "))) declares = true;
    }
    std::string text;
    if (in.conditional_wrap) {
        text += std::format("    if ({}) {{\n", cond_text(op.cond));
        for (const std::string& l : lines_) text += "        " + l + "\n";
        text += "    }\n";
    } else if (declares) {
        text += "    {\n";
        for (const std::string& l : lines_) text += "        " + l + "\n";
        text += "    }\n";
    } else {
        for (const std::string& l : lines_) text += "    " + l + "\n";
    }
    in.text = std::move(text);
}

std::string FunctionEmitter::fallthrough_text(Inst& in) {
    const u32 next = in.addr + in.insn->size;
    cur_ = &in;
    lines_.clear();
    running_dirty_ = in.dirty_in | in.def | in.def_post;
    running_fdirty_ = in.fdirty_in || in.fdef || in.fdef_post;
    // The state after the instruction: write-back if it synchronised.
    if (in.sync && in.op.cond == 14) {
        running_dirty_ = in.def_post;
        running_fdirty_ = in.syncs_flags ? in.fdef_post != 0 : running_fdirty_;
    }
    const Mode mode = in.insn->mode;
    if (test_) {  // a test returns where control goes on
        begin_exit();
        line(std::format("{}return {};", spill(true), lit(next | (mode == Mode::thumb ? 1u : 0u))));
        std::string out;
        for (const std::string& l : lines_) out += "    " + l + "\n";
        return out;
    }
    const Resolved r = prog_.resolve(image_index_, next, mode);
    std::string text;
    if (r.kind == Resolved::Kind::function) {
        emit_tail(r, next, mode);
    } else {
        if (!harvesting_) ++stats_.flow_off_end_stops;
        line(std::format("{}stop_flow_off_end(c, {});", spill(true), lit(next)));
    }
    for (const std::string& l : lines_) text += "    " + l + "\n";
    return text;
}

void FunctionEmitter::emit_all() {
    for (Inst& in : insts_) {
        if (labels_.contains(in.addr)) body_ += std::format("{}:;\n", label(in.addr));
        emit_one(in);
        body_ += in.text;
        if (in.falls && index_at(in.addr + in.insn->size) < 0) body_ += fallthrough_text(in);
    }
}

std::string FunctionEmitter::assemble() {
    std::string out;
    const std::string name = test_ ? test_name_ : prog_.function_name(image_index_, fn_.entry);
    const BindKind bound = test_ ? BindKind::none : prog_.binding(image_.cpu == Cpu::arm7 ? 7 : 9, fn_.entry);
    // The binding comes first, so that a host address inside the translated body that follows lies after the function's own symbol (the address map
    // behind guest backtraces maps a host address to the nearest function entry below it).
    if (bound == BindKind::wrap) {
        out += std::format("u32 {}_translated(Context& c);\nu32 bind_{}(Context& c, GuestFn translated);\nu32 {}(Context& c) {{ return bind_{}(c, {}_translated); }}\n\n", name, name, name, name, name);
    } else if (bound == BindKind::native) {
        out += std::format("u32 bind_{}(Context& c);\nu32 {}(Context& c) {{ return bind_{}(c); }}\n\n", name, name, name);
    }
    out += std::format("// {} 0x{:08x} {}{}{}\n", image_.label(), fn_.entry, mode_name(fn_.mode), fn_.source == Source::irq_handler ? " irq handler" : "", bound != BindKind::none ? " (bound natively)" : "");
    out += std::format("u32 {}(Context& c) {{\n", bound != BindKind::none ? name + "_translated" : name);
    out += std::format("    if (G_UNLIKELY(c.pending)) irq_service(c, {});\n", irq_site(fn_.entry));
    std::vector<std::string> items;
    for (int r = 0; r < 15; ++r)
        if (((used_ | defd_) >> r) & 1) items.push_back(std::format("r{} = c.r[{}]", r, r));
    for (size_t k = 0; k < items.size(); k += 8) {
        out += "    u32 ";
        for (size_t j = k; j < std::min(items.size(), k + 8); ++j) out += (j > k ? ", " : "") + items[j];
        out += ";\n";
    }
    if (flags_used_) out += "    bool nf, zf, cf, vf, qf;\n    " + unpack_flags() + "\n";
    if (index_at(fn_.entry) != 0) out += std::format("    goto {};\n", label(fn_.entry));
    out += body_;
    out += "}\n\n";
    return out;
}

FunctionOut FunctionEmitter::run() {
    build();
    constant_flow();
    if (!test_) find_polling_loops();
    harvest();
    liveness();
    dirtiness();
    emit_all();
    FunctionOut out;
    out.text = assemble();
    out.externs = std::move(externs_);
    out.io_stubs = std::move(io_stubs_);
    out.instructions = insts_.size();
    ++stats_.functions;
    for (const PollingLoop& p : polls_) stats_.polling_loops.push_back(p);
    // Unpredictable flags that later code reads.
    for (const Inst& in : insts_) {
        if (!in.unpredictable_c) continue;
        ++stats_.unpredictable_flag_defs;
        if (in.need_true & kC) stats_.unpredictable_uses.push_back({image_index_, in.addr, "C after a multiply that sets flags (ARM7TDMI leaves it unpredictable)"});
    }
    return out;
}

FunctionOut emit_function(const Program& program, const FnBody& function, Stats& stats) { return FunctionEmitter(program, function, stats).run(); }

FunctionOut emit_instruction_test(const Program& program, int image, u32 address, const Insn* synthetic, const std::string& name, Stats& stats) {
    FnBody body;
    body.image = image;
    body.entry = address;
    body.addresses = {address};
    body.mode = synthetic ? synthetic->mode : program.x->code[image].at(address).mode;
    // A test runs the instruction alone, so the exploration's reading of the ARMv4T call idiom (MOV LR, PC or ADD LR, PC, #0 before a BX) does not apply to it: an instruction the
    // exploration made an indirect call is decoded again, and the test uses what the instruction is by itself.
    Insn plain;
    if (!synthetic) {
        const Insn& explored = program.x->code[image].at(address);
        if (explored.flow == Flow::indirect_call) {
            const Image& im = program.set->images[image];
            plain = decode(im.bytes, im.base, address, explored.mode, im.isa());
            synthetic = &plain;
        }
    }
    return FunctionEmitter(program, body, stats, &name, synthetic).run();
}

}  // namespace ndogs::emit
