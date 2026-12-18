#include "cpu/stop.h"

#include <atomic>
#include <cstdio>
#include <csetjmp>
#include <cstdlib>

#include "common/file.h"
#include "common/json.h"
#include "cpu/dispatch.h"
#include "cpu/runtime.h"
#include "system/hardware_names.h"

namespace ndogs {

namespace {

std::string g_report_file;
StopHook g_hook = nullptr;
BacktraceProvider g_backtrace = nullptr;
PcHint g_pc_hint = nullptr;
thread_local void* g_escape = nullptr;  // a std::jmp_buf* on the calling thread
thread_local StopInfo g_info;
std::atomic<bool> g_stopping{false};

std::string hex32(u32 v) { return std::format("0x{:08x}", v); }

}  // namespace

void stop_set_report_file(const std::string& path) { g_report_file = path; }
void stop_set_hook(StopHook hook) { g_hook = hook; }
void stop_set_backtrace_provider(BacktraceProvider provider) { g_backtrace = provider; }
void stop_set_pc_hint(PcHint hint) { g_pc_hint = hint; }
void stop_set_escape(void* jump_buffer) { g_escape = jump_buffer; }
const StopInfo& stop_info() { return g_info; }

const char* stop_reason_name(StopReason reason) {
    switch (reason) {
        case StopReason::UnboundSwi: return "unbound_swi";
        case StopReason::UnimplementedIo: return "unimplemented_io";
        case StopReason::UnimplementedCp15: return "unimplemented_cp15";
        case StopReason::WaitForInterrupt: return "wait_for_interrupt";
        case StopReason::UnboundCoprocessor: return "unbound_coprocessor";
        case StopReason::DispatchMiss: return "dispatch_miss";
        case StopReason::OverlayNotResident: return "overlay_not_resident";
        case StopReason::ReturnMismatch: return "return_mismatch";
        case StopReason::NotAnEntry: return "not_an_entry";
        case StopReason::FlowOffEnd: return "flow_off_end";
        case StopReason::JumpTableRange: return "jump_table_range";
        case StopReason::UndefinedInstruction: return "undefined_instruction";
        case StopReason::UnsupportedInstruction: return "unsupported_instruction";
        case StopReason::Breakpoint: return "breakpoint";
        case StopReason::MemoryFault: return "memory_fault";
        case StopReason::Internal: return "internal";
        case StopReason::Hang: return "hang";
        case StopReason::UnmappedAccess: return "unmapped_access";
        case StopReason::UnimplementedRegisterBit: return "unimplemented_register_bit";
        case StopReason::ThreadFault: return "thread_fault";
        case StopReason::OverlayMismatch: return "overlay_mismatch";
        case StopReason::ImageMismatch: return "image_mismatch";
        case StopReason::MemoryLimit: return "memory_limit";
        case StopReason::UnsupportedVideo: return "unsupported_video";
        case StopReason::VideoMismatch: return "video_mismatch";
        case StopReason::GpuFault: return "gpu_fault";
        case StopReason::InvalidMsrMode: return "invalid_msr_mode";
    }
    return "?";
}

const char* stop_reason_text(StopReason reason) {
    switch (reason) {
        case StopReason::UnboundSwi: return "the guest executed a SWI that no BIOS routine is bound to yet";
        case StopReason::UnimplementedIo: return "the guest accessed an I/O register that nothing implements yet";
        case StopReason::UnimplementedCp15: return "the guest executed a CP15 operation that nothing records";
        case StopReason::WaitForInterrupt: return "the guest waited for an interrupt (CP15 halt) and no halt is bound yet";
        case StopReason::UnboundCoprocessor: return "the guest executed a coprocessor instruction for a coprocessor other than CP15";
        case StopReason::DispatchMiss: return "the guest called or branched indirectly to an address that is not a verified function entry";
        case StopReason::OverlayNotResident: return "the guest called into the overlay region while none of the overlays that define the target is resident";
        case StopReason::ReturnMismatch: return "a function returned to an address other than its caller's (a loaded context, a longjmp or a skipped call)";
        case StopReason::NotAnEntry: return "a direct branch or call targets an address that is not a function entry in the state it is entered in";
        case StopReason::FlowOffEnd: return "execution ran off the end of the known code of a function";
        case StopReason::JumpTableRange: return "a jump table branch computed an index outside the recovered table";
        case StopReason::UndefinedInstruction: return "the guest executed an undefined instruction";
        case StopReason::UnsupportedInstruction: return "the guest executed an instruction that has no defined behaviour in this runtime";
        case StopReason::Breakpoint: return "the guest executed BKPT";
        case StopReason::MemoryFault: return "the host faulted on a guest memory access";
        case StopReason::Internal: return "a runtime invariant failed";
        case StopReason::Hang: return "the run cannot make progress: nothing can wake the CPUs, or the watchdog saw no progress";
        case StopReason::UnmappedAccess: return "the guest loaded from or stored to an address that no memory is mapped at";
        case StopReason::UnimplementedRegisterBit: return "the guest accessed a register using an unsupported width or value";
        case StopReason::ThreadFault: return "a guest thread switch does not match the contexts the SDK saved and loaded";
        case StopReason::OverlayMismatch: return "the bytes of a loaded overlay differ from the extracted overlay image";
        case StopReason::ImageMismatch: return "RAM after the start-up code differs from the extracted images";
        case StopReason::MemoryLimit: return "the run passed its host memory limit";
        case StopReason::UnsupportedVideo: return "a frame uses a video feature the pipeline does not implement";
        case StopReason::VideoMismatch: return "the GPU composer and the CPU reference differ on a frame";
        case StopReason::GpuFault: return "a Vulkan call failed or a GPU wait timed out";
        case StopReason::InvalidMsrMode: return "MSR selects an invalid processor mode";
    }
    return "";
}

std::string stop_report_json(const Context& c, StopReason reason, const StopDetail& d) {
    JsonWriter json;
    json.begin_object().key("guest_stop").begin_object();
    const Cpu cpu = c.cpu == 7 ? Cpu::arm7 : Cpu::arm9;
    json.field("cpu", cpu_name(cpu)).field("reason", stop_reason_name(reason)).field("message", stop_reason_text(reason));
    json.field("pc", hex32(d.pc)).field("address", hex32(d.address));
    if (d.width) json.field("width", d.width);
    json.field("value", hex32(d.value));
    if (d.extra) json.field("extra", hex32(d.extra));
    if (reason == StopReason::UnimplementedIo || (reason == StopReason::UnimplementedRegisterBit && layout::is_io(d.address)))
        json.field("register", io_register_label(cpu, d.address));
    if (reason == StopReason::UnboundSwi) json.field("bios_function", std::string(swi_name(cpu, d.value)));
    if (d.text) json.field("text", d.text);
    json.field("image", std::string(guest_image_at(cpu, d.pc)));
    if (c.cpu == 9) json.field("resident_overlay", static_cast<s32>(resident_overlay()));
    json.field("thread", hex32(c.thread));
    json.key("r").begin_array();
    for (int i = 0; i < 15; ++i) json.value(hex32(c.r[i]));
    json.value(hex32(d.pc));
    json.end_array();
    json.field("cpsr", hex32(c.flags | c.cpsr)).field("spsr", hex32(c.spsr));
    if (g_backtrace) json.key("backtrace").json(g_backtrace());
    json.field("note", "registers are as of the last spill before the stop: promoted registers are written back before a stop, an I/O handler, a call and a helper");
    json.end_object().end_object();
    return json.text();
}

void guest_stop(Context& c, StopReason reason, const StopDetail& given) {
    StopDetail detail = given;
    if (!detail.pc && g_pc_hint) detail.pc = g_pc_hint(c);  // a device handler's stop: the guest instruction whose access it is
    if (g_escape) {  // a check is running the code under a guard: report through stop_info() and jump back
        g_info = {reason, detail, detail.text ? detail.text : "", c.cpu};
        g_info.detail.text = nullptr;
        std::longjmp(*static_cast<std::jmp_buf*>(g_escape), 1);
    }
    // One stop wins; a second one (another thread, or a fault inside this report) ends the process at once.
    if (g_stopping.exchange(true)) std::_Exit(kStopExitCode);
    g_info = {reason, detail, detail.text ? detail.text : "", c.cpu};
    g_info.detail.text = nullptr;
    const std::string report = stop_report_json(c, reason, detail);
    std::fprintf(stderr, "%s\n", report.c_str());
    std::fflush(stderr);
    if (!g_report_file.empty()) {
        try {
            write_text(utf8_path(g_report_file), report);
        } catch (...) {
            // The report on stderr is authoritative.
        }
    }
    if (g_hook) g_hook(report);
    std::fflush(stdout);
    std::_Exit(kStopExitCode);
}

void guest_stop(Context& c, StopReason reason, u32 pc, u32 address, const char* text) {
    StopDetail d;
    d.pc = pc;
    d.address = address;
    d.text = text;
    guest_stop(c, reason, d);
}

}  // namespace ndogs
