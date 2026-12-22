#include "system/firmware.h"

#include "system/bios.h"

namespace ndogs {

namespace {

void put16(std::vector<u8>& v, u32 at, u16 x) { std::memcpy(&v[at], &x, 2); }

u16 crc(u16 initial, const std::vector<u8>& v, u32 begin, u32 size) { return bios_crc16(initial, std::span(v).subspan(begin, size)); }

// One 0x100-byte user settings area (GBATEK, DS Firmware User Settings).
void write_user_settings(std::vector<u8>& f, u32 base, const OwnerProfile& p, u16 counter) {
    put16(f, base + 0x00, 5);  // version
    f[base + 0x02] = p.colour & 15;
    f[base + 0x03] = p.birth_month;
    f[base + 0x04] = p.birth_day;
    const size_t nick = std::min<size_t>(p.nickname.size(), 10);
    for (size_t i = 0; i < nick; ++i) put16(f, base + 0x06 + 2 * static_cast<u32>(i), static_cast<u16>(p.nickname[i]));
    put16(f, base + 0x1A, static_cast<u16>(nick));
    const size_t msg = std::min<size_t>(p.message.size(), 26);
    for (size_t i = 0; i < msg; ++i) put16(f, base + 0x1C + 2 * static_cast<u32>(i), static_cast<u16>(p.message[i]));
    put16(f, base + 0x50, static_cast<u16>(msg));
    // Touch screen calibration: ADC x, y and screen x, y of the two points.
    put16(f, base + 0x58, kTouchCalibration.adc_x1);
    put16(f, base + 0x5A, kTouchCalibration.adc_y1);
    f[base + 0x5C] = kTouchCalibration.screen_x1;
    f[base + 0x5D] = kTouchCalibration.screen_y1;
    put16(f, base + 0x5E, kTouchCalibration.adc_x2);
    put16(f, base + 0x60, kTouchCalibration.adc_y2);
    f[base + 0x62] = kTouchCalibration.screen_x2;
    f[base + 0x63] = kTouchCalibration.screen_y2;
    put16(f, base + 0x64, p.language & 7);  // language, with every flag clear
    f[base + 0x66] = 0;                     // year 2000 (the RTC supplies the date)
    // The seconds by which the owner has moved the clock, all changes together (GBATEK). The game reads all 8 bytes (0x02080d64), keeps them with every time it stores and takes what they have grown
    // by since then out of the time that has passed (0x020cd01c), so that a clock moved forward does not age the dogs. The upper four are FFh on a DS whose clock was never moved, and in every
    // save so far: the number counts from there, and a clock moved back borrows from them.
    const u64 moved = 0xFFFFFFFF'00000000 + static_cast<u64>(p.rtc_offset_seconds);
    std::memcpy(&f[base + 0x68], &moved, 8);
    put16(f, base + 0x70, counter);
    put16(f, base + 0x72, crc(0xFFFF, f, base, 0x70));
    // The extended data: the supported-language mask and the extended language, CRC at 0xFE.
    put16(f, base + 0x74, 0);
    f[base + 0x75] = static_cast<u8>(p.language);
    put16(f, base + 0x76, 0x3F);  // Japanese .. Spanish
    put16(f, base + 0xFE, crc(0xFFFF, f, base + 0x74, 0x8A));
}

}  // namespace

Firmware synthesise_firmware(const OwnerProfile& p) {
    Firmware fw;
    fw.image.assign(kFirmwareSize, 0xFF);
    std::vector<u8>& f = fw.image;
    // Header (GBATEK, DS Firmware Header): the boot and GUI code are not part of the machine, so their offsets are zero and their CRCs are those of no data.
    std::memset(f.data(), 0, 0x200);
    put16(f, 0x04, 0xFFFF);  // CRC-16 of the GUI and WiFi code: none
    put16(f, 0x06, 0xFFFF);  // CRC-16 of the boot code: none
    f[0x08] = 'M', f[0x09] = 'A', f[0x0A] = 'C', f[0x0B] = 'p';  // "MAC" and a version byte
    put16(f, 0x14, static_cast<u16>((kFirmwareSize / 0x20000) << 12));  // shifts 0, chip size in 128 KiB units
    f[0x1D] = 0xFF;                                                       // console type: DS
    put16(f, 0x20, kUserSettingsOffset[0] / 8);
    put16(f, 0x26, 0xFFFF);  // CRC-16 of the data block: none
    // Wireless calibration (GBATEK, DS Firmware Wifi Calibration Data): a Type 2 RF chip description with every register value zero, a MAC address
    // in the DS range, channels 1-13 enabled.
    f[0x2F] = 6;  // version
    put16(f, 0x2C, 0x138);
    const u8 mac[6] = {0x00, 0x16, 0x56, 0x00, 0x00, 0x01};
    std::memcpy(&f[0x36], mac, 6);
    put16(f, 0x3C, 0x3FFE);
    put16(f, 0x3E, 0xFFFF);
    f[0x40] = 2, f[0x41] = 0x18, f[0x42] = 0x0C, f[0x43] = 1;
    put16(f, 0x2A, crc(0, f, 0x2C, 0x138));
    // Two copies of the user settings: the second is the newer (GBATEK: count1 == (count0 + 1) & 0x7F).
    std::memset(&f[kUserSettingsOffset[0]], 0xFF, 0x200);
    write_user_settings(f, kUserSettingsOffset[0], p, 0);
    write_user_settings(f, kUserSettingsOffset[1], p, 1);
    std::memcpy(fw.ram_copy.data(), &f[kUserSettingsOffset[1]], 0x70);
    return fw;
}

std::string check_firmware(const Firmware& fw) {
    const std::vector<u8>& f = fw.image;
    if (f.size() != kFirmwareSize) return "the image is not 256 KiB";
    auto get16 = [&](u32 at) { u16 v; std::memcpy(&v, &f[at], 2); return v; };
    if (get16(0x2A) != crc(0, f, 0x2C, get16(0x2C))) return "the wireless calibration CRC-16 is wrong";
    for (int copy = 0; copy < 2; ++copy) {
        const u32 b = kUserSettingsOffset[copy];
        if (get16(b + 0x72) != crc(0xFFFF, f, b, 0x70)) return std::format("user settings copy {}: the CRC-16 of bytes 0..0x6F is wrong", copy);
        if (get16(b + 0xFE) != crc(0xFFFF, f, b + 0x74, 0x8A)) return std::format("user settings copy {}: the CRC-16 of the extended data is wrong", copy);
        if (get16(b + 0) != 5) return std::format("user settings copy {}: the version is not 5", copy);
    }
    if (((get16(kUserSettingsOffset[0] + 0x70) + 1) & 0x7F) != get16(kUserSettingsOffset[1] + 0x70)) return "the update counters do not make the second copy the newer";
    if (std::memcmp(fw.ram_copy.data(), &f[kUserSettingsOffset[1]], 0x70) != 0) return "the RAM copy is not the newer settings";
    return {};
}

}  // namespace ndogs
