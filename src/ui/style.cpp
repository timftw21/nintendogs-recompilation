// The shared look (ui/style.h).

#include "ui/style.h"

#include <imgui_internal.h>   // ShadeVertsLinearColorGradientKeepAlpha: the paw's gradient

#include <cmath>

namespace ndogs::style {

void apply(float scale) {
    ImGui::StyleColorsLight();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10.0f, s.ChildRounding = 8.0f, s.FrameRounding = 6.0f, s.PopupRounding = 8.0f, s.GrabRounding = 6.0f, s.TabRounding = 6.0f, s.ScrollbarRounding = 8.0f;
    s.WindowPadding = ImVec2(16, 14), s.FramePadding = ImVec2(10, 6), s.ItemSpacing = ImVec2(10, 8), s.ItemInnerSpacing = ImVec2(8, 6);
    s.ScrollbarSize = 12.0f, s.GrabMinSize = 12.0f;
    s.WindowBorderSize = 2.0f, s.ChildBorderSize = 0.0f, s.PopupBorderSize = 1.0f, s.FrameBorderSize = 1.0f;
    s.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    s.SeparatorTextBorderSize = 1.0f, s.SeparatorTextPadding = ImVec2(0, 4);
    ImVec4* c = s.Colors;
    const ImVec4 white(1, 1, 1, 1), button = rgb(0xf3, 0xe7, 0xcf), gold_soft = rgb(0xfb, 0xba, 0x18, 0.40f), orange_dark = rgb(0xc9, 0x54, 0x1a);
    c[ImGuiCol_Text] = kBrown;
    c[ImGuiCol_TextDisabled] = rgb(0x8a, 0x76, 0x58);
    c[ImGuiCol_WindowBg] = kCream;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = rgb(0xff, 0xfd, 0xf7, 0.99f);
    c[ImGuiCol_Border] = kBeige;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = white;
    c[ImGuiCol_FrameBgHovered] = rgb(0xff, 0xf3, 0xdf);
    c[ImGuiCol_FrameBgActive] = rgb(0xfd, 0xe7, 0xc0);
    c[ImGuiCol_TitleBg] = kBeige;
    c[ImGuiCol_TitleBgActive] = kBeige;
    c[ImGuiCol_TitleBgCollapsed] = kBeige;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = kBeige;
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(0xb0, 0x9d, 0x7a);
    c[ImGuiCol_ScrollbarGrabActive] = kOrange;
    c[ImGuiCol_CheckMark] = kGreen;
    c[ImGuiCol_SliderGrab] = kOrange;
    c[ImGuiCol_SliderGrabActive] = orange_dark;
    c[ImGuiCol_Button] = button;
    c[ImGuiCol_ButtonHovered] = rgb(0xfb, 0xd5, 0x8a);
    c[ImGuiCol_ButtonActive] = kGold;
    c[ImGuiCol_Header] = rgb(0xc3, 0xb2, 0x92, 0.60f);
    c[ImGuiCol_HeaderHovered] = gold_soft;
    c[ImGuiCol_HeaderActive] = rgb(0xfb, 0xba, 0x18, 0.65f);
    c[ImGuiCol_Separator] = rgb(0xc3, 0xb2, 0x92, 0.70f);
    c[ImGuiCol_SeparatorHovered] = rgb(0xeb, 0x69, 0x20, 0.50f);
    c[ImGuiCol_SeparatorActive] = kOrange;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_Tab] = button;
    c[ImGuiCol_TabHovered] = gold_soft;
    c[ImGuiCol_TabSelected] = white;
    c[ImGuiCol_TabSelectedOverline] = kOrange;
    c[ImGuiCol_TableHeaderBg] = kPanel;
    c[ImGuiCol_TableRowBgAlt] = rgb(0x49, 0x38, 0x20, 0.035f);
    c[ImGuiCol_TableBorderLight] = rgb(0xc3, 0xb2, 0x92, 0.45f);
    c[ImGuiCol_TableBorderStrong] = kBeige;
    c[ImGuiCol_PlotHistogram] = kGreen;
    c[ImGuiCol_TextSelectedBg] = gold_soft;
    c[ImGuiCol_NavCursor] = kOrange;
    c[ImGuiCol_ModalWindowDimBg] = rgb(0x49, 0x38, 0x20, 0.35f);
    s.ScaleAllSizes(scale);
}

void help(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// A heading inside a page.
void section(const char* title) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::SeparatorText(title);
    ImGui::PopStyleColor();
}

// The project's icon (resources/nintendogs.svg): an orange paw, drawn from the same shapes in a size x size square at `at`.
void draw_paw(ImDrawList* dl, ImVec2 at, float size) {
    const float k = size / 256.0f;
    const auto p = [&](float x, float y) { return ImVec2(at.x + x * k, at.y + y * k); };
    const int first = dl->VtxBuffer.Size;
    const ImU32 col = IM_COL32_WHITE;
    // The main pad: every point within 41 of the triangle A B C (clockwise on screen), traced as three corner arcs joined by the offset edges.
    const ImVec2 tri[3] = {{128, 147}, {180, 204}, {76, 204}};
    constexpr float r = 41.0f;
    for (int i = 0; i < 3; ++i) {
        const ImVec2 prev = tri[(i + 2) % 3], v = tri[i], next = tri[(i + 1) % 3];
        float a_in = std::atan2(-(v.x - prev.x), v.y - prev.y), a_out = std::atan2(-(next.x - v.x), next.y - v.y);   // the edges' outward normals (dy, -dx)
        if (a_out < a_in) a_out += 2.0f * IM_PI;
        dl->PathArcTo(p(v.x, v.y), r * k, a_in, a_out);
    }
    dl->PathFillConvex(col);
    constexpr struct { float x, y, deg; } toes[4] = {{38, 96, -30}, {93, 49, -10}, {163, 49, 10}, {218, 96, 30}};
    for (const auto& t : toes) dl->AddEllipseFilled(p(t.x, t.y), ImVec2(29 * k, 38 * k), col, t.deg * IM_PI / 180.0f);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, first, dl->VtxBuffer.Size, p(0, 11), p(0, 245), IM_COL32(0xf7, 0x91, 0x3a, 255), IM_COL32(0xdf, 0x5a, 0x18, 255));
}

void title_band(const char* text, float scale) {
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
    const ImVec2 at = ImGui::GetCursorScreenPos(), pad(10 * scale, 4 * scale);
    const float height = ImGui::GetTextLineHeight() + pad.y * 2, width = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilledMultiColor(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(kGreenLight), ImGui::GetColorU32(rgb(0xe3, 0xf3, 0xd3, 0.0f)),
                                ImGui::GetColorU32(rgb(0xe3, 0xf3, 0xd3, 0.0f)), ImGui::GetColorU32(kGreenLight));
    dl->AddLine(ImVec2(at.x, at.y + height), ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(rgb(0x59, 0xba, 0x41, 0.6f)), scale);
    ImGui::SetCursorScreenPos(ImVec2(at.x + pad.x, at.y + pad.y));
    ImGui::TextColored(kGreenDark, "%s", text);
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + height + style.ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    ImGui::PopFont();
}

bool primary_button(const char* label, const ImVec2& size) {
    ImGui::PushStyleColor(ImGuiCol_Button, kOrange);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0xf5, 0x84, 0x3c));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0xc9, 0x54, 0x1a));
    ImGui::PushStyleColor(ImGuiCol_Border, rgb(0xc9, 0x54, 0x1a));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    const bool pressed = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return pressed;
}

}  // namespace ndogs::style
