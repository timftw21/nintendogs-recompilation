#pragma once
// The I/O register table's helpers (system/io.cpp).

#include "common/bytes.h"
#include "system/machine.h"

namespace ndogs {

// The device an I/O address belongs to ("display", "dma", "timers", "ipc", "card", "spi", "sound", ...), by the DS's fixed register map:
// the unit the frontier is ranked by. `cpu` is 0 for the ARM9, 1 for the ARM7.
const char* io_device_of(int cpu, u32 address);

// A fresh copy of the register table (what Machine::register_devices installs): the tools ask it what is implemented without a machine.
std::vector<IoReg> make_io_table();

}  // namespace ndogs
