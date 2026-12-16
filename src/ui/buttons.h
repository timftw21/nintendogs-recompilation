#pragma once
// The DS's buttons as the hardware reports them (GBATEK, DS Keypad Input): KEYINPUT bits 0-9 (A, B, Select, Start, Right, Left, Up, Down, R, L) and EXTKEYINPUT bits 0-1 (X, Y), a
// bit low while the button is down. Pure; the keyboard and gamepad mappings (src/ui/input_devices.cpp) produce a mask of pressed buttons and these functions turn it into register bits.

#include <string_view>

#include "common/bytes.h"

namespace ndogs {

enum class DsButton : u8 { A, B, Select, Start, Right, Left, Up, Down, R, L, X, Y, Count };

constexpr u16 button_bit(DsButton b) { return static_cast<u16>(1u << static_cast<u8>(b)); }

constexpr const char* button_name(DsButton b) {
    constexpr const char* kNames[] = {"A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y"};
    return kNames[static_cast<u8>(b)];
}

// `pressed`: bit i set while DsButton i is held.
constexpr u16 keyinput_from(u16 pressed) { return static_cast<u16>(~pressed & 0x03FF); }
constexpr u8 extkeyin_from(u16 pressed) { return static_cast<u8>(~(pressed >> 10) & 0x03); }

// Opposite directions on the D-pad never both reach the game (the hardware cannot): when both are down, neither is.
constexpr u16 cancel_opposites(u16 pressed) {
    if ((pressed & button_bit(DsButton::Left)) && (pressed & button_bit(DsButton::Right))) pressed &= static_cast<u16>(~(button_bit(DsButton::Left) | button_bit(DsButton::Right)));
    if ((pressed & button_bit(DsButton::Up)) && (pressed & button_bit(DsButton::Down))) pressed &= static_cast<u16>(~(button_bit(DsButton::Up) | button_bit(DsButton::Down)));
    return pressed;
}

}  // namespace ndogs
