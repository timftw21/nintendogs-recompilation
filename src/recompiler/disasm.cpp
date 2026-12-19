#include "recompiler/disasm.h"

#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ndogs {

namespace {

using CreateDisasm = void* (*)(const char*, const char*, const char*, void*, int, void*, void*);
using SetOptions = int (*)(void*, u64);
using DisasmInstruction = size_t (*)(void*, u8*, u64, u64, char*, size_t);
using Dispose = void (*)(void*);
using Init = void (*)();

struct LlvmC {
    std::string path;
    CreateDisasm create = nullptr;
    SetOptions options = nullptr;
    DisasmInstruction instruction = nullptr;
    Dispose dispose = nullptr;
};

void* open_library(std::string& path) {
#if defined(NDOGS_PLAYER)
    // The installer's translation (src/setup/install.cpp) uses LLVM only for the text of its reports, and players have no LLVM: the setup build never
    // loads it, so that every PC translates alike.
    (void)path;
    return nullptr;
#elif defined(_WIN32)
    const char* candidates[] = {"LLVM-C.dll", "C:\\Program Files\\LLVM\\bin\\LLVM-C.dll"};
    for (const char* c : candidates)
        if (HMODULE h = LoadLibraryA(c)) {
            char buffer[MAX_PATH];
            const DWORD length = GetModuleFileNameA(h, buffer, MAX_PATH);
            path.assign(buffer, length);
            return h;
        }
#else
    const char* candidates[] = {"libLLVM.so", "libLLVM-C.so", "libLLVM.so.23.1", "libLLVM-23.so"};
    for (const char* c : candidates)
        if (void* h = dlopen(c, RTLD_NOW | RTLD_LOCAL)) {
            path = c;
            return h;
        }
#endif
    return nullptr;
}

void* symbol(void* library, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
#else
    return dlsym(library, name);
#endif
}

const LlvmC& llvm() {
    static LlvmC api;
    static std::once_flag once;
    std::call_once(once, [] {
        void* lib = open_library(api.path);
        if (!lib) return;
        for (const char* init : {"LLVMInitializeARMTargetInfo", "LLVMInitializeARMTargetMC", "LLVMInitializeARMDisassembler"}) {
            auto f = reinterpret_cast<Init>(symbol(lib, init));
            if (!f) return;
            f();
        }
        api.create = reinterpret_cast<CreateDisasm>(symbol(lib, "LLVMCreateDisasmCPUFeatures"));
        api.options = reinterpret_cast<SetOptions>(symbol(lib, "LLVMSetDisasmOptions"));
        api.instruction = reinterpret_cast<DisasmInstruction>(symbol(lib, "LLVMDisasmInstruction"));
        api.dispose = reinterpret_cast<Dispose>(symbol(lib, "LLVMDisasmDispose"));
    });
    return api;
}

bool is_ident(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

void split(std::string_view text, std::string_view& mnemonic, std::string_view& operands) {
    const size_t comment = text.find("@");
    if (comment != std::string_view::npos) text = text.substr(0, comment);
    const size_t end = text.find_last_not_of(" \t\r\n");
    text = end == std::string_view::npos ? std::string_view{} : text.substr(0, end + 1);
    while (!text.empty() && (text.front() == '\t' || text.front() == ' ')) text.remove_prefix(1);
    const size_t gap = text.find_first_of("\t ");
    mnemonic = text.substr(0, gap);
    operands = gap == std::string_view::npos ? std::string_view{} : text.substr(gap + 1);
    while (!operands.empty() && (operands.front() == '\t' || operands.front() == ' ')) operands.remove_prefix(1);
}

constexpr std::string_view kConditions[14] = {"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"};

// Removes the condition suffix LLVM prints (before any .w/.n qualifier).
std::string strip_condition(std::string_view mnemonic, u8 cond, bool& stripped) {
    stripped = false;
    std::string m(mnemonic);
    if (cond >= 14) return m;
    std::string qualifier;
    if (const size_t dot = m.find('.'); dot != std::string::npos) {
        qualifier = m.substr(dot);
        m.resize(dot);
    }
    for (const std::string_view c : {kConditions[cond], cond == 2 ? std::string_view("cs") : cond == 3 ? std::string_view("cc") : std::string_view{}}) {
        if (!c.empty() && m.size() > c.size() && m.ends_with(c)) {
            m.resize(m.size() - c.size());
            stripped = true;
            break;
        }
    }
    return m + qualifier;
}

bool is_core_register(std::string_view tok) {
    if (tok.size() < 2 || tok.size() > 3 || tok[0] != 'r') return false;
    int n = 0;
    for (char c : tok.substr(1)) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + (c - '0');
    }
    return n <= 12;
}

}  // namespace

Disassembler::Disassembler(Isa isa, Mode mode) {
    const LlvmC& api = llvm();
    if (!api.create || !api.instruction || !api.dispose)
        fail("LLVM-C with the ARM disassembler was not found; install Clang/LLVM and put its bin directory on PATH");
    const char* triple = isa == Isa::v5te ? (mode == Mode::arm ? "armv5te-none-eabi" : "thumbv5te-none-eabi")
                                          : (mode == Mode::arm ? "armv4t-none-eabi" : "thumbv4t-none-eabi");
    const char* cpu = isa == Isa::v5te ? "arm946e-s" : "arm7tdmi";
    context_ = api.create(triple, cpu, "", nullptr, 0, nullptr, nullptr);
    if (!context_) fail("LLVM-C could not create a {} disassembler", triple);
    if (api.options) api.options(context_, 2 /* print immediates in hex */);
    if (mode == Mode::arm) {
        multiply_context_ = api.create(triple, cpu, "+v6", nullptr, 0, nullptr, nullptr);
        if (multiply_context_ && api.options) api.options(multiply_context_, 2);
    }
}

Disassembler::~Disassembler() {
    if (context_) llvm().dispose(context_);
    if (multiply_context_) llvm().dispose(multiply_context_);
}

size_t Disassembler::disassemble(std::span<const u8> bytes, u32 pc, std::string& text, bool* multiply_fallback) const {
    if (multiply_fallback) *multiply_fallback = false;
    u8 buffer[8]{};
    const size_t n = std::min<size_t>(bytes.size(), sizeof buffer);
    std::copy_n(bytes.begin(), n, buffer);
    char out[256];
    size_t size = llvm().instruction(context_, buffer, n, pc, out, sizeof out);
    if (!size && multiply_context_ && n >= 4) {
        u32 word = 0;
        std::memcpy(&word, buffer, 4);
        // The ARMv4/v5 multiplies: bits 27-24 zero, bits 7-4 0b1001, and opcode
        // (bits 23-21) MUL, MLA or a long multiply (UMAAL and MLS are ARMv6 and later).
        const u32 opcode = (word >> 21) & 7;
        if ((word >> 28) != 15 && (word & 0x0F0000F0) == 0x00000090 && opcode != 2 && opcode != 3) {
            size = llvm().instruction(multiply_context_, buffer, n, pc, out, sizeof out);
            if (size && multiply_fallback) *multiply_fallback = true;
        }
    }
    if (!size) {
        text.clear();
        return 0;
    }
    text = out;
    while (!text.empty() && (text.front() == '\t' || text.front() == ' ')) text.erase(text.begin());
    for (char& c : text)
        if (c == '\t') c = ' ';
    return size;
}

std::string Disassembler::library_path() { return llvm().path; }

std::string instruction_mnemonic(std::string_view text, u8 cond) {
    std::string_view mnemonic, operands;
    split(text, mnemonic, operands);
    bool stripped = false;
    return strip_condition(mnemonic, cond, stripped);
}

std::string instruction_form(std::string_view text, u8 cond) {
    std::string_view mnemonic, ops;
    split(text, mnemonic, ops);
    bool stripped = false;
    std::string out = strip_condition(mnemonic, cond, stripped);
    if (stripped) out += "<c>";
    if (ops.empty()) return out;
    out += ' ';
    for (size_t i = 0; i < ops.size();) {
        const char c = ops[i];
        if (c == '{') {  // register list
            const size_t close = ops.find('}', i);
            const std::string_view list = ops.substr(i, close == std::string_view::npos ? std::string_view::npos : close - i + 1);
            std::string kept;
            for (const std::string_view special : {"sp", "lr", "pc"})
                if (list.find(special) != std::string_view::npos) kept += "," + std::string(special);
            out += "{list" + kept + "}";
            i += list.size();
        } else if (c == '#') {
            out += '#';
            ++i;
            if (i < ops.size() && ops[i] == '-') ++i;
            while (i < ops.size() && ops[i] != ',' && ops[i] != ']' && ops[i] != '}' && ops[i] != ' ' && ops[i] != '!') ++i;
        } else if (c >= '0' && c <= '9') {
            while (i < ops.size() && is_ident(ops[i])) ++i;
            out += '#';
        } else if (is_ident(c)) {
            const size_t start = i;
            while (i < ops.size() && is_ident(ops[i])) ++i;
            const std::string_view tok = ops.substr(start, i - start);
            out += is_core_register(tok) ? std::string_view("r") : tok;
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

}  // namespace ndogs
