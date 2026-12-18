#pragma once
// nintendogs-tool census: what the extracted game contains, written to
// knowledge/ deterministically (DESIGN.txt implementation step 1).

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

// The code census: reachable instructions of both CPUs by mnemonic and form,
// functions found and how, SWI sites, I/O registers, CP15 operations,
// jump tables, unresolved transfers and anomalies.
bool write_code_census(const InstallPaths& paths, JsonWriter& summary);

int command_census(const InstallPaths& paths, JsonWriter& result);

}  // namespace ndogs
