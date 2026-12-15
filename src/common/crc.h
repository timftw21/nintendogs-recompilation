#pragma once
// CRC-16 as the DS uses it (polynomial 0xA001 reflected, initial value 0xFFFF:
// the header, logo and secure-area checks, the firmware's user settings) and
// CRC-32 (IEEE 802.3), the common catalogue checksum for ROM dumps.

#include "common/bytes.h"

namespace ndogs {

u16 crc16(std::span<const u8> data, u16 initial = 0xFFFF);
u32 crc32(std::span<const u8> data);

}  // namespace ndogs
