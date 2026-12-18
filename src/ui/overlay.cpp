// The settings overlay (overlay.h).

#include "ui/overlay.h"

#include "common/local_time.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>

namespace ndogs {

namespace {

constexpr const char* kPageNames[SettingsOverlay::kPages] = {"Display", "Touch", "Microphone", "Audio", "Controls", "Profile and clock", "Saves", "Enhancements", "Advanced"};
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

void note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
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

bool restore_button(const char* id) {
    ImGui::Spacing();
    return ImGui::Button(id);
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

bool SettingsOverlay::binding_button(const char* id, const std::string& shown, Capture::Kind kind, int index) {
    const bool waiting = capture_.kind == kind && capture_.index == index && capture_active_.load(std::memory_order_relaxed);
    const std::string label = std::format("{}##{}", waiting ? (kind == Capture::Kind::ds_pad || kind == Capture::Kind::action_pad ? "press a gamepad button..." : "press a key...") : shown.empty() ? "(none)" : shown, id);
    if (ImGui::Button(label.c_str(), ImVec2(ImGui::GetFontSize() * 13.0f, 0))) {
        begin_capture(kind, index);
        return true;
    }
    return false;
}

// ---- the pages

void SettingsOverlay::page_display() {
    ImGui::SeparatorText("Window");
    if (ImGui::Checkbox("Full screen (F11)", &work_.fullscreen)) changed();
    int mode = static_cast<int>(work_.fullscreen_mode);
    if (combo("Full screen kind", mode, {"Borderless (the desktop's resolution)", "Exclusive (the display's own mode)"})) work_.fullscreen_mode = static_cast<FullscreenMode>(mode), changed();
    std::vector<std::string> displays = shown_.displays;
    if (displays.empty()) displays.push_back("The primary display");
    int display = std::clamp(work_.display, 0, static_cast<int>(displays.size()) - 1);
    if (combo("Display", display, displays)) work_.display = display, work_.window_position.reset(), changed();
    if (ImGui::Checkbox("VSync (Ctrl+F8)", &work_.vsync)) changed();
    help("The game keeps its own 59.83 Hz either way: VSync only decides whether a frame waits for the display's refresh (no tearing) or is shown at once.");

    ImGui::SeparatorText("Screens");
    int kind = static_cast<int>(work_.layout.kind);
    if (combo("Layout (F3)", kind, {"Vertical: the top screen above the touch screen", "Horizontal: side by side", "Focus: one large, the other small", "Single: one screen (F5 swaps)",
                                    "Separate windows"}))
        work_.layout.kind = static_cast<LayoutKind>(kind), changed();
    switch (work_.layout.kind) {
        case LayoutKind::horizontal:
            if (ImGui::Checkbox("The top screen on the right (F5)", &work_.layout.horizontal_top_right)) changed();
            break;
        case LayoutKind::focus:
            if (ImGui::Checkbox("The top screen large (F5)", &work_.layout.focus_top)) changed();
            break;
        case LayoutKind::single:
            if (ImGui::Checkbox("Show the top screen (F5)", &work_.layout.single_top)) changed();
            break;
        default: break;
    }
    int rotation = work_.layout.rotation;
    if (combo("Rotation (F6)", rotation, {"Upright", "A quarter turn clockwise", "Upside down", "A quarter turn anticlockwise"})) work_.layout.rotation = rotation, changed();
    if (ImGui::SliderInt("Gap between the screens ([ and ])", &work_.layout.gap, 0, 128, "%d pixels", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::Checkbox("Integer scaling (F8)", &work_.layout.integer_scale)) changed();
    help("Each DS pixel becomes a whole number of window pixels: sharp and even, with a border.");
    int filter = static_cast<int>(work_.layout.filter);
    if (combo("Filter (F7)", filter, {"Nearest: sharp pixels", "Sharp bilinear: sharp pixels, smooth edges when scaled unevenly", "Bilinear: smooth"}))
        work_.layout.filter = static_cast<ScreenFilter>(filter), changed();
    ImGui::BeginDisabled();
    int scale3d = 0;
    combo("3D resolution", scale3d, {"1x (native: the reference)"});
    ImGui::EndDisabled();
    note("A higher 3D resolution will come later, as an enhancement you can turn on.");
    if (restore_button("Restore the display defaults")) {
        const Settings d;
        work_.layout = d.layout, work_.fullscreen = d.fullscreen, work_.fullscreen_mode = d.fullscreen_mode, work_.display = d.display, work_.vsync = d.vsync;
        work_.window_position.reset(), work_.second_window_position.reset();
        changed();
    }
}

void SettingsOverlay::page_touch() {
    note("The mouse is the stylus: press the left button over the touch screen; while it is held the stylus stays on the screen's edge. Touch screens and pens work too.");
    ImGui::SeparatorText("Cursor");
    int cursor = static_cast<int>(work_.cursor);
    if (combo("Cursor over the touch screen", cursor, {"A stylus", "A crosshair", "An arrow", "The system's cursor", "None"})) work_.cursor = static_cast<CursorStyle>(cursor), changed();
    if (ImGui::SliderFloat("Hide it when still for", &work_.cursor_idle_hide_seconds, 0.0f, 30.0f, work_.cursor_idle_hide_seconds <= 0 ? "never" : "%.1f s", ImGuiSliderFlags_AlwaysClamp)) changed();
    int confine = static_cast<int>(work_.confine);
    if (combo("Keep the mouse on the touch screen", confine, {"Never", "While the stylus is held", "Always"})) work_.confine = static_cast<Confine>(confine), changed();
    ImGui::SeparatorText("Controller pointer");
    note("A controller's right stick moves a pointer over the touch screen, a trigger presses it, and the right stick's button puts it in the middle.");
    if (ImGui::SliderFloat("Dead zone", &work_.pointer_deadzone, 0.0f, 0.9f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Slowest speed", &work_.pointer_base_speed, 1.0f, std::min(500.0f, work_.pointer_max_speed), "%.0f pixels a second", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Fastest speed", &work_.pointer_max_speed, std::max(50.0f, work_.pointer_base_speed), 2000.0f, "%.0f pixels a second", ImGuiSliderFlags_AlwaysClamp)) changed();
    if (ImGui::SliderFloat("Acceleration", &work_.pointer_acceleration, 0.2f, 8.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) changed();
    help("The exponent of the ramp from the slowest to the fastest speed as the stick moves out: 1 is even, higher keeps small movements fine.");
    if (restore_button("Restore the touch defaults")) {
        const Settings d;
        work_.cursor = d.cursor, work_.cursor_idle_hide_seconds = d.cursor_idle_hide_seconds, work_.confine = d.confine;
        work_.pointer_deadzone = d.pointer_deadzone, work_.pointer_base_speed = d.pointer_base_speed, work_.pointer_max_speed = d.pointer_max_speed, work_.pointer_acceleration = d.pointer_acceleration;
        changed();
    }
}

void SettingsOverlay::page_microphone() {
    note("Nintendogs listens for your dog's name and the commands you teach it, and for blowing (the bubble blower). The recording device opens only while the game listens, and with "
         "push-to-talk only while its key is held; the disc in the window's corner shows when your microphone is captured. No audio is written to disk except the clips you record here.");
    if (ImGui::Checkbox("Microphone on", &work_.mic_enabled)) changed();
    help("Off: the game hears silence and the device never opens. The blow key and the clip keys still work.");
    if (device_combo("Recording device", work_.mic_device, shown_.mic_devices, "The default recording device")) changed();
    // The meter: what the game would hear now (after the gain and the gate).
    const float level = std::clamp(shown_.mic_level, 0.0f, 1.0f);
    const float db = level > 1e-5f ? 20.0f * std::log10(level) : -100.0f;
    const std::string meter = shown_.mic_open ? std::format("{:.0f} dB", db) : shown_.mic_waiting_for_key ? std::format("hold {} to talk", work_.mic_push_to_talk_key) : "closed";
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, level >= 0.99f ? ImVec4(0.9f, 0.2f, 0.2f, 1) : ImVec4(0.3f, 0.75f, 0.35f, 1));
    ImGui::ProgressBar(level, ImVec2(-1, 0), meter.c_str());
    ImGui::PopStyleColor();
    // The linear meter and the game's signed samples share full scale at maximum DS gain (knowledge/README.md, Bubble Blower).
    constexpr float kBlowPeak = 24000.0f / 32768.0f;
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float x = min.x + (max.x - min.x) * kBlowPeak, tick = (max.y - min.y) * 0.22f;
    ImGui::GetWindowDrawList()->AddTriangleFilled({x - tick, min.y}, {x + tick, min.y}, {x, min.y + tick}, IM_COL32(255, 198, 78, 255));
    if (!shown_.mic_device_open.empty()) note(shown_.mic_device_open.c_str());
    if (ImGui::SliderFloat("Input gain", &work_.mic_gain, 0.1f, 16.0f, "%.2fx", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) changed();
    if (work_.mic_gain != gain_at_open_)
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.3f, 1), "Train a command and use it at the same gain: the game learns the sound as it arrives.");
    if (ImGui::SliderFloat("Noise gate", &work_.mic_gate, 0.0f, 0.2f, work_.mic_gate <= 0 ? "off" : "%.3f", ImGuiSliderFlags_AlwaysClamp)) changed();
    help("10 ms stretches quieter than this fraction of full scale read as silence (after the gain). Try 0.02 in a noisy room.");
    note("For the Bubble Blower, aim for repeated peaks above the gold marker (about 73%).");

    ImGui::SeparatorText("Keys");
    if (ImGui::Checkbox("Push-to-talk", &work_.mic_push_to_talk)) changed();
    help("On (the default): the game hears you only while the key is held. Nintendogs listens almost all the time, so this keeps the microphone closed otherwise.");
    ImGui::SameLine();
    binding_button("ptt_key", work_.mic_push_to_talk_key, Capture::Kind::action_key, 2);
    ImGui::TextUnformatted("Blow into the microphone while held:");
    ImGui::SameLine();
    binding_button("blow_key", work_.mic_blow_key, Capture::Kind::action_key, 1);
    if (ImGui::SliderFloat("Blow strength", &work_.mic_blow_level, 0.25f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) changed();
    help("Hold the blow key to make bubbles. The default strength is 0.50. This works with push-to-talk released.");

    ImGui::SeparatorText("Voice clips");
    note("A clip is a WAV file in data\\user\\mic bound to a key: pressing the key plays it into the microphone, so the game hears the same sound each time, and a command taught "
         "with a clip answers to it.");
    if (ImGui::BeginTable("clips", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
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
    ImGui::TextUnformatted("Key for a new clip:");
    ImGui::SameLine();
    binding_button("clip_key", clip_key_, Capture::Kind::clip_key, 0);
    if (!shown_.clip_files.empty()) {
        clip_file_ = std::clamp(clip_file_, 0, static_cast<int>(shown_.clip_files.size()) - 1);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
        combo("##clipfile", clip_file_, shown_.clip_files);
        ImGui::SameLine();
        if (ImGui::Button("Bind this file")) work_.mic_clips[clip_key_] = shown_.clip_files[static_cast<size_t>(clip_file_)], changed();
    }
    if (!shown_.mic_recording) {
        if (ImGui::Button(std::format("Record a clip for {} (up to 4 s)", clip_key_).c_str())) command(OverlayAction::record_clip_start, clip_key_);
    } else {
        if (ImGui::Button(std::format("Stop and save ({:.1f} s)###stop_recording", shown_.mic_recorded_seconds).c_str())) command(OverlayAction::record_clip_stop, clip_key_);
    }
    if (restore_button("Restore the microphone defaults")) {
        const Settings d;
        work_.mic_enabled = d.mic_enabled, work_.mic_device = d.mic_device, work_.mic_gain = d.mic_gain, work_.mic_gate = d.mic_gate, work_.mic_push_to_talk = d.mic_push_to_talk;
        work_.mic_push_to_talk_key = d.mic_push_to_talk_key, work_.mic_blow_key = d.mic_blow_key, work_.mic_blow_level = d.mic_blow_level, work_.mic_diagnostic = d.mic_diagnostic;
        changed();   // the clips stay: they are files the player made
    }
}

void SettingsOverlay::page_audio() {
    if (ImGui::Checkbox("Sound on", &work_.audio_enabled)) changed();
    float percent = work_.audio_volume * 100.0f;
    if (ImGui::SliderFloat("Volume", &percent, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp)) work_.audio_volume = percent / 100.0f, changed();
    if (device_combo("Output device", work_.audio_device, shown_.audio_devices, "The default output device")) changed();
    if (!shown_.audio_device_open.empty()) note(shown_.audio_device_open.c_str());
    int latency = static_cast<int>(work_.audio_latency_ms);
    if (ImGui::SliderInt("Latency", &latency, 20, 250, "%d ms", ImGuiSliderFlags_AlwaysClamp)) work_.audio_latency_ms = static_cast<u32>(latency), changed();
    help("How much sound is kept ready ahead of the speakers. Raise it if you hear gaps; lower it for sound closer to the picture.");
    note("The game's sound is the DS's own mixer at 32,728.5 Hz, resampled to the device. Opening this window pauses and mutes the game.");
    if (restore_button("Restore the audio defaults")) {
        const Settings d;
        work_.audio_enabled = d.audio_enabled, work_.audio_volume = d.audio_volume, work_.audio_device = d.audio_device, work_.audio_latency_ms = d.audio_latency_ms;
        changed();
    }
}

void SettingsOverlay::page_controls() {
    int keyboard = work_.keyboard_layout == "positional" ? 1 : 0;
    if (combo("Keyboard", keyboard, {"By the letters: the arrows, Z X A S, Q W", "By position: WASD and IJKL as the DS's diamond, U O"})) work_.keyboard_layout = keyboard ? "positional" : "labels", changed();
    int gamepad = work_.gamepad_layout == "labels" ? 1 : 0;
    if (combo("Gamepad", gamepad, {"By position: east is A, as on the DS", "By the printed letters"})) work_.gamepad_layout = gamepad ? "labels" : "positional", changed();
    if (ImGui::Checkbox("The left stick moves the D-pad", &work_.left_stick_dpad)) changed();
    note("Choose a box and press the key or gamepad button to bind (Escape cancels); Reset goes back to the layout's own.");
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
        const char* actions[3] = {"Lid (close and open)", "Blow", "Push-to-talk"};
        std::string* keys[3] = {&work_.lid_key, &work_.mic_blow_key, &work_.mic_push_to_talk_key};
        std::string* pads[3] = {&work_.lid_pad, &work_.blow_pad, &work_.push_to_talk_pad};
        for (int a = 0; a < 3; ++a) {
            ImGui::PushID(100 + a);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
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
    note("The stylus: the mouse's left button, a touch screen or a pen; on a controller the right stick, a trigger to press. F1 or a controller's Back and Start together open this window.");
    if (restore_button("Restore the control defaults")) {
        const Settings d;
        work_.keyboard_layout = d.keyboard_layout, work_.gamepad_layout = d.gamepad_layout, work_.left_stick_dpad = d.left_stick_dpad;
        work_.key_overrides.clear(), work_.pad_overrides.clear();
        work_.lid_key = d.lid_key, work_.lid_pad = d.lid_pad, work_.blow_pad = d.blow_pad, work_.push_to_talk_pad = d.push_to_talk_pad;
        work_.mic_blow_key = d.mic_blow_key, work_.mic_push_to_talk_key = d.mic_push_to_talk_key;
        changed();
    }
}

void SettingsOverlay::page_profile() {
    ImGui::SeparatorText("Owner");
    note("The DS keeps its owner's name, birthday, favourite colour and language; the firmware this game starts from is made from these. The game reads them when it starts: "
         "Restart to use a change.");
    if (ImGui::InputText("Name", nickname_, sizeof nickname_)) {
        const std::string name(nickname_);
        const size_t length = utf16_nickname(name, 100).size();
        if (!name.empty() && length <= 10) work_.profile.nickname = name, changed();
    }
    const size_t length = utf16_nickname(nickname_, 100).size();
    if (length == 0 || length > 10) ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1), "A name has 1 to 10 characters.");
    std::vector<std::string> months(std::begin(kMonths), std::end(kMonths));
    int month = work_.profile.birth_month - 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (combo("##month", month, months)) {
        work_.profile.birth_month = month + 1;
        work_.profile.birth_day = std::min(work_.profile.birth_day, kMonthDays[month]);
        changed();
    }
    ImGui::SameLine();
    std::vector<std::string> days;
    for (int d = 1; d <= kMonthDays[work_.profile.birth_month - 1]; ++d) days.push_back(std::to_string(d));
    int day = work_.profile.birth_day - 1;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.0f);
    if (combo("Birthday", day, days)) work_.profile.birth_day = day + 1, changed();
    const u32 rgb = profile_colour_rgb(work_.profile.colour);
    ImGui::ColorButton("##swatch", ImVec4(static_cast<float>(rgb >> 16) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f, static_cast<float>(rgb & 0xFF) / 255.0f, 1),
                       ImGuiColorEditFlags_NoTooltip);
    ImGui::SameLine();
    std::vector<std::string> colours;
    for (int c = 0; c < 16; ++c) colours.push_back(profile_colour_name(c));
    int colour = work_.profile.colour;
    if (combo("Favourite colour", colour, colours)) work_.profile.colour = colour, changed();
    std::vector<std::string> languages;
    for (int l = 0; l < 6; ++l) languages.push_back(profile_language_name(l));
    int language = work_.profile.language;
    if (combo("Language", language, languages)) work_.profile.language = language, changed();

    ImGui::SeparatorText("Clock");
    ImGui::Text("The game's clock:  %s", shown_.guest_time.c_str());
    ImGui::Text("This computer:     %s", shown_.host_time.c_str());
    note("Like a DS, the game keeps real time: your dog's needs follow the hours between sessions. An offset moves the game's clock from this computer's; it applies at once.");
    bool edited = false;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    edited |= ImGui::InputInt("days", &offset_days_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    edited |= ImGui::InputInt("hours", &offset_hours_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.0f);
    edited |= ImGui::InputInt("minutes", &offset_minutes_);
    if (edited) {
        offset_days_ = std::clamp(offset_days_, -36500, 36500);
        offset_hours_ = std::clamp(offset_hours_, -23, 23);
        offset_minutes_ = std::clamp(offset_minutes_, -59, 59);
    }
    const s64 offset = static_cast<s64>(offset_days_) * 86400 + static_cast<s64>(offset_hours_) * 3600 + static_cast<s64>(offset_minutes_) * 60;
    if (!valid_clock_offset(offset)) {
        ImGui::TextWrapped("Choose a date from 2000 through 2099. The clock has not changed.");
    } else if (edited) {
        work_.clock_offset_seconds = offset;
        changed();
    }
    if (ImGui::Button("Use this computer's time")) {
        offset_days_ = offset_hours_ = offset_minutes_ = 0;
        work_.clock_offset_seconds = 0;
        changed();
    }
    if (restore_button("Restore the owner defaults")) {
        work_.profile = ProfileSettings{};
        std::snprintf(nickname_, sizeof nickname_, "%s", work_.profile.nickname.c_str());
        changed();
    }
}

void SettingsOverlay::page_saves() {
    ImGui::SeparatorText("The save");
    ImGui::TextWrapped("%s", shown_.save_file.c_str());
    if (!shown_.save_state.empty()) ImGui::TextWrapped("%s", shown_.save_state.c_str());
    if (ImGui::Button("Import a save...")) command(OverlayAction::import_save);
    ImGui::SameLine();
    if (ImGui::Button("Export a copy...")) command(OverlayAction::export_save);
    note("A save is the cartridge's 256 KiB flash as a raw .sav file: flash carts and emulators such as melonDS write the same. Importing keeps the current save beside it "
         "(nintendogs.sav.bak) and restarts the game with the imported one.");
    ImGui::SeparatorText("Game files");
    ImGui::TextWrapped("%s", shown_.game_files.c_str());
    if (ImGui::Button("Open the player folder")) command(OverlayAction::open_user_folder);
    help("data\\user: the settings, the save, screenshots, microphone clips and recorded input scripts.");
}

void SettingsOverlay::page_enhancements() {
    if (ImGui::Checkbox("Original: every enhancement off", &work_.original)) changed();
    note("The game as it shipped is the default. Enhancements change it on purpose: a higher 3D resolution, pacing matched to the monitor, instant loading, widescreen 3D, "
         "interpolated sound, LCD colour and network Bark Mode. None exists yet: each will be off by default, and this switch turns them all off.");
}

void SettingsOverlay::page_advanced() {
    ImGui::SeparatorText("Now");
    ImGui::TextUnformatted(shown_.diagnostics.c_str());
    ImGui::SeparatorText("Input script");
    note("Records the buttons, the stylus and the lid of this session as an input script (tests\\README-input-script.txt) in data\\user\\scripts: "
         "nintendogs-tool run --script plays it back headless.");
    if (!shown_.recording_script) {
        if (ImGui::Button("Start recording")) command(OverlayAction::start_script);
    } else {
        if (ImGui::Button("Stop recording")) command(OverlayAction::stop_script);
    }
    if (!shown_.script_file.empty()) {
        ImGui::SameLine();
        ImGui::TextUnformatted(shown_.script_file.c_str());
    }
    ImGui::SeparatorText("Debug captures");
    if (ImGui::Button("The next frame (F9)")) command(OverlayAction::frame_capture);
    help("Every line, layer, polygon and texel of a frame shortly after, with the pixel under the mouse: read it with nintendogs-tool frame <folder>.");
    ImGui::SameLine();
    if (ImGui::Button("5 s of performance (F10)")) command(OverlayAction::perf_capture);
    help("Frame times, hitches, thread load and the guest functions the emulation spends its time in, sampled 5,000 times a second.");
    ImGui::SameLine();
    if (ImGui::Button("Open the folder")) command(OverlayAction::open_debug_folder);
    ImGui::TextDisabled("%s", shown_.debug_folder.c_str());
    ImGui::SeparatorText("Files");
    if (ImGui::Checkbox("Write the microphone diagnostic when the game ends", &work_.mic_diagnostic)) changed();
    help("data\\user\\mic-diagnostic.json: when the device opened and closed, the level of each second, clipping. Levels only: no audio.");
    if (ImGui::Checkbox("F12 also writes each screen alone", &work_.screenshot_singles)) changed();
    ImGui::SeparatorText("Everything");
    if (ImGui::Button("Restore all defaults...")) confirm_defaults_ = true, ImGui::OpenPopup("defaults");
    if (ImGui::BeginPopupModal("defaults", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Every setting goes back to its default (the clips and the save stay).");
        if (ImGui::Button("Restore all")) {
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
    ImGui::Separator();
    if (!shown_message_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, shown_message_error_ ? ImVec4(0.95f, 0.45f, 0.4f, 1) : ImVec4(0.6f, 0.9f, 0.6f, 1));
        ImGui::TextWrapped("%s", shown_message_.c_str());
        ImGui::PopStyleColor();
    }
    const std::string restart = restart_reason(running_copy_, work_);
    if (!restart.empty()) {
        if (ImGui::Button("Restart the game now")) command(OverlayAction::restart);
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", restart.c_str());
    }
    if (ImGui::Button("Close (F1)")) open_.store(false, std::memory_order_relaxed);
    ImGui::SameLine();
    if (ImGui::Button("Quit the game")) command(OverlayAction::quit);
    ImGui::SameLine();
    ImGui::TextDisabled("Page Up/Down or the shoulder buttons change the page; the game is paused.");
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
    const bool switch_page = page != page_;
    page_ = page;

    const ImVec2 display = io.DisplaySize;
    const ImVec2 size(std::min(display.x * 0.94f, 860.0f * scale), std::min(display.y * 0.92f, 720.0f * scale));
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    bool keep = true;
    if (ImGui::Begin("Nintendogs: Best Friends - settings", &keep, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        if (ImGui::BeginTabBar("pages", ImGuiTabBarFlags_FittingPolicyScroll)) {
            for (int i = 0; i < kPages; ++i) {
                const ImGuiTabItemFlags flags = switch_page && i == page_ ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(kPageNames[i], nullptr, flags)) {
                    if (!switch_page) page_ = i;
                    const float footer_height = ImGui::GetFrameHeightWithSpacing() * (restart_reason(running_copy_, work_).empty() ? 1.6f : 2.7f) + (shown_message_.empty() ? 0 : ImGui::GetTextLineHeightWithSpacing() * 2);
                    if (ImGui::BeginChild("page", ImVec2(0, -footer_height), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_HorizontalScrollbar)) {
                        ImGui::PushItemWidth(ImGui::GetFontSize() * 20.0f);
                        switch (i) {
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
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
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

}  // namespace ndogs
