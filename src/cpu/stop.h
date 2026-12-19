#pragma once
// The one runtime stop (DESIGN.txt sections 2 and 3, "never fake success").
//
// Anything the generated code or the runtime cannot do correctly ends the run here: an unbound SWI,
// an I/O register nothing implements, a CP15 operation nothing records, a dispatch miss, a return to
// anywhere but the caller, a jump table index out of range. The stop writes a structured report
// (JSON, to stderr and to the report file when one is set) with the CPU, the reason, the guest PC, the
// address, width and value involved, and the registers in the context, and then ends the process.
// It never throws and never returns.

#include "cpu/context.h"

#ifndef NDOGS_MODULE
#include <string>
#endif

namespace ndogs {

enum class StopReason : u32 {
    UnboundSwi,             // a SWI no BIOS routine is bound to yet
    UnimplementedIo,        // a load or store in the I/O range with no register behind it
    UnimplementedCp15,      // an MCR/MRC p15 operation nothing records
    WaitForInterrupt,       // CP15 wait-for-interrupt: the halt hook is not bound yet
    UnboundCoprocessor,     // MCR/MRC/CDP/LDC/STC to a coprocessor other than CP15
    DispatchMiss,           // an indirect call or branch to an address that is no function entry
    OverlayNotResident,     // a call into the overlay region while no candidate overlay is resident
    ReturnMismatch,         // a return to anywhere but the caller (a loaded context, a longjmp, a skipped call)
    NotAnEntry,             // a direct branch or call to an address that is not a function entry
    FlowOffEnd,             // execution ran off the end of known code
    JumpTableRange,         // a jump table branch whose index is outside the recovered table
    UndefinedInstruction,   // an undefined instruction word (the census proved there are none)
    UnsupportedInstruction, // an instruction with no defined behaviour in this runtime
    Breakpoint,             // BKPT
    MemoryFault,            // the host faulted on a guest access
    Internal,               // a runtime invariant failed
    Hang,                   // both CPUs wait and nothing can wake them, or the watchdog found no progress
    UnmappedAccess,         // a guest load or store at an address no view maps (the host faulted)
    UnimplementedRegisterBit,  // an I/O register access whose value or width asks for behaviour nothing implements
    ThreadFault,            // a guest thread switch that does not match what the SDK saved or loaded
    OverlayMismatch,        // the bytes of a loaded overlay differ from the extracted image
    ImageMismatch,          // RAM after the start-up code differs from the extracted images
    MemoryLimit,            // the run passed the host memory limit (1 GiB private bytes)
    UnsupportedVideo,       // a frame uses a video feature the pipeline does not implement (the report names it)
    VideoMismatch,          // the GPU composer and the CPU reference disagree on a frame
    GpuFault,               // a Vulkan call failed or a GPU wait timed out (the report names the last dispatches)
    InvalidMsrMode,         // a privileged MSR CPSR_c tried to select a nonexistent bank
};

const char* stop_reason_name(StopReason reason);
const char* stop_reason_text(StopReason reason);  // one sentence

// What a stop carries besides the reason.
struct StopDetail {
    u32 pc = 0;       // the guest address the stop belongs to (the instruction, the call site)
    u32 address = 0;  // the address involved: the I/O address, the dispatch target, the return address
    u32 width = 0;    // access width in bytes, when an access is involved
    u32 value = 0;    // the value written, the SWI number, the word of an undefined instruction
    u32 extra = 0;    // a second value: the expected return address, the table size
    const char* text = nullptr;
};

// Writes the report and ends the process with kStopExitCode.
[[noreturn]] NDOGS_API void guest_stop(Context& c, StopReason reason, const StopDetail& detail);
[[noreturn]] NDOGS_API void guest_stop(Context& c, StopReason reason, u32 pc, u32 address = 0, const char* text = nullptr);

inline constexpr int kStopExitCode = 1;

#ifndef NDOGS_MODULE  // the rest is the host's

// What the last stop was, for the hook (filled in before the hook runs).
struct StopInfo {
    StopReason reason = StopReason::Internal;
    StopDetail detail;
    std::string text;
    u32 cpu = 0;
};
const StopInfo& stop_info();

// The report as JSON, for tests and tools that want to see it without ending the process.
std::string stop_report_json(const Context& c, StopReason reason, const StopDetail& detail);

// For the CPU checks: while an escape is set, a stop records its report in stop_info() and jumps back to the jmp_buf (std::longjmp)
// instead of printing and ending the process. Generated code and the runtime hold no destructors, so the jump skips nothing.
// Where a stop that names no guest pc (a device handler's) gets one: the guest address of the I/O instruction being handled, which the machine installs.
using PcHint = u32 (*)(const Context& c);
void stop_set_pc_hint(PcHint hint);
void stop_set_escape(void* jump_buffer);  // a std::jmp_buf*, or null to clear
// A guest backtrace for a stop report: a function returning the text of a JSON array (the machine installs one that maps the host stack to guest functions).
using BacktraceProvider = std::string (*)();
void stop_set_backtrace_provider(BacktraceProvider provider);
// Where the report is also written (empty: stderr only).
void stop_set_report_file(const std::string& path);
// Called with the report text just before the process ends, so a harness can flush what it has.
using StopHook = void (*)(const std::string& report);
void stop_set_hook(StopHook hook);
#endif

}  // namespace ndogs
