#include "system/fiber.h"

#include <cstdlib>
#include <stdexcept>
#include <cstdio>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <ucontext.h>
#endif

namespace ndogs {

#ifdef _WIN32

struct Fiber {
    void* handle = nullptr;
    void (*entry)(void*) = nullptr;
    void* argument = nullptr;
    bool root = false;
};

namespace {
thread_local Fiber* g_current = nullptr;
thread_local Fiber g_root;

VOID CALLBACK fiber_main(LPVOID parameter) {
    Fiber* self = static_cast<Fiber*>(parameter);
    self->entry(self->argument);
    // A fiber's entry never returns: returning would end the host thread. Say so and end the process.
    std::fprintf(stderr, "internal error: a fiber's entry function returned\n");
    std::fflush(stderr);
    std::_Exit(3);
}
}  // namespace

Fiber* fiber_init() {
    if (g_root.handle) return &g_root;
    g_root.handle = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    if (!g_root.handle) throw std::runtime_error("cannot initialise the emulation thread's root fiber");
    g_root.root = true;
    g_current = &g_root;
    return &g_root;
}

Fiber* fiber_create(size_t stack_bytes, void (*entry)(void*), void* argument) {
    Fiber* f = new Fiber;
    f->entry = entry;
    f->argument = argument;
    f->handle = CreateFiberEx(64 * 1024, stack_bytes, FIBER_FLAG_FLOAT_SWITCH, fiber_main, f);
    if (!f->handle) {
        delete f;
        return nullptr;
    }
    return f;
}

void fiber_switch(Fiber* to) {
    g_current = to;
    SwitchToFiber(to->handle);
}

Fiber* fiber_current() { return g_current; }

void fiber_destroy(Fiber* fiber) {
    if (!fiber || fiber->root) return;
    DeleteFiber(fiber->handle);
    delete fiber;
}

#else

struct Fiber {
    ucontext_t context;
    void (*entry)(void*) = nullptr;
    void* argument = nullptr;
    void* stack = nullptr;
    bool root = false;
};

namespace {
thread_local Fiber* g_current = nullptr;
thread_local Fiber g_root;

void fiber_main(unsigned lo, unsigned hi) {
    Fiber* self = reinterpret_cast<Fiber*>((static_cast<unsigned long long>(hi) << 32) | lo);
    self->entry(self->argument);
    std::fprintf(stderr, "internal error: a fiber's entry function returned\n");
    std::fflush(stderr);
    std::_Exit(3);
}
}  // namespace

Fiber* fiber_init() {
    if (g_root.root) return &g_root;
    g_root.root = true;
    g_current = &g_root;
    return &g_root;
}

Fiber* fiber_create(size_t stack_bytes, void (*entry)(void*), void* argument) {
    Fiber* f = new Fiber;
    f->entry = entry;
    f->argument = argument;
    f->stack = std::malloc(stack_bytes);
    if (!f->stack || getcontext(&f->context) != 0) {
        std::free(f->stack);
        delete f;
        return nullptr;
    }
    f->context.uc_stack.ss_sp = f->stack;
    f->context.uc_stack.ss_size = stack_bytes;
    f->context.uc_link = nullptr;
    const unsigned long long p = reinterpret_cast<unsigned long long>(f);
    makecontext(&f->context, reinterpret_cast<void (*)()>(fiber_main), 2, static_cast<unsigned>(p & 0xFFFFFFFFu), static_cast<unsigned>(p >> 32));
    return f;
}

void fiber_switch(Fiber* to) {
    Fiber* from = g_current;
    g_current = to;
    if (swapcontext(&from->context, &to->context) != 0) {
        g_current = from;
        throw std::runtime_error("cannot switch emulation fibers");
    }
}

Fiber* fiber_current() { return g_current; }

void fiber_destroy(Fiber* fiber) {
    if (!fiber || fiber->root) return;
    std::free(fiber->stack);
    delete fiber;
}

#endif

}  // namespace ndogs
