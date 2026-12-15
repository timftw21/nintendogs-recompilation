#pragma once
// The one supported build: Nintendogs (the "Best Friends" USA cartridge).

#include "common/bytes.h"

namespace ndogs {

inline constexpr std::string_view kGameName = "Nintendogs: Best Friends (USA)";
inline constexpr std::string_view kGameFolder = "Nintendogs - Best Friends";
inline constexpr std::string_view kGameCode = "AD5E";
inline constexpr std::string_view kGameTitle = "NINTENDOGS";
inline constexpr u8 kRomVersion = 0;

inline constexpr u64 kRomSize = 33'554'432;   // 256 Mbit, as dumped
inline constexpr u64 kUsedSize = 0x1BDEC00;   // the header's used-ROM size; the rest is 0xFF
inline constexpr std::string_view kRomSha256 = "64daa8c4d46bab9e87b7bb163807282763fcaecab1b09e4daf935cf6edf941dc";
inline constexpr std::string_view kUsedSha256 = "4c2cc863b364c3d4b36d8fbd139766a9d62df38c6c14729fcd319b3b3514e1e4";
inline constexpr u32 kRomCrc32 = 0x3fc11d45;

}  // namespace ndogs
