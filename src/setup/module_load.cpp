// The game's side of the game module (setup/module.h): the setup build of nintendogs.exe loads nintendogs-guest.dll at start.
#include "setup/module.h"

#include <windows.h>

namespace ndogs::setup {

const GuestTables* load_module(const fs::path& directory) {
    // The module's only imports are this executable's exports and nothing on the PATH may stand in for them.
    HMODULE dll = LoadLibraryExW((directory / kModuleFileName).c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) fail("the game module {} could not be loaded (Windows error {}). Run KennelSetup.exe again to reinstall the game.", display(directory / kModuleFileName), GetLastError());
    const auto entry = reinterpret_cast<ModuleEntry>(GetProcAddress(dll, kModuleEntryName));
    Module module{};
    if (entry) entry(&module);
    if (!module.tables) fail("the game module {} is incomplete. Run KennelSetup.exe again to reinstall the game.", display(directory / kModuleFileName));
    if (module.abi != kModuleAbi || module.shape != kModuleShape)
        fail("the game module {} was built for another version of nintendogs.exe. Run KennelSetup.exe again to reinstall the game.", display(directory / kModuleFileName));
    return module.tables;   // the DLL stays loaded for the life of the process
}

}  // namespace ndogs::setup
