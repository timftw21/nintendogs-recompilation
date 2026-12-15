#pragma once
// The asset census: NitroFS file types by extension, directory and magic
// (inside NARC archives and LZ77 streams too), texture formats in every
// NitroSystem model and texture file, the SDAT sound archive's contents and
// the BMG message files.

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

void write_asset_census(const InstallPaths& paths, JsonWriter& summary);

}  // namespace ndogs
