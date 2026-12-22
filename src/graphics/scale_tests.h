#pragma once
// Tests of the internal resolution enhancement (DESIGN.txt section 12) on the GPU, at 2x, 3x and 4x: the finer screens the composer hands to the presenter. `gx --check` runs them.

#include "common/selftest.h"

namespace ndogs {

void internal_resolution_tests(bool validation, const CheckFn& check);

}  // namespace ndogs
