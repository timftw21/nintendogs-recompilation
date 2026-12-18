// Self tests of the operand decoder the emitter uses: hand-assembled instructions with the operands
// worked out from the ARM architecture manual's encodings.

#include <chrono>
#include <fstream>

#include "common/selftest.h"
#include "recompiler/arm_ops.h"
#include "recompiler/emit.h"
#include "recompiler/emit_program.h"
#include "recompiler/program.h"

namespace ndogs {

namespace {

// An ARM9 code image of hand-assembled words at 0x02000000, explored from its first word.
struct Synthetic {
    ImageSet set;
    Explored x;
    explicit Synthetic(const std::vector<u32>& words) {
        Image im;
        im.cpu = Cpu::arm9;
        im.name = "synthetic";
        im.kind = "code";
        im.base = 0x02000000;
        im.size = static_cast<u32>(words.size() * 4);
        im.bytes.resize(im.size);
        std::memcpy(im.bytes.data(), words.data(), im.size);
        set.images.push_back(std::move(im));
        Entries entries;
        entries.list.emplace_back(Cpu::arm9, Source::entry, 0x02000000);
        x = explore(set, entries);
    }
};

}  // namespace

void recompiler_selftests(const CheckFn& check) {
    // ---- jump tables: the shapes that bound them
    {
        // CMP R0, #2; ADDLS PC, PC, R0, LSL #2; B default; three branches; default: BX LR
        Synthetic s({0xE3500002, 0x908FF100, 0xEA000002, 0xEA000001, 0xEA000000, 0xEAFFFFFF, 0xE12FFF1E});
        check("a jump table is bounded by the CMP before its ADDLS (three entries)", s.x.tables.size() == 1 && s.x.tables[0].value == 3 && s.x.unresolved.empty());
    }
    {
        // CMP R1, #7; BGT default; SUBS R0, R1, #2; ADDPL PC, PC, R0, LSL #2; B default; six branches; default: BX LR
        Synthetic s({0xE3510007, 0xCA000008, 0xE2510002, 0x508FF100, 0xEA000005, 0xEA000004, 0xEA000003, 0xEA000002, 0xEA000001, 0xEA000000, 0xEAFFFFFF, 0xE12FFF1E});
        check("a SUBS/ADDPL switch is bounded by the range check before it (6 entries, shape range)", s.x.tables.size() == 1 && s.x.tables[0].value == 6 && s.x.table_shapes.size() == 1 && s.x.table_shapes[0].note == "range" && s.x.unresolved.empty());
    }
    {
        // ADDGE after CMP R0, #0 only says the index is not negative: no bound from it, so the table stays unresolved
        Synthetic s({0xE3500000, 0xA08FF100, 0xEA000000, 0xEA000000, 0xE12FFF1E});
        check("a signed condition after CMP #0 is not an upper bound", s.x.tables.empty() && s.x.unresolved.size() == 1);
    }

    // ---- unreached functions in a gap: the rules that accept them and keep data out
    {
        // An entry (BX LR), then a function nothing reaches: PUSH {R4, LR}; MOV R4, R0; ADD R0, R4, #1; POP {R4, PC}
        Synthetic s({0xE12FFF1E, 0xE92D4010, 0xE1A04000, 0xE2840001, 0xE8BD8010});
        check("a function in a gap is entered (source gap) when every path ends in a return and the first instruction is unconditional",
              s.x.functions.size() == 2 && s.x.functions[1].address == 0x02000004 && s.x.functions[1].source == Source::gap);
    }
    {
        // An entry, a clamp (conditional only after CMP), then two data words that decode as conditional instructions
        Synthetic s({0xE12FFF1E, 0xE3500000, 0xD3A00000, 0xD12FFF1E, 0xE3500A01, 0xA3A00A01, 0xE12FFF1E, 0x02143C3C, 0x00000000});
        check("conditional execution after a flag setter is code; data that decodes as a conditional instruction is not", s.x.functions.size() == 2 && s.x.functions[1].address == 0x02000004);
    }
    {
        // A call to a known entry
        Synthetic known({0xE12FFF1E, 0xEBFFFFFD, 0xE12FFF1E});
        // A call into another run of unreached code: that run is entered first, then its caller (a chain)
        Synthetic chain({0xE12FFF1E, 0xEB000000, 0xE12FFF1E, 0xE12FFF1E});
        check("a gap function may call a known entry, or another gap function that is code on its own", known.x.functions.size() == 2 && chain.x.functions.size() == 4);
    }

    // ---- calls through a register that may unwind: only the sites knowledge/hints/outer_frame_returns.tsv lists
    {
        // ADD LR, PC, #0; BX R0 (the ARMv4T call idiom: the call returns to the word after the BX); BX LR
        Synthetic s({0xE28FE000, 0xE12FFF10, 0xE12FFF1E});
        Program program = build_program(s.set, s.x);
        emit::Stats stats;
        const std::string plain = emit::emit_function(program, program.functions[0], stats).text;
        check("an indirect call that is not listed stops on a wrong return (stop_return_mismatch) and cannot unwind", plain.find("stop_return_mismatch") != std::string::npos && plain.find("unwind_return") == std::string::npos);
        program.outer_returns[{9, 0x02000004}] = 0x02000000;
        const std::string listed = emit::emit_function(program, program.functions[0], stats).text;
        check("the same call listed for its CPU and address returns through unwind_return with the listed callee, and stops nowhere else", listed.find("unwind_return(c, t, 0x2000008u, 0x2000004u, tg, 0x2000000u)") != std::string::npos && listed.find("stop_return_mismatch") == std::string::npos);
        Program other = build_program(s.set, s.x);
        other.outer_returns[{7, 0x02000004}] = 0x02000000;   // another CPU's row does not apply
        const std::string wrong_cpu = emit::emit_function(other, other.functions[0], stats).text;
        check("a row for the other CPU, or another address, does not make the call unwind", wrong_cpu.find("unwind_return") == std::string::npos);
    }
    // ---- polling loops
    {
        // MOV R1, #0x04000000; ADD R1, R1, #6; loop: LDRH R0, [R1]; CMP R0, #0xC0; BNE loop; BX LR
        Synthetic s({0xE3A01301, 0xE2811006, 0xE1D100B0, 0xE35000C0, 0x1AFFFFFC, 0xE12FFF1E});
        const Program program = build_program(s.set, s.x);
        emit::Stats stats;
        emit::emit_function(program, program.functions[0], stats);
        check("a loop that reads VCOUNT until it equals a line is a polling loop of kind vcount", stats.polling_loops.size() == 1 && stats.polling_loops[0].kind == "vcount" && stats.polling_loops[0].address == 0x04000006 && !stats.polling_loops[0].bounded);
    }
    {
        // A counted loop over memory is not a wait: LDR R2, [R0], #4; SUBS R1, R1, #1; BNE loop
        Synthetic s({0xE4902004, 0xE2511001, 0x1AFFFFFC, 0xE12FFF1E});
        const Program program = build_program(s.set, s.x);
        emit::Stats stats;
        emit::emit_function(program, program.functions[0], stats);
        check("a counted loop over memory is not a polling loop", stats.polling_loops.empty());
    }

    auto arm = [](u32 word, u32 at = 0x02000000, Isa isa = Isa::v5te) {
        u8 b[4];
        std::memcpy(b, &word, 4);
        const Insn insn = decode(b, at, at, Mode::arm, isa);
        return std::pair{insn, decode_op(insn, isa)};
    };
    auto thumb = [](std::initializer_list<u16> halfwords, u32 at = 0x02000000, Isa isa = Isa::v5te) {
        std::vector<u8> b;
        for (u16 h : halfwords) b.push_back(static_cast<u8>(h)), b.push_back(static_cast<u8>(h >> 8));
        const Insn insn = decode(b, at, at, Mode::thumb, isa);
        return std::pair{insn, decode_op(insn, isa)};
    };
    auto agree = [](const std::pair<Insn, Op>& p) { return check_agreement(p.first, p.second).empty(); };

    {
        const auto p = arm(0xE1003281);  // smlabb r0, r1, r2, r3
        const Op& o = p.second;
        check("decode SMLABB: destination at bits 19:16, accumulator at 15:12, halves bottom", o.kind == Kind::smulxy && o.accumulate && o.rd == 0 && o.rn == 3 && o.rm == 1 && o.rs == 2 && !o.x && !o.y && agree(p));
    }
    {
        const auto p = arm(0xE16002A1);  // smultb r0, r1, r2
        check("decode SMULTB: x selects the top of Rm", p.second.kind == Kind::smulxy && !p.second.accumulate && p.second.x && !p.second.y && p.second.rd == 0 && agree(p));
    }
    {
        const auto p = arm(0xE0810392);  // umull r0, r1, r2, r3
        check("decode UMULL: RdHi at 19:16, RdLo at 15:12", p.second.kind == Kind::mull && !p.second.signed_mul && !p.second.accumulate && p.second.rdhi == 1 && p.second.rdlo == 0 && p.second.rm == 2 && p.second.rs == 3 && agree(p));
    }
    {
        const auto p = arm(0xE0910062);  // adds r0, r1, r2, rrx
        check("decode ADDS with RRX", p.second.kind == Kind::dp && p.second.opcode == kAdd && p.second.s && p.second.rrx && !p.second.reg_shift && p.second.rd == 0 && p.second.rn == 1 && p.second.rm == 2 && agree(p));
    }
    {
        const auto p = arm(0xE1A00021);  // mov r0, r1, lsr #32
        check("decode LSR #0 as LSR #32", p.second.kind == Kind::dp && p.second.shift == Shift::lsr && p.second.shift_amount == 32 && !p.second.rrx && agree(p));
    }
    {
        const auto p = arm(0xE1A00251);  // mov r0, r1, asr r2
        check("decode a shift by register: PC reads +12", p.second.reg_shift && p.second.shift == Shift::asr && p.second.rs == 2 && p.second.rm == 1 && p.second.pc == 0x0200000C && agree(p));
    }
    {
        const auto p = arm(0xE3A004FF);  // mov r0, #0xFF000000
        check("decode a rotated immediate", p.second.imm_operand && p.second.imm == 0xFF000000u && p.second.imm_rotated && agree(p));
    }
    {
        const auto p = arm(0xE1C020D0);  // ldrd r2, r3, [r0]
        check("decode LDRD on ARMv5TE and refuse it on ARMv4T", p.second.kind == Kind::ldst && p.second.load && p.second.width == 8 && p.second.rd == 2 && agree(p) && arm(0xE1C020D0, 0x02000000, Isa::v4t).second.kind == Kind::undefined);
    }
    {
        const auto p = arm(0xE59F0010);  // ldr r0, [pc, #0x10]
        check("decode a literal load: base PC + 8", p.second.kind == Kind::ldst && p.second.rn == 15 && p.second.imm == 0x10 && p.second.pre && p.second.up && p.second.pc_base == 0x02000008 && agree(p));
    }
    {
        const auto p = arm(0xE8BD8010);  // ldmfd sp!, {r4, pc}
        check("decode LDMFD SP!, {R4, PC}", p.second.kind == Kind::ldm && p.second.load && p.second.up && !p.second.pre && p.second.writeback && p.second.rn == 13 && p.second.reglist == 0x8010 && agree(p));
    }
    {
        const auto p = arm(0xE92D4010);  // stmfd sp!, {r4, lr}
        check("decode STMFD SP!, {R4, LR}", p.second.kind == Kind::ldm && !p.second.load && !p.second.up && p.second.pre && p.second.writeback && p.second.reglist == 0x4010 && agree(p));
    }
    {
        const auto p = arm(0xE10F0000);  // mrs r0, cpsr
        const auto q = arm(0xE129F001);  // msr cpsr_fc, r1
        check("decode MRS and MSR", p.second.kind == Kind::mrs && !p.second.spsr && p.second.rd == 0 && q.second.kind == Kind::msr && !q.second.spsr && q.second.mask == 9 && q.second.rm == 1 && agree(p) && agree(q));
    }
    {
        const auto p = arm(0xEE070F90);  // mcr p15, 0, r0, c7, c0, 4
        check("decode MCR p15", p.second.kind == Kind::cop && p.second.cop_transfer && !p.second.cop_read && p.second.cp == 15 && p.second.crn == 7 && p.second.crm == 0 && p.second.opc2 == 4 && p.second.rd == 0 && agree(p));
    }
    {
        const auto p = arm(0xEF050000);  // swi 0x050000
        check("decode SWI: the BIOS number is the comment's top byte", p.second.kind == Kind::swi && p.second.swi_number == 5 && p.second.comment == 0x050000 && agree(p));
    }
    {
        const auto p = arm(0xFA000001);  // blx #12 (immediate, H clear)
        check("decode BLX immediate (ARMv5 only)", p.second.kind == Kind::bl && p.second.target_mode == Mode::thumb && p.second.target == 0x02000000 + 8 + 4 && agree(p) && arm(0xFA000001, 0x02000000, Isa::v4t).second.kind == Kind::undefined);
    }
    {
        const auto p = arm(0xE1A0E00F);  // mov lr, pc
        check("MOV LR, PC is the ARMv4T call idiom's first half", links_from_pc(p.first) && !links_from_pc(arm(0xE1A0E000).first) && p.second.kind == Kind::dp && agree(p));
        check("ADD LR, PC, #0 is its second form; ADD LR, PC, #4 and ADD LR, R1, #0 are not", links_from_pc(arm(0xE28FE000).first) && !links_from_pc(arm(0xE28FE004).first) && !links_from_pc(arm(0xE281E000).first));
    }
    {
        const auto p = thumb({0x00D1});  // lsls r1, r2, #3
        check("decode a Thumb shift as MOVS with a shifted register", p.second.kind == Kind::dp && p.second.opcode == kMov && p.second.s && p.second.rd == 1 && p.second.rm == 2 && p.second.shift == Shift::lsl && p.second.shift_amount == 3 && agree(p));
    }
    {
        const auto p = thumb({0xBD10});  // pop {r4, pc}
        const auto q = thumb({0xB510});  // push {r4, lr}
        check("decode Thumb PUSH and POP as STMDB and LDMIA on SP", p.second.kind == Kind::ldm && p.second.load && p.second.reglist == 0x8010 && p.second.rn == 13 && q.second.kind == Kind::ldm && !q.second.load && q.second.reglist == 0x4010 && !q.second.up && agree(p) && agree(q));
    }
    {
        const auto p = thumb({0xF000, 0xF800});  // bl #4
        const auto q = thumb({0x4801}, 0x02000002);  // ldr r0, [pc, #4]
        check("decode a Thumb BL pair and a Thumb literal load that aligns the PC", p.second.kind == Kind::bl && p.second.size == 4 && p.second.target == 0x02000004 && agree(p) && q.second.kind == Kind::ldst && q.second.pc_base == 0x02000004 && q.second.imm == 4 && agree(q));
    }
    {
        const auto p = thumb({0x4350});  // muls r0, r2 (Rd = Rm * Rd)
        check("decode a Thumb MUL", p.second.kind == Kind::mul && p.second.s && p.second.rd == 0 && p.second.rm == 2 && p.second.rs == 0 && agree(p));
    }
    {
        const auto p = thumb({0x4249});  // negs r1, r1
        check("decode Thumb NEG as RSBS #0", p.second.kind == Kind::dp && p.second.opcode == kRsb && p.second.imm_operand && p.second.imm == 0 && p.second.s && agree(p));
    }

    // ---- what the CPU checks against Unicorn found (phase 3)
    {
        // Words the gap pass once took for code: a halfword load into PC and data processing into PC other than MOV, ADD and SUB.
        const auto ldrsh_pc = arm(0xE018F8FB);  // ldrsh pc, [r8], -r11
        const auto rsbs_pc = arm(0xE07AF046);   // rsbs pc, r10, r6, asr #32
        const auto ldm_r7 = arm(0xE8978006);    // ldm r7, {r1, r2, pc}
        const auto pop = arm(0xE8BD8010);       // ldm sp!, {r4, pc}
        const auto subs = arm(0xE25EF004);      // subs pc, lr, #4
        check("a halfword or signed load into PC is undefined, not a branch", ldrsh_pc.first.flow == Flow::undefined);
        check("RSBS PC and a load of PC from a base that is no stack are unusual: a gap function does not end in one", rsbs_pc.first.unusual && ldm_r7.first.unusual && !pop.first.unusual && !subs.first.unusual);
    }
    {
        auto text_of = [](u32 word) {
            Synthetic s({word});
            const Program program = build_program(s.set, s.x);
            emit::Stats stats;
            return emit::emit_instruction_test(program, 0, 0x02000000, nullptr, "t", stats).text;
        };
        const std::string lsls = text_of(0xE1B02082);  // lsls r2, r2, #1
        check("a shifter carry that reads the register the result overwrites is taken before the write", lsls.find("bool sc =") != std::string::npos && lsls.find("bool sc =") < lsls.find("r2 = t"));
        check("LDM without ! and the base in the list does not write the base back", text_of(0xE8900007).find("r0 = nb") == std::string::npos);  // ldm r0, {r0, r1, r2}
        check("LDM with ! and the base not last in the list writes it back (ARMv5)", text_of(0xE8B00003).find("r0 = nb") != std::string::npos);  // ldm r0!, {r0, r1}
        check("STR of PC stores the address plus 12", text_of(0xE581F000).find("0x200000cu") != std::string::npos);  // str pc, [r1]
        check("a CPU test of BX LR returns R14 and a test of an ordinary instruction returns the next address",
              text_of(0xE12FFF1E).find("return exchange_target(r14);") != std::string::npos && text_of(0xE0800001).find("return 0x2000004u;") != std::string::npos);
    }
    {
        // The generated folder's cleanup: what an earlier run wrote and this one did not goes, at any depth; foreign files stay and are named.
        const fs::path dir = fs::temp_directory_path() / std::format("ndogs_selftest_generated_{}", std::chrono::steady_clock::now().time_since_epoch().count());
        if (!fs::create_directory(dir)) fail("selftest directory is already in use");
        fs::create_directories(dir / "sub");
        auto put = [&](const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; };
        put(dir / "kept.cpp", "// Generated by nintendogs-tool recompile. Do not edit.\nx\n");
        put(dir / "old.cpp", "// Generated by nintendogs-tool recompile. Do not edit.\nx\n");
        put(dir / "old.cmake", "# Generated by nintendogs-tool recompile. Do not edit.\nx\n");
        put(dir / "sub" / "deep.cpp", "// Generated by nintendogs-tool recompile --stage tests. Do not edit.\nx\n");
        put(dir / "mine.txt", "a file of someone else's\n");
        std::vector<std::string> foreign;
        const u64 removed = remove_stale_generated(dir, {"kept.cpp"}, foreign);
        check("the generated folder is cleaned of every earlier output at any depth and foreign files are named, not touched",
              removed == 3 && fs::exists(dir / "kept.cpp") && !fs::exists(dir / "old.cpp") && !fs::exists(dir / "old.cmake") && !fs::exists(dir / "sub" / "deep.cpp") && fs::exists(dir / "mine.txt") && foreign.size() == 1 && foreign[0] == "mine.txt");
        fs::remove_all(dir);
    }
}

}  // namespace ndogs
