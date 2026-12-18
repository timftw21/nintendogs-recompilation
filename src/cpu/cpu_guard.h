#pragma once
// Running generated code under the CPU checks: a stop (guest_stop) and a host fault (an access outside the committed memory)
// come back as results instead of ending the process, and a watchdog ends a run that hangs with a report of what it was doing.

#include <thread>

#include "common/file.h"
#include "cpu/context.h"
#include "cpu/stop.h"

namespace ndogs {

struct GuardOutcome {
    enum class Kind { returned, stopped, faulted } kind = Kind::returned;
    u32 returned = 0;           // the address the function returned to
    StopReason reason{};        // stopped: why (stop_info() has the rest)
    u32 fault_code = 0;         // faulted: the host exception code
    u64 fault_address = 0;      // faulted: the address of an access violation
};

// Calls `fn` on `c`. The context is whatever the function left in it.
GuardOutcome guarded_call(GuestFn fn, Context& c);

// The command owns the thread. Destruction cancels and joins it even on an error exit.
[[nodiscard]] std::jthread watchdog_start(double seconds, const fs::path& report);
void watchdog_tick();

}  // namespace ndogs
