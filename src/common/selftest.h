#pragma once
// The reporting hook of the self tests that live next to the code they check.

#include <functional>

#include "common/bytes.h"

namespace ndogs {

using CheckFn = std::function<void(std::string_view name, bool ok)>;

void cpu_selftests(const CheckFn& check);       // src/cpu/selftest.cpp: the helpers, address spaces, modes, CP15 and dispatch
void recompiler_selftests(const CheckFn& check);  // src/recompiler/ops_selftest.cpp: the operand decoder
void system_selftests(const CheckFn& check);
void video_selftests(const CheckFn& check);        // src/video/video_tests.cpp: the 2D front end and the CPU reference against known answers
void spu_selftests(const CheckFn& check);          // src/audio/spu_selftest.cpp: the sound hardware against GBATEK's formulas
void ui_selftests(const CheckFn& check);           // src/ui/ui_selftest.cpp: layouts, the stylus, the pacer, live input and the save writer
void setup_selftests(const CheckFn& check);        // src/setup/setup_selftest.cpp: the installer's names, paths, folders and last rename
void device_selftests(const CheckFn& check);       // src/system/device_selftest.cpp: every device against known answers      // src/system/system_selftest.cpp: memory views, firmware, BIOS routines, interrupts, threads

}  // namespace ndogs
