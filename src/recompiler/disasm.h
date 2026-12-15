#pragma once
// ARM and Thumb text disassembly through LLVM's C API (LLVM-C), loaded at run
// time from the Clang/LLVM installation the build already requires. Used by
// inspection and censuses as an independent reference, never by generated code.

#include "common/bytes.h"
#include "recompiler/arm_decode.h"

namespace ndogs {

class Disassembler {
public:
    // One disassembler per CPU and state: the ARM9 is an ARM946E-S (ARMv5TE),
    // the ARM7 an ARM7TDMI (ARMv4T). Fails with a clear message when LLVM-C
    // cannot be loaded.
    Disassembler(Isa isa, Mode mode);
    ~Disassembler();
    Disassembler(const Disassembler&) = delete;
    Disassembler& operator=(const Disassembler&) = delete;

    // Disassembles the instruction at the start of `bytes` (at guest address
    // `pc`). Returns its size, or 0 when LLVM cannot decode it.
    //
    // LLVM's ARMv4T and ARMv5TE decoders reject every ARM-state multiply (MUL,
    // MLA and the long forms: their pre-v6 encodings exist only for code
    // generation). Those words are decoded again with v6 features, and only a
    // multiply is accepted from that pass; `multiply_fallback` reports it.
    size_t disassemble(std::span<const u8> bytes, u32 pc, std::string& text, bool* multiply_fallback = nullptr) const;

    static std::string library_path();

private:
    void* context_ = nullptr;
    void* multiply_context_ = nullptr;  // ARM state only
};

// "ldr r0, [pc, #0x10]" -> "ldr r, [pc, #]": registers r0-r12 become r, numbers
// become #, register lists become {list} (keeping sp, lr and pc), and a
// condition suffix (as the decoder reports it) becomes <c>.
std::string instruction_form(std::string_view text, u8 cond);
std::string instruction_mnemonic(std::string_view text, u8 cond);

}  // namespace ndogs
