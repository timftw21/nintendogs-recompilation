#pragma once
// The game module (DESIGN.txt section 9, KennelSetup.exe): the setup build of nintendogs.exe holds no translated code. The installer translates the player's
// verified ROM and compiles that code into nintendogs-guest.dll beside the game (src/setup/install.cpp), with the bundled clang-cl and Clang's freestanding
// headers alone (NDOGS_MODULE). The DLL imports the runtime from nintendogs.exe (the functions and data marked NDOGS_API) and hands the game its tables here.
// A developer build links the translated code in (ndogs_guest) and uses none of this.

#include "cpu/dispatch.h"

#ifndef NDOGS_MODULE
#include "common/file.h"
#endif

namespace ndogs::setup {

// Changes whenever something that crosses the boundary does: the context, the tables, or a runtime helper's meaning. The sizes catch a layout that moved.
inline constexpr u32 kModuleAbi = 1;
inline constexpr u32 kModuleShape = static_cast<u32>(sizeof(Context) << 16 | sizeof(GuestTables));

struct Module {
    u32 abi, shape;
    const GuestTables* tables;
};
using ModuleEntry = void (*)(Module*);
inline constexpr const char* kModuleEntryName = "kennel_module";
inline constexpr const wchar_t* kModuleFileName = L"nintendogs-guest.dll";

#ifndef NDOGS_MODULE
// How to replace a damaged installation: KennelSetup.exe never installs into a folder that exists, and the save is inside this one.
inline constexpr const char* kReinstallAdvice = "To reinstall the game, first copy the data\\user folder (your save and settings) somewhere safe and remove the game's folder; "
                                                "then run KennelSetup.exe and copy data\\user back.";

// Loads nintendogs-guest.dll from `directory` and returns its tables (kept for the life of the process); fails in plain words when it is missing, damaged or
// from another version of the game.
const GuestTables* load_module(const fs::path& directory);
#endif

}  // namespace ndogs::setup
