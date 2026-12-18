// The settings overlay (overlay.h).

#include "ui/overlay.h"

#include "common/local_time.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>

namespace ndogs {

namespace {

constexpr const char* kPageNames[SettingsOverlay::kPages] = {"Display", "Touch", "Microphone", "Audio", "Controls", "Profile", "Saves", "Enhancements", "Advanced"};
// The palette (apply_overlay_style), taken from the game's own menus: cream pages, pink-beige panels, beige title bars, brown text, the orange of the back
// button, the gold of the home menu's ring and the green of its header.
constexpr ImVec4 rgb(int r, int g, int b, float a = 1.0f) { return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, a); }
constexpr ImVec4 kCream = rgb(0xfb, 0xf8, 0xf0), kPanel = rgb(0xf3, 0xdb, 0xcb), kBeige = rgb(0xc3, 0xb2, 0x92), kBrown = rgb(0x49, 0x38, 0x20);
constexpr ImVec4 kOrange = rgb(0xeb, 0x69, 0x20), kGold = rgb(0xfb, 0xba, 0x18), kGreen = rgb(0x59, 0xba, 0x41), kGreenLight = rgb(0xe3, 0xf3, 0xd3), kGreenDark = rgb(0x3a, 0x8a, 0x26);
constexpr ImVec4 kWarning = rgb(0xb5, 0x65, 0x0d), kError = rgb(0xc0, 0x3a, 0x22), kSuccess = kGreenDark;
constexpr DsButton kButtonOrder[] = {DsButton::A, DsButton::B, DsButton::X, DsButton::Y, DsButton::L, DsButton::R, DsButton::Start, DsButton::Select, DsButton::Up, DsButton::Down, DsButton::Left, DsButton::Right};
constexpr const char* kMonths[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
constexpr int kMonthDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

// A combo over a list of labels; true when the choice changed.
bool combo(const char* label, int& index, const std::vector<std::string>& items) {
    bool changed = false;
    const char* preview = index >= 0 && index < static_cast<int>(items.size()) ? items[static_cast<size_t>(index)].c_str() : "";
    if (ImGui::BeginCombo(label, preview)) {
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            const bool selected = i == index;
            if (ImGui::Selectable(items[static_cast<size_t>(i)].c_str(), selected)) index = i, changed = true;
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// A device choice: "" is the default device, else the name (kept even when the device is absent now).
bool device_combo(const char* label, std::string& device, const std::vector<std::string>& devices, const char* default_label) {
    std::vector<std::string> items{default_label};
    int index = 0;
    for (const std::string& d : devices) {
        if (d == device) index = static_cast<int>(items.size());
        items.push_back(d);
    }
    if (!device.empty() && index == 0) {
        index = static_cast<int>(items.size());
        items.push_back(device + " (not connected)");
    }
    if (!combo(label, index, items)) return false;
    const std::string chosen = index == 0 ? std::string() : items[static_cast<size_t>(index)];
    if (chosen.ends_with(" (not connected)")) return false;
    device = chosen;
    return true;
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

// A gamepad binding as the player reads it: SDL's names ("b", "dpup") as positions and the usual printed symbols.
std::string pad_label(const std::string& names) {
    static const std::pair<const char*, const char*> kLabels[] = {
        {"a", "South (A / Cross)"},         {"b", "East (B / Circle)"},       {"x", "West (X / Square)"},          {"y", "North (Y / Triangle)"},
        {"back", "Back / Select / Share"},   {"start", "Start / Options"},     {"guide", "Guide / Home / PS"},      {"leftstick", "Left stick press"},
        {"rightstick", "Right stick press"}, {"leftshoulder", "Left shoulder"}, {"rightshoulder", "Right shoulder"}, {"dpup", "D-pad up"},
        {"dpdown", "D-pad down"},            {"dpleft", "D-pad left"},         {"dpright", "D-pad right"},          {"misc1", "Extra (capture / mic)"},
        {"touchpad", "Touchpad press"},      {"paddle1", "Paddle 1"},          {"paddle2", "Paddle 2"},             {"paddle3", "Paddle 3"},
        {"paddle4", "Paddle 4"}};
    std::string out;
    size_t at = 0;
    while (at <= names.size()) {
        size_t end = names.find(',', at);
        if (end == std::string::npos) end = names.size();
        std::string name = names.substr(at, end - at);
        while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        if (!name.empty()) {
            std::string label = name;
            for (const auto& [sdl, text] : kLabels)
                if (name == sdl) label = text;
            out += (out.empty() ? "" : ", ") + label;
        }
        at = end + 1;
    }
    return out;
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

bool restore_button() {
    ImGui::Spacing();
    ImGui::Spacing();
    return ImGui::Button("Restore defaults");
}

}  // namespace

const char* SettingsOverlay::page_name(int page) { return kPageNames[std::clamp(page, 0, kPages - 1)]; }

SettingsOverlay::SettingsOverlay(const Settings& initial) : running_(initial), work_(initial), running_copy_(initial) {}

void SettingsOverlay::set_open(bool open) {
    std::lock_guard lock(lock_);
    open_.store(open, std::memory_order_relaxed);
    if (open) {
        was_open_ = false;
        shown_message_.clear();
    }
    if (!open) {
        back_requested_.store(false, std::memory_order_relaxed);
        if (has_delivered_capture_) {
            // A key and F1 can arrive in the same event batch, before the next draw.
            apply_capture(delivered_capture_);
            has_delivered_capture_ = false;
            if (dirty_) {
                outgoing_ = work_;
                has_outgoing_ = true;
                dirty_ = false;
            }
        }
        capture_active_.store(false, std::memory_order_relaxed);
        capture_ = {};
    }
}

void SettingsOverlay::sync(const Settings& settings) {
    std::lock_guard lock(lock_);
    incoming_ = settings;
    has_incoming_ = true;
}

void SettingsOverlay::set_running(const Settings& running) {
    std::lock_guard lock(lock_);
    running_ = running;
}

void SettingsOverlay::publish(OverlayStatus status) {
    std::lock_guard lock(lock_);
    status_ = std::move(status);
}

bool SettingsOverlay::take_settings(Settings& out) {
    std::lock_guard lock(lock_);
    if (!has_outgoing_) return false;
    out = outgoing_;
    has_outgoing_ = false;
    return true;
}

std::vector<OverlayCommand> SettingsOverlay::take_commands() {
    std::lock_guard lock(lock_);
    std::vector<OverlayCommand> out;
    out.swap(commands_);
    return out;
}

void SettingsOverlay::notify(std::string message, bool error) {
    std::lock_guard lock(lock_);
    message_ = std::move(message);
    message_error_ = error;
}

void SettingsOverlay::deliver_capture(const std::string& source) {
    std::lock_guard lock(lock_);
    if (!is_open() || !capturing()) return;
    delivered_capture_ = source;
    has_delivered_capture_ = true;
    capture_active_.store(false, std::memory_order_relaxed);
}

void SettingsOverlay::command(OverlayAction action, std::string text) {
    commands_.push_back({action, std::move(text)});
}

void SettingsOverlay::begin_capture(Capture::Kind kind, int index) {
    capture_.kind = kind;
    capture_.index = index;
    capture_active_.store(true, std::memory_order_relaxed);
}

void SettingsOverlay::apply_capture(const std::string& source) {
    const Capture c = capture_;
    capture_ = {};
    if (source.empty()) return;   // cancelled
    const bool key = source.starts_with("key:"), pad = source.starts_with("pad:");
    if ((!key && !pad) || source.size() <= 4) return;
    const std::string name = source.substr(4);
    auto wrong = [&](const char* wanted) { shown_message_ = std::format("That was not {}: the binding is unchanged.", wanted), shown_message_error_ = true; };
    switch (c.kind) {
        case Capture::Kind::ds_key:
            if (!key) return wrong("a key");
            work_.key_overrides[button_name(kButtonOrder[c.index])] = name;
            break;
        case Capture::Kind::ds_pad:
            if (!pad) return wrong("a gamepad button");
            work_.pad_overrides[button_name(kButtonOrder[c.index])] = name;
            break;
        case Capture::Kind::action_key:
            if (!key) return wrong("a key");
            (c.index == 0 ? work_.lid_key : c.index == 1 ? work_.mic_blow_key : work_.mic_push_to_talk_key) = name;
            break;
        case Capture::Kind::action_pad:
            if (!pad) return wrong("a gamepad button");
            (c.index == 0 ? work_.lid_pad : c.index == 1 ? work_.blow_pad : work_.push_to_talk_pad) = name;
            break;
        case Capture::Kind::clip_key:
            if (!key) return wrong("a key");
            clip_key_ = name;
            return;   // not a setting until a clip is bound to it
        default: return;
    }
    changed();
}

bool SettingsOverlay::binding_button(const char* id, const std::string& shown, Capture::Kind kind, int index, const char* label) {
    const bool waiting = capture_.kind == kind && capture_.index == index && capture_active_.load(std::memory_order_relaxed);
    const std::string text = waiting ? (kind == Capture::Kind::ds_pad || kind == Capture::Kind::action_pad ? "press a gamepad button..." : "press a key...") : shown.empty() ? "(none)" : shown;
    const float width = label ? std::max(ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 4, ImGui::GetFontSize() * 3.0f) : ImGui::GetFontSize() * 13.0f;
    const bool pressed = ImGui::Button(std::format("{}##{}", text, id).c_str(), ImVec2(width, 0));
    if (label) {
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
    }
    if (pressed) begin_capture(kind, index);
    return pressed;
}

// ---- the pages

void SettingsOverlay::page_display() {
    section("Window");
    if (ImGui::Checkbox("Full screen (F11)", &work_.fullscreen)) changed();
    int mode = static_cast<int>(work_.fullscreen_mode);
    if (combo("Full screen mode", mode, {"Borderless", "Exclusive"})) work_.fullscreen_mode = static_cast<FullscreenMode>(mode), changed();
    std::vector<std::string> displays = shown_.displays;
    if (displays.empty()) displays.push_back("Primary display");
    int display = std::clamp(work_.display, 0, static_cast<int>(displays.size()) - 1);
    if (combo("Display", display, displays)) work_.display = display, work_.window_position.reset(), changed();
    if (ImGui::Checkbox("VSync (Ctrl+F8)", &work_.vsync)) changed();
    help("Waits for the display's refresh to avoid tearing. The game keeps its own 59.83 Hz either way.");

    section("Screens");
    int kind = static_cast<int>(work_.layout.kind);
    if (combo("Layout (F3)", kind, {"Vertical", "Horizontal", "Focus", "Single screen", "Separate windows"})) work_.layout.kind = static_cast<LayoutKind>(kind), changed();
    switch (work_.layout.kind) {
        case LayoutKind::horizontal:
            if (ImGui::Checkbox("Top screen on the right (F5)", &work_.layout.horizontal_top_right)) changed();
            break;
        case LayoutKind::focus:
            if (ImGui::Checkbox("Top screen large (F5)", &work_.layout.focus_top)) changed();
            break;
        case LayoutKind::single:
            if (ImGui::Checkbox("Show the top screen (F5)", &work_.layout.single_top)) changed();
            break;
        default: break;
    }
    int rotation = work_.layout.rotation;
    if (combo("Rotation (F6)", rotation, {"None", "90\xC2\xB0 clockwise", "180\xC2\xB0", "90\xC2\xB0 counterclockwise"})) work_.layout.rotation = rotation, changed();
    if (ImGui::SliderInt("Screen gap ([ and ])", &work_.layout.gap, 0, 128, "%d px", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::Checkbox("Integer scaling (F8)", &work_.layout.integer_scale)) changed();
    int filter = static_cast<int>(work_.layout.filter);
    if (combo("Filter (F7)", filter, {"Nearest", "Sharp bilinear", "Bilinear"})) work_.layout.filter = static_cast<ScreenFilter>(filter), changed();
    if (restore_button()) {
        const Settings d;
        work_.layout = d.layout, work_.fullscreen = d.fullscreen, work_.fullscreen_mode = d.fullscreen_mode, work_.display = d.display, work_.vsync = d.vsync;
        work_.window_position.reset(), work_.second_window_position.reset();
        changed();
    }
}

void SettingsOverlay::page_touch() {
    section("Cursor");
    int cursor = static_cast<int>(work_.cursor);
    if (combo("Cursor", cursor, {"Stylus", "Crosshair", "Arrow", "System", "None"})) work_.cursor = static_cast<CursorStyle>(cursor), changed();
    if (ImGui::SliderFloat("Hide when idle", &work_.cursor_idle_hide_seconds, 0.0f, 30.0f, work_.cursor_idle_hide_seconds <= 0 ? "Never" : "%.1f s", ImGuiSliderFlags_AlwaysClamp)) changed();
    int confine = static_cast<int>(work_.confine);
    if (combo("Keep mouse on touch screen", confine, {"Never", "While pressed", "Always"})) work_.confine = static_cast<Confine>(confine), changed();
    section("Controller pointer");
    if (ImGui::SliderFloat("Dead zone", &work_.pointer_deadzone, 0.0f, 0.9f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Minimum speed", &work_.pointer_base_speed, 1.0f, std::min(500.0f, work_.pointer_max_speed), "%.0f px/s", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Maximum speed", &work_.pointer_max_speed, std::max(50.0f, work_.pointer_base_speed), 2000.0f, "%.0f px/s", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Acceleration", &work_.pointer_acceleration, 0.2f, 8.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) changed();
    help("Higher values keep small stick movements precise.");
    if (restore_button()) {
        const Settings d;
        work_.cursor = d.cursor, work_.cursor_idle_hide_seconds = d.cursor_idle_hide_seconds, work_.confine = d.confine;
        work_.pointer_deadzone = d.pointer_deadzone, work_.pointer_base_speed = d.pointer_base_speed, work_.pointer_max_speed = d.pointer_max_speed, work_.pointer_acceleration = d.pointer_acceleration;
        changed();
    }
}

void SettingsOverlay::page_microphone() {
    section("Input");
    if (ImGui::Checkbox("Microphone", &work_.mic_enabled)) changed();
    help("When off, the game hears silence. The blow key and clip keys still work.");
    if (device_combo("Device", work_.mic_device, shown_.mic_devices, "Default")) changed();
    // The meter: what the game would hear now (after the gain and the gate).
    const float level = std::clamp(shown_.mic_level, 0.0f, 1.0f);
    const float db = level > 1e-5f ? 20.0f * std::log10(level) : -100.0f;
    const std::string meter = shown_.mic_open ? std::format("{:.0f} dB", db) : shown_.mic_waiting_for_key ? std::format("Hold {} to talk", work_.mic_push_to_talk_key) : "Closed";
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, level >= 0.99f ? kError : kGreen);
    ImGui::ProgressBar(level, ImVec2(ImGui::CalcItemWidth(), 0), meter.c_str());
    ImGui::PopStyleColor();
    // The linear meter and the game's signed samples share full scale at maximum DS gain (knowledge/README.md, Bubble Blower).
    constexpr float kBlowPeak = 24000.0f / 32768.0f;
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float x = min.x + (max.x - min.x) * kBlowPeak, tick = (max.y - min.y) * 0.22f;
    ImGui::GetWindowDrawList()->AddTriangleFilled({x - tick, min.y}, {x + tick, min.y}, {x, min.y + tick}, ImGui::GetColorU32(kOrange));
    help("For the Bubble Blower, aim for peaks above the orange marker.");
    if (ImGui::SliderFloat("Gain", &work_.mic_gain, 0.1f, 16.0f, "%.2fx", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) changed();
    if (work_.mic_gain != gain_at_open_) ImGui::TextColored(kWarning, "Commands are learned at the gain they were taught with.");
    if (ImGui::SliderFloat("Noise gate", &work_.mic_gate, 0.0f, 0.2f, work_.mic_gate <= 0 ? "Off" : "%.3f", ImGuiSliderFlags_AlwaysClamp)) changed();
    help("Quieter sounds read as silence. Try 0.02 in a noisy room.");

    section("Keys");
    if (ImGui::Checkbox("Push-to-talk", &work_.mic_push_to_talk)) changed();
    binding_button("ptt_key", work_.mic_push_to_talk_key, Capture::Kind::action_key, 2, "Push-to-talk key");
    binding_button("blow_key", work_.mic_blow_key, Capture::Kind::action_key, 1, "Blow key");
    if (ImGui::SliderFloat("Blow strength", &work_.mic_blow_level, 0.25f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) changed();

    section("Voice clips");
    if (!work_.mic_clips.empty() && ImGui::BeginTable("clips", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
        std::string remove;
        for (const auto& [key, file] : work_.mic_clips) {
            ImGui::PushID(key.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(key.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(file.c_str());
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Remove")) remove = key;
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (!remove.empty()) work_.mic_clips.erase(remove), changed();
    }
    binding_button("clip_key", clip_key_, Capture::Kind::clip_key, 0, "Clip key");
    help("A clip is a WAV file in data\\user\\mic. Its key plays it into the microphone.");
    if (!shown_.clip_files.empty()) {
        clip_file_ = std::clamp(clip_file_, 0, static_cast<int>(shown_.clip_files.size()) - 1);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
        combo("##clipfile", clip_file_, shown_.clip_files);
        ImGui::SameLine();
        if (ImGui::Button("Bind")) work_.mic_clips[clip_key_] = shown_.clip_files[static_cast<size_t>(clip_file_)], changed();
    }
    if (!shown_.mic_recording) {
        if (ImGui::Button(std::format("Record clip for {}", clip_key_).c_str())) command(OverlayAction::record_clip_start, clip_key_);
    } else {
        if (ImGui::Button(std::format("Stop and save ({:.1f} s)###stop_recording", shown_.mic_recorded_seconds).c_str())) command(OverlayAction::record_clip_stop, clip_key_);
    }
    if (restore_button()) {
        const Settings d;
        work_.mic_enabled = d.mic_enabled, work_.mic_device = d.mic_device, work_.mic_gain = d.mic_gain, work_.mic_gate = d.mic_gate, work_.mic_push_to_talk = d.mic_push_to_talk;
        work_.mic_push_to_talk_key = d.mic_push_to_talk_key, work_.mic_blow_key = d.mic_blow_key, work_.mic_blow_level = d.mic_blow_level, work_.mic_diagnostic = d.mic_diagnostic;
        changed();   // the clips stay: they are files the player made
    }
}

void SettingsOverlay::page_audio() {
    section("Output");
    if (ImGui::Checkbox("Sound", &work_.audio_enabled)) changed();
    float percent = work_.audio_volume * 100.0f;
    if (ImGui::SliderFloat("Volume", &percent, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) work_.audio_volume = percent / 100.0f, changed();
    if (device_combo("Device", work_.audio_device, shown_.audio_devices, "Default")) changed();
    int latency = static_cast<int>(work_.audio_latency_ms);
    if (ImGui::SliderInt("Latency", &latency, 20, 250, "%d ms", ImGuiSliderFlags_AlwaysClamp)) work_.audio_latency_ms = static_cast<u32>(latency), changed();
    help("Raise it if you hear gaps.");
    if (restore_button()) {
        const Settings d;
        work_.audio_enabled = d.audio_enabled, work_.audio_volume = d.audio_volume, work_.audio_device = d.audio_device, work_.audio_latency_ms = d.audio_latency_ms;
        changed();
    }
}

void SettingsOverlay::page_controls() {
    section("Presets");
    int keyboard = work_.keyboard_layout == "positional" ? 1 : 0;
    if (combo("Keyboard", keyboard, {"Letters (arrows, Z X A S)", "Positional (WASD, IJKL)"})) work_.keyboard_layout = keyboard ? "positional" : "labels", changed();
    int gamepad = work_.gamepad_layout == "labels" ? 1 : 0;
    if (combo("Gamepad", gamepad, {"Positional (east is A)", "Printed letters"})) work_.gamepad_layout = gamepad ? "labels" : "positional", changed();
    if (ImGui::Checkbox("Left stick moves the D-pad", &work_.left_stick_dpad)) changed();
    section("Bindings");
    ImGui::TextDisabled("Select a binding, then press a key or button. Esc cancels.");
    if (ImGui::BeginTable("bindings", 5, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX, ImVec2(0, ImGui::GetFrameHeightWithSpacing() * 17))) {
        ImGui::TableSetupColumn("DS");
        ImGui::TableSetupColumn("Keyboard");
        ImGui::TableSetupColumn("");
        ImGui::TableSetupColumn("Gamepad");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (int i = 0; i < static_cast<int>(std::size(kButtonOrder)); ++i) {
            const DsButton b = kButtonOrder[i];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(button_name(b));
            ImGui::TableNextColumn();
            binding_button("key", key_names_for(work_, b), Capture::Kind::ds_key, i);
            ImGui::TableNextColumn();
            if (work_.key_overrides.contains(button_name(b)) && ImGui::SmallButton("Reset##k")) work_.key_overrides.erase(button_name(b)), changed();
            ImGui::TableNextColumn();
            binding_button("pad", pad_label(pad_names_for(work_, b)), Capture::Kind::ds_pad, i);
            ImGui::TableNextColumn();
            if (work_.pad_overrides.contains(button_name(b)) && ImGui::SmallButton("Reset##p")) work_.pad_overrides.erase(button_name(b)), changed();
            ImGui::PopID();
        }
        const char* actions[3] = {"Lid", "Blow", "Push-to-talk"};
        std::string* keys[3] = {&work_.lid_key, &work_.mic_blow_key, &work_.mic_push_to_talk_key};
        std::string* pads[3] = {&work_.lid_pad, &work_.blow_pad, &work_.push_to_talk_pad};
        for (int a = 0; a < 3; ++a) {
            ImGui::PushID(100 + a);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(actions[a]);
            ImGui::TableNextColumn();
            binding_button("key", *keys[a], Capture::Kind::action_key, a);
            ImGui::TableNextColumn();
            if (!keys[a]->empty() && ImGui::SmallButton("Clear##k")) keys[a]->clear(), changed();
            ImGui::TableNextColumn();
            binding_button("pad", pad_label(*pads[a]), Capture::Kind::action_pad, a);
            ImGui::TableNextColumn();
            if (!pads[a]->empty() && ImGui::SmallButton("Clear##p")) pads[a]->clear(), changed();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (restore_button()) {
        const Settings d;
        work_.keyboard_layout = d.keyboard_layout, work_.gamepad_layout = d.gamepad_layout, work_.left_stick_dpad = d.left_stick_dpad;
        work_.key_overrides.clear(), work_.pad_overrides.clear();
        work_.lid_key = d.lid_key, work_.lid_pad = d.lid_pad, work_.blow_pad = d.blow_pad, work_.push_to_talk_pad = d.push_to_talk_pad;
        work_.mic_blow_key = d.mic_blow_key, work_.mic_push_to_talk_key = d.mic_push_to_talk_key;
        changed();
    }
}

void SettingsOverlay::page_profile() {
    section("Owner");
    ImGui::TextDisabled("Takes effect after a restart.");
    if (ImGui::InputText("Name", nickname_, sizeof nickname_)) {
        const std::string name(nickname_);
        const size_t length = utf16_nickname(name, 100).size();
        if (!name.empty() && length <= 10) work_.profile.nickname = name, changed();
    }
    const size_t length = utf16_nickname(nickname_, 100).size();
    if (length == 0 || length > 10) ImGui::TextColored(kError, "Use 1 to 10 characters.");
    std::vector<std::string> months(std::begin(kMonths), std::end(kMonths));
    int month = work_.profile.birth_month - 1;
    const float width = ImGui::CalcItemWidth(), gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetNextItemWidth(width * 0.68f - gap);
    if (combo("##month", month, months)) {
        work_.profile.birth_month = month + 1;
        work_.profile.birth_day = std::min(work_.profile.birth_day, kMonthDays[month]);
        changed();
    }
    ImGui::SameLine(0, gap);
    std::vector<std::string> days;
    for (int d = 1; d <= kMonthDays[work_.profile.birth_month - 1]; ++d) days.push_back(std::to_string(d));
    int day = work_.profile.birth_day - 1;
    ImGui::SetNextItemWidth(width * 0.32f);
    if (combo("Birthday", day, days)) work_.profile.birth_day = day + 1, changed();
    const u32 rgb = profile_colour_rgb(work_.profile.colour);
    const float swatch = ImGui::GetFrameHeight();
    ImGui::ColorButton("##swatch", ImVec4(static_cast<float>(rgb >> 16) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f, static_cast<float>(rgb & 0xFF) / 255.0f, 1),
                       ImGuiColorEditFlags_NoTooltip, ImVec2(swatch, swatch));
    ImGui::SameLine(0, gap);
    std::vector<std::string> colours;
    for (int c = 0; c < 16; ++c) colours.push_back(profile_colour_name(c));
    int colour = work_.profile.colour;
    ImGui::SetNextItemWidth(width - swatch - gap);
    if (combo("Favorite color", colour, colours)) work_.profile.colour = colour, changed();
    std::vector<std::string> languages;
    for (int l = 0; l < 6; ++l) languages.push_back(profile_language_name(l));
    int language = work_.profile.language;
    if (combo("Language", language, languages)) work_.profile.language = language, changed();

    section("Clock");
    if (ImGui::BeginTable("clock", 2, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("Game");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(shown_.guest_time.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("This PC");
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(shown_.host_time.c_str());
        ImGui::EndTable();
    }
    bool edited = false;
    const float part = (ImGui::CalcItemWidth() - 2 * gap) / 3.0f;
    ImGui::SetNextItemWidth(part);
    edited |= ImGui::InputInt("##days", &offset_days_);
    ImGui::SameLine(0, gap);
    ImGui::SetNextItemWidth(part);
    edited |= ImGui::InputInt("##hours", &offset_hours_);
    ImGui::SameLine(0, gap);
    ImGui::SetNextItemWidth(part);
    edited |= ImGui::InputInt("##minutes", &offset_minutes_);
    ImGui::SameLine();
    ImGui::TextUnformatted("Offset");
    help("Days, hours and minutes added to this PC's time. Applies at once.");
    if (edited) {
        offset_days_ = std::clamp(offset_days_, -36500, 36500);
        offset_hours_ = std::clamp(offset_hours_, -23, 23);
        offset_minutes_ = std::clamp(offset_minutes_, -59, 59);
    }
    const s64 offset = static_cast<s64>(offset_days_) * 86400 + static_cast<s64>(offset_hours_) * 3600 + static_cast<s64>(offset_minutes_) * 60;
    if (!valid_clock_offset(offset)) {
        ImGui::TextColored(kError, "The date must be from 2000 through 2099.");
    } else if (edited) {
        work_.clock_offset_seconds = offset;
        changed();
    }
    if (ImGui::Button("Use this PC's time")) {
        offset_days_ = offset_hours_ = offset_minutes_ = 0;
        work_.clock_offset_seconds = 0;
        changed();
    }
    if (restore_button()) {
        work_.profile = ProfileSettings{};
        std::snprintf(nickname_, sizeof nickname_, "%s", work_.profile.nickname.c_str());
        changed();
    }
}

void SettingsOverlay::page_saves() {
    section("Save");
    ImGui::TextWrapped("%s", shown_.save_file.c_str());
    if (!shown_.save_state.empty()) ImGui::TextDisabled("%s", shown_.save_state.c_str());
    if (ImGui::Button("Import...")) command(OverlayAction::import_save);
    help("Replaces the save with a .sav file (the current one is kept as nintendogs.sav.bak) and restarts the game.");
    ImGui::SameLine();
    if (ImGui::Button("Export...")) command(OverlayAction::export_save);
    section("Files");
    ImGui::TextWrapped("%s", shown_.game_files.c_str());
    if (ImGui::Button("Open player folder")) command(OverlayAction::open_user_folder);
}

void SettingsOverlay::page_enhancements() {
    if (ImGui::Checkbox("Original", &work_.original)) changed();
    help("Plays the game as it shipped. Turn off to use the enhancements below.");
    ImGui::BeginDisabled(work_.original);
    section("Graphics");
    int scale = std::clamp(work_.render_scale, 1, 4) - 1;
    if (combo("Internal resolution", scale, {"1x native (256x192)", "2x (512x384)", "3x (768x576)", "4x (1024x768)"})) work_.render_scale = scale + 1, changed();
    help("Renders 3D scenes at a higher resolution. 2D graphics are unchanged.");
    ImGui::EndDisabled();
}

void SettingsOverlay::page_advanced() {
    section("Diagnostics");
    ImGui::TextUnformatted(shown_.diagnostics.c_str());
    section("Input recording");
    if (!shown_.recording_script) {
        if (ImGui::Button("Start recording")) command(OverlayAction::start_script);
    } else {
        if (ImGui::Button("Stop recording")) command(OverlayAction::stop_script);
    }
    help("Records your input as a script in data\\user\\scripts for nintendogs-tool run --script.");
    if (!shown_.script_file.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", shown_.script_file.c_str());
    }
    section("Debug captures");
    if (ImGui::Button("Capture frame (F9)")) command(OverlayAction::frame_capture);
    ImGui::SameLine();
    if (ImGui::Button("Capture performance (F10)")) command(OverlayAction::perf_capture);
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) command(OverlayAction::open_debug_folder);
    ImGui::TextDisabled("%s", shown_.debug_folder.c_str());
    section("Files");
    if (ImGui::Checkbox("Write a microphone diagnostic on exit", &work_.mic_diagnostic)) changed();
    if (ImGui::Checkbox("F12 also saves each screen separately", &work_.screenshot_singles)) changed();
    section("Reset");
    if (ImGui::Button("Restore all defaults...")) confirm_defaults_ = true, ImGui::OpenPopup("Restore all defaults");
    if (ImGui::BeginPopupModal("Restore all defaults", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Every setting returns to its default. Your save and clips are kept.");
        ImGui::Spacing();
        if (ImGui::Button("Restore")) {
            const auto clips = work_.mic_clips;
            work_ = Settings{};
            work_.mic_clips = clips;
            std::snprintf(nickname_, sizeof nickname_, "%s", work_.profile.nickname.c_str());
            offset_days_ = offset_hours_ = offset_minutes_ = 0;
            changed();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void SettingsOverlay::footer() {
    if (!shown_message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, shown_message_error_ ? kError : kSuccess);
        ImGui::TextWrapped("%s", shown_message_.c_str());
        ImGui::PopStyleColor();
    }
    // Left: why a restart is wanted, when a setting needs one (on its own line if the window is too narrow). Right: Restart game, Quit game, Close.
    const ImGuiStyle& style = ImGui::GetStyle();
    const auto width = [&](const char* text) { return ImGui::CalcTextSize(text).x + style.FramePadding.x * 2; };
    const float buttons = width("Restart game") + width("Quit game") + width("Close") + style.ItemSpacing.x * 2;
    const std::string restart = restart_reason(running_copy_, work_);
    footer_rows_ = 1;
    if (!restart.empty()) {
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kWarning, "%s", restart.c_str());
        if (ImGui::CalcTextSize(restart.c_str()).x + style.ItemSpacing.x + buttons <= avail) ImGui::SameLine();
        else footer_rows_ = 2;
    }
    ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - buttons);
    if (ImGui::Button("Restart game")) ImGui::OpenPopup("Restart the game?");
    ImGui::SameLine();
    if (ImGui::Button("Quit game")) command(OverlayAction::quit);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, kOrange);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgb(0xf5, 0x84, 0x3c));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgb(0xc9, 0x54, 0x1a));
    ImGui::PushStyleColor(ImGuiCol_Border, rgb(0xc9, 0x54, 0x1a));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (ImGui::Button("Close")) open_.store(false, std::memory_order_relaxed);
    ImGui::PopStyleColor(5);
    if (ImGui::BeginPopupModal("Restart the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Progress the game has not saved yet is lost.");
        ImGui::Spacing();
        if (ImGui::Button("Restart")) command(OverlayAction::restart), ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ---- the frame

void SettingsOverlay::draw(float scale) {
    // A close on the main thread must see all edits and commands from this frame.
    std::lock_guard lock(lock_);
    scale_ = scale;
    std::string capture;
    bool captured = false;
    {
        // The settings as the main thread has them, unless this thread holds an edit it has not taken yet (it sends them back once applied).
        if (has_incoming_ && !dirty_ && !has_outgoing_) {
            work_ = incoming_;
            has_incoming_ = false;
        }
        running_copy_ = running_;
        shown_ = status_;
        if (!message_.empty()) shown_message_ = std::move(message_), shown_message_error_ = message_error_, message_.clear();
        if (has_delivered_capture_) has_delivered_capture_ = false, capture = delivered_capture_, captured = true;
    }
    if (captured) apply_capture(capture);
    const bool opening = is_open() && !was_open_;
    was_open_ = is_open();
    if (opening) {
        std::snprintf(nickname_, sizeof nickname_, "%s", work_.profile.nickname.c_str());
        gain_at_open_ = work_.mic_gain;
        const s64 o = work_.clock_offset_seconds;
        offset_days_ = static_cast<int>(o / 86400), offset_hours_ = static_cast<int>(o % 86400 / 3600), offset_minutes_ = static_cast<int>(o % 3600 / 60);
    }
    if (!is_open()) return;

    ImGuiIO& io = ImGui::GetIO();
    // Paging: Page Up/Down, Q/E outside a text field, the shoulder buttons.
    int page = page_;
    if (const int asked = requested_page_.exchange(-1); asked >= 0 && asked < kPages) page = asked;
    if (!io.WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) page = (page + 1) % kPages;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) page = (page + kPages - 1) % kPages;
    }
    page_ = page;

    // The game keeps running behind the window, a little dimmed.
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(40, 28, 12, 80));
    const ImVec2 display = io.DisplaySize;
    const ImVec2 size(std::min(display.x * 0.94f, 900.0f * scale), std::min(display.y * 0.92f, 640.0f * scale));
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    bool keep = true;
    if (ImGui::Begin("Settings", &keep, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float footer_height = ImGui::GetFrameHeightWithSpacing() * static_cast<float>(footer_rows_) + style.ItemSpacing.y * 2 +
                                    (shown_message_.empty() ? 0 : ImGui::GetTextLineHeightWithSpacing() * 2);
        // The pages: a list on the left, the page on the right.
        const float sidebar = ImGui::GetFontSize() * 10.5f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6 * scale, 8 * scale));
        if (ImGui::BeginChild("sidebar", ImVec2(sidebar, -footer_height), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            // Each entry: the paw, then the page's name.
            const float icon = ImGui::GetFontSize(), gap = 7.0f * scale;
            for (int i = 0; i < kPages; ++i) {
                ImGui::PushID(i);
                if (ImGui::Selectable("##page", i == page_, 0, ImVec2(0, ImGui::GetFrameHeight()))) page_ = i;
                ImGui::PopID();
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float x = min.x + 4.0f * scale, mid = (min.y + max.y) * 0.5f;
                ImDrawList* dl = ImGui::GetWindowDrawList();
                draw_paw(dl, ImVec2(x, mid - icon * 0.5f), icon);
                dl->AddText(ImVec2(x + icon + gap, mid - ImGui::GetTextLineHeight() * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), kPageNames[i]);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::SameLine(0, style.ItemSpacing.x * 1.5f);
        if (ImGui::BeginChild("page", ImVec2(0, -footer_height), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_HorizontalScrollbar)) {
            // The page's title on a green band, as the game heads its home menu.
            {
                ImGui::PushFont(nullptr, style.FontSizeBase * 1.3f);
                const ImVec2 at = ImGui::GetCursorScreenPos(), pad(10 * scale, 4 * scale);
                const float height = ImGui::GetTextLineHeight() + pad.y * 2, width = ImGui::GetContentRegionAvail().x;
                ImGui::GetWindowDrawList()->AddRectFilledMultiColor(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(kGreenLight), ImGui::GetColorU32(rgb(0xe3, 0xf3, 0xd3, 0.0f)),
                                                                    ImGui::GetColorU32(rgb(0xe3, 0xf3, 0xd3, 0.0f)), ImGui::GetColorU32(kGreenLight));
                ImGui::GetWindowDrawList()->AddLine(ImVec2(at.x, at.y + height), ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(rgb(0x59, 0xba, 0x41, 0.6f)), scale);
                ImGui::SetCursorScreenPos(ImVec2(at.x + pad.x, at.y + pad.y));
                ImGui::TextColored(kGreenDark, "%s", kPageNames[page_]);
                ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + height + style.ItemSpacing.y));
                ImGui::Dummy(ImVec2(0, 0));
                ImGui::PopFont();
            }
            ImGui::PushItemWidth(std::min(ImGui::GetContentRegionAvail().x * 0.55f, ImGui::GetFontSize() * 20.0f));
            switch (page_) {
                case 0: page_display(); break;
                case 1: page_touch(); break;
                case 2: page_microphone(); break;
                case 3: page_audio(); break;
                case 4: page_controls(); break;
                case 5: page_profile(); break;
                case 6: page_saves(); break;
                case 7: page_enhancements(); break;
                default: page_advanced(); break;
            }
            ImGui::PopItemWidth();
        }
        ImGui::EndChild();
        ImGui::Separator();
        footer();
    }
    ImGui::End();
    // Closing: the window's own X, Escape or the gamepad's B when nothing else takes it (a popup, an open combo, an active field).
    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
    const bool back = back_requested_.exchange(false) || (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsAnyItemActive());
    if (!keep || (back && !popup && !ImGui::IsAnyItemActive())) open_.store(false, std::memory_order_relaxed);
    if (dirty_) {
        outgoing_ = work_;
        has_outgoing_ = true;
        dirty_ = false;
    }
}

// ---- the look

void apply_overlay_style(float scale) {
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

}  // namespace ndogs
