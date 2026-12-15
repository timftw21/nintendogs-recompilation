#include "common/crc.h"

namespace ndogs {

namespace {

template <class T, T Polynomial>
constexpr std::array<T, 256> reflected_table() {
    std::array<T, 256> table{};
    for (u32 i = 0; i < 256; ++i) {
        T value = static_cast<T>(i);
        for (int bit = 0; bit < 8; ++bit) value = static_cast<T>((value & 1) ? (value >> 1) ^ Polynomial : value >> 1);
        table[i] = value;
    }
    return table;
}

constexpr auto kCrc16 = reflected_table<u16, 0xA001>();
constexpr auto kCrc32 = reflected_table<u32, 0xEDB88320u>();

}  // namespace

u16 crc16(std::span<const u8> data, u16 initial) {
    u16 crc = initial;
    for (const u8 byte : data) crc = static_cast<u16>((crc >> 8) ^ kCrc16[(crc ^ byte) & 0xFF]);
    return crc;
}

u32 crc32(std::span<const u8> data) {
    u32 crc = 0xFFFFFFFFu;
    for (const u8 byte : data) crc = (crc >> 8) ^ kCrc32[(crc ^ byte) & 0xFF];
    return ~crc;
}

}  // namespace ndogs
