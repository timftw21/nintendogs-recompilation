#pragma once
// Internals of the C++ emitter: the per-function emitter class shared by emit_function.cpp (frame and
// dataflow) and emit_insn.cpp (instruction semantics).

#include <array>
#include <unordered_map>

#include "recompiler/emit.h"

namespace ndogs::emit {

// What is known of the registers at a point: block-local constants extended over the function by a
// forward dataflow that merges at joins. Calls, SWIs and indirect calls forget everything (the
// callee is not assumed to preserve any register).
struct ConstState {
    bool valid = false;
    u16 known = 0;
    std::array<u32, 16> value{};
    bool operator==(const ConstState& o) const;
};

std::string kind_name(const Op& op);

class FunctionEmitter {
public:
    FunctionEmitter(const Program& program, const FnBody& function, Stats& stats, const std::string* test_name = nullptr, const Insn* synthetic = nullptr);
    FunctionOut run();

private:
    struct Inst {
        u32 addr = 0;
        const Insn* insn = nullptr;
        Op op;
        std::vector<int> succ;
        bool falls = false;
        // What emission records about the instruction (the first pass).
        u16 use = 0, def = 0, cdef = 0, def_post = 0;
        u8 fuse = 0, fdef = 0, fdef_post = 0, fcdef = 0;
        bool sync = false;   // writes back every dirty register unconditionally (the dirty set is empty afterwards)
        bool exits = false;  // leaves the function on some path (writes back and returns or tail-calls)
        bool syncs_flags = false;  // the write-back includes the flags
        int poll = -1;  // the polling loop this back-edge belongs to (index into polls_)
        bool conditional_wrap = false;
        bool unpredictable_c = false;  // a multiply that sets flags on the ARM7: its C flag is unpredictable
        std::string text;
        // The dataflow results.
        ConstState cs;
        u16 dirty_in = 0xFFFF;
        bool fdirty_in = true;
        u8 need = kAllFlags;       // flags later code (or an exit) reads
        u8 need_true = kAllFlags;  // flags later code in the function reads
    };

    // ---- emit_function.cpp
    void build();
    void constant_flow();
    void find_polling_loops();
    // A direct call to a function that only reads memory (loads, arithmetic and branches: no store, call, SWI or coprocessor access) and whose
    // result a loop tests: the loop waits for memory the other CPU writes, as a loop that loads the word itself does.
    bool is_reading_call(const Inst& call) const;
    std::string return_check(u32 ret, std::string_view target = "tg") const;
    std::optional<u32> polling_call_register(const Inst& call) const;
    void note_dynamic_transfer(const std::string& kind, bool constant_target);
    std::pair<std::string, std::string> origin_of(u32 reg, size_t index, int depth);
    void harvest();
    void liveness();
    void dirtiness();
    void emit_all();
    std::string assemble();
    void transfer(ConstState& s, const Inst& in) const;
    void emit_one(Inst& in);
    std::string fallthrough_text(Inst& in);
    std::string label(u32 address) const { return std::format("L_{:08x}", address); }
    int index_at(u32 address) const {
        const auto it = index_of_.find(address);
        return it == index_of_.end() ? -1 : it->second;
    }

    // ---- registers, flags and write-back (emit_function.cpp)
    std::string R(u32 r);                              // a register read (R15 is the constant PC of the operation)
    void W(u32 r, const std::string& expr);            // `rN = expr;`
    void line(const std::string& s);
    std::string lit(u32 v) const { return std::format("0x{:x}u", v); }
    std::string cond_text(u8 cond);
    void flag_use(u8 mask) { cur_->fuse |= mask; }
    void flag_def(u8 mask, bool kills = true);        // `kills` false: the flag is only conditionally or partly defined
    bool want(u8 mask) const { return (cur_->need & mask) != 0; }
    std::string spill(bool clear);         // statements writing the dirty registers (and flags) to the context
    std::string reload_text() const;                   // statements reloading the registers the function reads
    void after_reload();                               // the locals equal the context again
    void begin_sync();                       // an unconditional write-back point: later writes are def_post
    void begin_exit();
    std::string pack_flags() const;
    std::string unpack_flags() const;

    // ---- emit_insn.cpp
    void emit_dp();
    void emit_mul();
    void emit_mull();
    void emit_dsp();
    void emit_qarith();
    void emit_ldst();
    void emit_ldm();
    void emit_swp();
    void emit_b();
    void emit_bl();
    void emit_bx();
    void emit_blx_reg();
    void emit_psr();
    void emit_swi();
    void emit_cop();
    void emit_unsupported(const std::string& why);

    struct Operand2 {
        std::string value;
        std::string carry;  // a bool expression for the shifter's carry-out; empty: the carry flag is unchanged
    };
    Operand2 operand2(bool carry_needed);
    std::string shifted_register(u32 rm, Shift shift, u32 amount, bool rrx, std::string* carry);
    std::string offset_expression();                   // single transfer: the offset as u32 (before the sign)
    std::optional<u32> known(u32 r) const;
    std::optional<u32> constant_address();             // single transfer: the effective address when proven constant

    // A memory access of `width` bytes at the address expression `a` (a named u32) or the constant `k`.
    // Loads assign to `dest` (a register name or temporary); stores read the value expression `v`.
    void mem_load(const std::string& dest, u8 width, bool sign, const std::string& a, std::optional<u32> k, bool unaligned_rules = true);
    void mem_store(u8 width, const std::string& a, std::optional<u32> k, const std::string& v);
    std::string plain_load(u8 width, bool sign, const std::string& a) const;
    std::string plain_store(u8 width, const std::string& a, const std::string& v) const;
    std::string io_load_text(u8 width, bool sign, const std::string& a, bool constant_address) const;

    // Control flow.
    void emit_goto(u32 target);
    void emit_tail(const Resolved& r, u32 target, Mode mode);
    void emit_branch_to(u32 target, Mode mode, bool unconditional_edge);
    void emit_call_resolved(const Resolved& r, u32 target, u32 ret, bool explicit_return);
    void emit_call_dynamic(const std::string& target_value, u32 ret);
    void emit_return(const std::string& value_expr);
    void emit_jump_dynamic(const std::string& value_expr);
    void emit_pc_write(const std::string& value_expr, bool interwork, const std::optional<u32>& constant);
    void emit_transfer(const std::string& value, const std::optional<u32>& constant, bool call, u32 ret);
    void emit_table(const std::string& index);
    void emit_continue_after_call(u32 ret);
    void emit_back_edge_check(u32 target);
    void note_unresolved_overlay(u32 target);
    void set_dest(const std::string& dest, const std::string& expr);   // assigns a register or temporary, recording the write
    std::string capture_tail(const Resolved& r, u32 target, Mode mode);
    u32 return_address() const { return cur_->addr + cur_->op.size + (cur_->op.mode == Mode::thumb ? 1u : 0u); }
    std::string site() const { return lit(cur_->addr); }
    // The address a safe point reports: where the interrupted code resumes, with bit 0 set in Thumb state (the BIOS's IRQ entry saves T in SPSR).
    std::string irq_site(u32 address) const { return lit(address | (insts_[index_at(address)].op.mode == Mode::thumb ? 1u : 0u)); }

    const Program& prog_;
    const FnBody& fn_;
    Stats& stats_;
    const Image& image_;
    int image_index_ = 0;
    bool arm7_ = false;
    std::string mem_;  // "M9" or "M7"

    std::vector<Inst> insts_;
    std::unordered_map<u32, int> index_of_;
    std::set<u32> labels_;
    std::string body_;
    std::set<std::string> externs_;
    std::set<IoStub> io_stubs_;
    std::vector<PollingLoop> polls_;
    u16 used_ = 0, defd_ = 0;
    bool flags_used_ = false, has_fdefs_ = false;

    Inst* cur_ = nullptr;
    std::vector<std::string> lines_;
    u16 running_dirty_ = 0;
    bool running_fdirty_ = false;
    bool synced_ = false;  // a sync point already happened in the current instruction
    bool harvesting_ = false;
    const Insn* synthetic_ = nullptr;  // a test of an instruction the image does not hold
    bool test_ = false;         // a CPU test: the one instruction alone, every transfer out of it a return of the address
    std::string test_name_;
    // Whether `target` is an instruction of this body that a branch can reach with a goto (never in a test: control leaves it).
    bool inside(u32 target, Mode mode) const {
        if (test_) return false;
        const int k = index_at(target);
        return k >= 0 && insts_[k].op.mode == mode;
    }
};

}  // namespace ndogs::emit
