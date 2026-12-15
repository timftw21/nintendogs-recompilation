#pragma once
// Host process facts for the limits and the reports (DESIGN.txt section 8): private memory against the 1 GiB limit, and the peak.

#include "common/bytes.h"

namespace ndogs {

u64 host_private_bytes();  // memory the process has committed (Windows: private bytes; POSIX: resident set)
u64 host_peak_bytes();     // the peak of the same

}  // namespace ndogs
