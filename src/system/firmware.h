#pragma once
// The synthesised firmware (DESIGN.txt section 3): the DS's firmware flash is never dumped. The header with its wireless calibration block and
// the two copies of the user settings are written from the player's profile with valid CRC-16s, and the machine's SPI firmware device (step 3,
// phase 2) serves them. The first 0x70 bytes of the newer user settings are also what the firmware leaves in main RAM at 0x027FFC80.
//
// Layout (GBATEK, DS Firmware Header, Wifi Calibration Data, User Settings): a 256 KiB flash; header at 0x000 (0x200 bytes); the two user
// settings copies at 0x3FE00 and 0x3FF00 (0x100 bytes each). CRC-16 is the polynomial 0xA001 version used everywhere in the DS, with the initial value
// 0xFFFF except in the wireless calibration block, which starts from 0 (GBATEK).

#include <array>

#include "common/bytes.h"

namespace ndogs {

struct OwnerProfile {
    std::u16string nickname = u"Player";   // up to 10 characters
    std::u16string message = u"";           // up to 26 characters
    u8 colour = 0;                           // favourite colour 0..15
    u8 birth_month = 1, birth_day = 1;       // 1..12, 1..31
    u8 language = 1;                         // 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish
    s64 rtc_offset_seconds = 0;              // how far the owner has moved the clock (write_user_settings)
};

// The touch screen calibration the synthesised firmware carries: two points, each an ADC reading and the screen pixel it stands for. The ADC
// scale is exactly 16 readings a pixel, so the game's own conversion gives every pixel from every one of its 16 readings (touch --sweep, later).
struct TouchCalibration {
    u16 adc_x1, adc_y1, adc_x2, adc_y2;
    u8 screen_x1, screen_y1, screen_x2, screen_y2;
};
inline constexpr TouchCalibration kTouchCalibration = {512, 512, 3584, 2560, 32, 32, 224, 160};

inline constexpr u32 kFirmwareSize = 0x40000;
inline constexpr u32 kUserSettingsOffset[2] = {0x3FE00, 0x3FF00};

struct Firmware {
    std::vector<u8> image;             // kFirmwareSize bytes
    std::array<u8, 0x70> ram_copy{};   // what the firmware leaves at 0x027FFC80
};

Firmware synthesise_firmware(const OwnerProfile& profile);

// Checks every CRC-16 of the image and the structure around them; returns an empty string, or what is wrong.
std::string check_firmware(const Firmware& firmware);

}  // namespace ndogs
