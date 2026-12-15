#pragma once
// Host fibers (DESIGN.txt sections 2 and 3). Translated code keeps its guest call stacks on the host stack, so a guest thread, and each CPU
// of the machine, runs on a host fiber of its own; switching is one call. All fibers belong to the one host thread that called
// fiber_init, and exactly one of them runs at a time.
//
// Windows uses the Win32 fiber API (a thread becomes a fiber, fibers are created with a stack reserve). POSIX uses ucontext.

#include <cstddef>

namespace ndogs {

struct Fiber;

// Turns the calling thread into the root fiber (once). Returns it.
Fiber* fiber_init();
// A new fiber that starts `entry(argument)` on its first switch. `entry` must never return: it ends by switching to another fiber.
Fiber* fiber_create(size_t stack_bytes, void (*entry)(void*), void* argument);
// Switches from the running fiber to `to`; returns when something switches back.
void fiber_switch(Fiber* to);
Fiber* fiber_current();
// Frees a fiber that is not running and will never be resumed.
void fiber_destroy(Fiber* fiber);

}  // namespace ndogs
