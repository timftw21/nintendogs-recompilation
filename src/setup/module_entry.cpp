// Compiled only into the game module (nintendogs-guest.dll) by the installer, together with the translation of the player's verified ROM (src/setup/install.cpp).
// No C runtime, no global constructors and no imports but the game's own (setup/module.h).
#include "setup/module.h"

extern "C" int _fltused = 0;   // the compiler's marker that floating point is used; the C runtime that usually defines it is not linked

extern "C" __declspec(dllexport) void kennel_module(ndogs::setup::Module* out) {
    *out = {ndogs::setup::kModuleAbi, ndogs::setup::kModuleShape, &ndogs::guest_tables()};
}
