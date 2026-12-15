#pragma once
// The reporting hook of the self tests that live next to the code they check.

#include <functional>

#include "common/bytes.h"

namespace ndogs {

using CheckFn = std::function<void(std::string_view name, bool ok)>;

void cpu_selftests(const CheckFn& check);       // src/cpu/selftest.cpp: the helpers, address spaces, modes, CP15 and dispatch
void recompiler_selftests(const CheckFn& check);  // src/recompiler/ops_selftest.cpp: the operand decoder
void system_selftests(const CheckFn& check);
void device_selftests(const CheckFn& check);       // src/system/device_selftest.cpp: every device against known answers      // src/system/system_selftest.cpp: memory views, firmware, BIOS routines, interrupts, threads

}  // namespace ndogs
