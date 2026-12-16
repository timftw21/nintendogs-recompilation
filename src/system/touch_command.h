#pragma once
// nintendogs-tool touch --sweep: the stylus's pixel mapping proved through the game's own code (DESIGN.txt section 14).

#include "common/json.h"
#include "install/install.h"

namespace ndogs {

// Boots the machine headless until the game has configured its touch panel, then for every pixel (and sub-pixel positions inside it) puts the stylus there, reads the controller through
// the SPI as the ARM7's SDK does, and converts the readings with the game's own translated TP_GetCalibratedPoint (ARM9 0x0200116c): the pixel must come out.
// Returns 0 when every pixel round-trips.
int command_touch_sweep(const InstallPaths& paths, JsonWriter& result);

}  // namespace ndogs
