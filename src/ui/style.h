#pragma once
// The look the settings overlay (ui/overlay.h) and the installer (src/setup/installer_window.cpp) share: the colours of Nintendogs' own menus, the project's
// paw, the green title band and the orange button. Pure Dear ImGui.

#include <imgui.h>

namespace ndogs::style {

// The palette, taken from the game's own menus: cream pages, pink-beige panels, beige title bars, brown text, the orange of the back button, the gold of the
// home menu's ring and the green of its header.
constexpr ImVec4 rgb(int r, int g, int b, float a = 1.0f) { return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a); }
constexpr ImVec4 kCream = rgb(0xfb, 0xf8, 0xf0), kPanel = rgb(0xf3, 0xdb, 0xcb), kBeige = rgb(0xc3, 0xb2, 0x92), kBrown = rgb(0x49, 0x38, 0x20);
constexpr ImVec4 kOrange = rgb(0xeb, 0x69, 0x20), kGold = rgb(0xfb, 0xba, 0x18), kGreen = rgb(0x59, 0xba, 0x41), kGreenLight = rgb(0xe3, 0xf3, 0xd3), kGreenDark = rgb(0x3a, 0x8a, 0x26);
constexpr ImVec4 kWarning = rgb(0xb5, 0x65, 0x0d), kError = rgb(0xc0, 0x3a, 0x22), kSuccess = kGreenDark;

// ImGui's colours and sizes for the palette, at the display's content scale.
void apply(float scale);
// A short (?) after the last item whose tooltip says more.
void help(const char* text);
// A heading inside a page.
void section(const char* title);
// The project's icon (resources/nintendogs.svg): an orange paw, drawn from the same shapes in a size x size square at `at`.
void draw_paw(ImDrawList* dl, ImVec2 at, float size);
// A page's title on a green band across the available width, as the game heads its home menu.
void title_band(const char* text, float scale);
// The orange button of the one action a page is for (Close, Install, Play).
bool primary_button(const char* label, const ImVec2& size = ImVec2(0, 0));

}  // namespace ndogs::style
