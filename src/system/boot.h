#pragma once
// Process start (DESIGN.txt section 3): the machine as the firmware leaves it when it hands a DS-mode game over, and the checks that the
// translated start-up code and the overlay loader put the bytes the extraction expects into RAM.

#include <memory>

#include "install/install.h"
#include "recompiler/images.h"
#include "system/firmware.h"
#include "system/machine.h"

namespace ndogs {

struct BootData {
    VerifiedRom rom;
    ImageSet images;
    Firmware firmware;
};

// Verifies the ROM, loads the extracted images, builds the machine, writes both binaries and the shared area into main RAM, sets both CPUs'
// registers and creates their fibers. The machine is installed (machine()) and stays valid while `data` lives.
std::unique_ptr<Machine> boot_machine(const InstallPaths& paths, const MachineOptions& options, BootData& data);

// The end of a CPU's start-up code (a binding, bindings.tsv): RAM equals the extracted images, byte for byte, excluding BSS.
void check_startup_images(Machine& m, Context& c);
// The overlay loader after it decompressed overlay `overlay` at `address` (`size` bytes): the region equals the extracted overlay.
void check_overlay_image(Machine& m, Context& c, u32 overlay, u32 address, u32 size, u32 site);

}  // namespace ndogs
