#include "cpu/cpu_guard.h"

#include <atomic>
#include <chrono>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "cpu/cpu_checks.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace ndogs {

namespace {

thread_local std::jmp_buf g_jump;

struct Fault {
    u32 code = 0;
    u64 address = 0;
};

// Runs the function with the stop escape set. `stopped` tells which way it ended.
u32 escapable(GuestFn fn, Context* c, bool* stopped) {
    stop_set_escape(&g_jump);
    if (setjmp(g_jump) == 0) {
        const u32 r = fn(*c);
        stop_set_escape(nullptr);
        *stopped = false;
        return r;
    }
    stop_set_escape(nullptr);
    *stopped = true;
    return 0;
}

#ifdef _WIN32
int capture(EXCEPTION_POINTERS* p, Fault* f) {
    f->code = p->ExceptionRecord->ExceptionCode;
    f->address = p->ExceptionRecord->NumberParameters >= 2 ? p->ExceptionRecord->ExceptionInformation[1] : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}

bool seh_call(GuestFn fn, Context* c, u32* ret, bool* stopped, Fault* f) {
    __try {
        *ret = escapable(fn, c, stopped);
        return true;
    } __except (capture(GetExceptionInformation(), f)) {
        return false;
    }
}
#else
bool seh_call(GuestFn fn, Context* c, u32* ret, bool* stopped, Fault*) {
    *ret = escapable(fn, c, stopped);
    return true;
}
#endif

std::atomic<u64> g_tick{0};

u64 now_ms() { return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }

}  // namespace

GuardOutcome guarded_call(GuestFn fn, Context& c) {
    GuardOutcome out;
    u32 ret = 0;
    bool stopped = false;
    Fault fault;
    const bool ok = seh_call(fn, &c, &ret, &stopped, &fault);
    stop_set_escape(nullptr);
    if (!ok) {
        out.kind = GuardOutcome::Kind::faulted;
        out.fault_code = fault.code;
        out.fault_address = fault.address;
    } else if (stopped) {
        out.kind = GuardOutcome::Kind::stopped;
        out.reason = stop_info().reason;
        // A stop that jumped out of a nested call leaves the process-wide one-stop guard as the stop code found it.
    } else {
        out.returned = ret;
    }
    return out;
}

std::jthread watchdog_start(double seconds, const fs::path& report) {
    g_tick = now_ms();
    return std::jthread([seconds, report](std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            // A tick sampled after the clock could make an unsigned elapsed time wrap.
            const u64 last = g_tick.load();
            if (!stop.stop_requested() && now_ms() - last > static_cast<u64>(seconds * 1000)) {
                JsonWriter json;
                json.begin_object().field("command", "cpu").field("ok", false).field("error", "CPU check timed out")
                    .field("progress", check_progress()).field("timeout_seconds", seconds).end_object();
                std::fputs(json.text().c_str(), stdout);
                std::fflush(stdout);
                try {
                    write_text(report, json.text());
                } catch (const std::exception&) {
                    // The console still has the report.
                }
                std::_Exit(1);
            }
        }
    });
}

void watchdog_tick() { g_tick = now_ms(); }

}  // namespace ndogs
