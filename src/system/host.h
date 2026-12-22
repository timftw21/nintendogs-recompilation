#pragma once
// Host process facts: private memory against the 1 GiB limit and the peak, for the limits and the reports (DESIGN.txt section 8); where the program is, and starting it again.

#include <filesystem>

#include "common/bytes.h"

namespace ndogs {

u64 host_private_bytes();  // memory the process has committed (Windows: private bytes; POSIX: resident set)
u64 host_peak_bytes();     // the peak of the same

std::filesystem::path program_path();   // the running executable, whatever it was started as
// The install the game runs on: the nearest folder with knowledge/ from the program's own folder up (an installed game's is its own, a developer's build is two below the repository). The
// folder the player happened to start it in counts only when there is none: the sibling projects have a knowledge/ and a data/user of their own.
std::filesystem::path install_root(const std::filesystem::path& program_folder, const std::filesystem::path& started_in);
// Starts this program again with the same arguments in `folder`, where the relative names among them start from. 0, or the Windows error.
u32 start_program_again(const std::filesystem::path& folder, bool without_console);

}  // namespace ndogs
