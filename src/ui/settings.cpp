#include "ui/settings.h"

#include <algorithm>

#include "common/file.h"
#include "common/json.h"
#include "common/json_read.h"

namespace ndogs {

namespace {

constexpr LayoutKind kKinds[] = {LayoutKind::vertical, LayoutKind::horizontal, LayoutKind::focus, LayoutKind::single, LayoutKind::separate};
constexpr ScreenFilter kFilters[] = {ScreenFilter::nearest, ScreenFilter::sharp_bilinear, ScreenFilter::bilinear};
constexpr CursorStyle kCursors[] = {CursorStyle::stylus, CursorStyle::crosshair, CursorStyle::arrow, CursorStyle::system, CursorStyle::none};
constexpr Confine kConfines[] = {Confine::never, Confine::held, Confine::always};

template <class E, size_t N>
E parse_enum(const JsonValue& obj, std::string_view key, const E (&all)[N], const char* (*name)(E), E fallback, const char* what) {
    const JsonValue* v = obj.find(key);
    if (!v) return fallback;
    if (v->kind != JsonValue::Kind::string) fail("settings: {} must be text", what);
    for (E e : all)
        if (v->string == name(e)) return e;
    std::string choices;
    for (E e : all) choices += std::string(choices.empty() ? "" : ", ") + name(e);
    fail("settings: {} is '{}': one of {} is expected", what, v->string, choices);
}

bool get_bool(const JsonValue& obj, std::string_view key, bool fallback, const char* what) {
    const JsonValue* v = obj.find(key);
    if (!v) return fallback;
    if (v->kind != JsonValue::Kind::boolean) fail("settings: {} must be true or false", what);
    return v->boolean;
}
double get_num(const JsonValue& obj, std::string_view key, double fallback, const char* what) {
    const JsonValue* v = obj.find(key);
    if (!v) return fallback;
    if (v->kind != JsonValue::Kind::number) fail("settings: {} must be a number", what);
    return v->number;
}
std::string get_str(const JsonValue& obj, std::string_view key, const std::string& fallback, const char* what) {
    const JsonValue* v = obj.find(key);
    if (!v) return fallback;
    if (v->kind != JsonValue::Kind::string) fail("settings: {} must be text", what);
    return v->string;
}

}  // namespace

const char* cursor_name(CursorStyle s) {
    switch (s) {
        case CursorStyle::stylus: return "stylus";
        case CursorStyle::crosshair: return "crosshair";
        case CursorStyle::arrow: return "arrow";
        case CursorStyle::system: return "system";
        default: return "none";
    }
}
const char* confine_name(Confine c) { return c == Confine::never ? "never" : c == Confine::held ? "held" : "always"; }

std::string default_key_names(const std::string& layout, DsButton b) {
    const bool positional = layout == "positional";
    switch (b) {
        case DsButton::A: return positional ? "L" : "X";
        case DsButton::B: return positional ? "K" : "Z";
        case DsButton::X: return positional ? "I" : "S";
        case DsButton::Y: return positional ? "J" : "A";
        case DsButton::L: return positional ? "U" : "Q";
        case DsButton::R: return positional ? "O" : "W";
        case DsButton::Start: return "Return,Keypad Enter";
        case DsButton::Select: return "Backspace,Right Shift";
        case DsButton::Up: return positional ? "W" : "Up";
        case DsButton::Down: return positional ? "S" : "Down";
        case DsButton::Left: return positional ? "A" : "Left";
        case DsButton::Right: return positional ? "D" : "Right";
        default: return "";
    }
}

std::string key_names_for(const Settings& s, DsButton b) {
    const auto it = s.key_overrides.find(button_name(b));
    return it != s.key_overrides.end() ? it->second : default_key_names(s.keyboard_layout, b);
}

std::string settings_to_json(const Settings& s) {
    JsonWriter j;
    j.begin_object().field("version", 1);
    j.key("layout").begin_object();
    j.field("kind", layout_name(s.layout.kind)).field("rotation", s.layout.rotation).field("gap", s.layout.gap);
    j.field("horizontal_top_right", s.layout.horizontal_top_right).field("focus_top", s.layout.focus_top).field("single_top", s.layout.single_top);
    j.field("integer_scale", s.layout.integer_scale).field("filter", filter_name(s.layout.filter));
    j.end_object();
    j.key("window").begin_object().field("width", s.window_width).field("height", s.window_height).field("second_width", s.second_window_width).field("second_height", s.second_window_height);
    j.field("fullscreen", s.fullscreen).field("vsync", s.vsync).end_object();
    j.key("buttons").begin_object().field("keyboard_layout", s.keyboard_layout).field("gamepad_layout", s.gamepad_layout).field("left_stick_dpad", s.left_stick_dpad);
    j.key("keys").begin_object();
    for (const auto& [name, keys] : s.key_overrides) j.field(name, keys);
    j.end_object().end_object();
    j.key("touch").begin_object().field("cursor", cursor_name(s.cursor)).field("cursor_idle_hide_seconds", static_cast<double>(s.cursor_idle_hide_seconds)).field("confine", confine_name(s.confine));
    j.field("pointer_deadzone", static_cast<double>(s.pointer_deadzone)).field("pointer_base_speed", static_cast<double>(s.pointer_base_speed)).field("pointer_max_speed", static_cast<double>(s.pointer_max_speed));
    j.field("pointer_acceleration", static_cast<double>(s.pointer_acceleration)).end_object();
    j.key("audio").begin_object().field("enabled", s.audio_enabled).field("volume", static_cast<double>(s.audio_volume)).field("latency_ms", static_cast<u64>(s.audio_latency_ms)).end_object();
    j.key("microphone").begin_object().field("enabled", s.mic_enabled).field("device", s.mic_device).field("gain", static_cast<double>(s.mic_gain)).field("gate", static_cast<double>(s.mic_gate));
    j.field("push_to_talk", s.mic_push_to_talk).field("push_to_talk_key", s.mic_push_to_talk_key).field("blow_key", s.mic_blow_key).field("blow_level", static_cast<double>(s.mic_blow_level)).field("diagnostic", s.mic_diagnostic);
    j.key("clips").begin_object();
    for (const auto& [key, file] : s.mic_clips) j.field(key, file);
    j.end_object().end_object();
    j.key("clock").begin_object().field("offset_seconds", s.clock_offset_seconds).end_object();
    j.key("screenshots").begin_object().field("singles", s.screenshot_singles).end_object();
    j.end_object();
    return j.text() + "\n";
}

Settings settings_from_json(std::string_view text) {
    const JsonValue root = parse_json(text);
    if (root.kind != JsonValue::Kind::object) fail("settings: the file must hold a JSON object");
    Settings s;
    if (const JsonValue* l = root.find("layout")) {
        if (l->kind != JsonValue::Kind::object) fail("settings: layout must be an object");
        s.layout.kind = parse_enum(*l, "kind", kKinds, layout_name, s.layout.kind, "layout.kind");
        s.layout.rotation = static_cast<int>(get_num(*l, "rotation", 0, "layout.rotation"));
        if (s.layout.rotation < 0 || s.layout.rotation > 3) fail("settings: layout.rotation is {}: 0 to 3 quarter turns", s.layout.rotation);
        s.layout.gap = static_cast<int>(get_num(*l, "gap", 0, "layout.gap"));
        if (s.layout.gap < 0 || s.layout.gap > 128) fail("settings: layout.gap is {}: 0 to 128 pixels", s.layout.gap);
        s.layout.horizontal_top_right = get_bool(*l, "horizontal_top_right", false, "layout.horizontal_top_right");
        s.layout.focus_top = get_bool(*l, "focus_top", false, "layout.focus_top");
        s.layout.single_top = get_bool(*l, "single_top", false, "layout.single_top");
        s.layout.integer_scale = get_bool(*l, "integer_scale", false, "layout.integer_scale");
        s.layout.filter = parse_enum(*l, "filter", kFilters, filter_name, s.layout.filter, "layout.filter");
    }
    if (const JsonValue* w = root.find("window")) {
        if (w->kind != JsonValue::Kind::object) fail("settings: window must be an object");
        s.window_width = static_cast<int>(get_num(*w, "width", 0, "window.width"));
        s.window_height = static_cast<int>(get_num(*w, "height", 0, "window.height"));
        s.second_window_width = static_cast<int>(get_num(*w, "second_width", 0, "window.second_width"));
        s.second_window_height = static_cast<int>(get_num(*w, "second_height", 0, "window.second_height"));
        s.fullscreen = get_bool(*w, "fullscreen", false, "window.fullscreen");
        s.vsync = get_bool(*w, "vsync", true, "window.vsync");
    }
    if (const JsonValue* b = root.find("buttons")) {
        if (b->kind != JsonValue::Kind::object) fail("settings: buttons must be an object");
        s.keyboard_layout = get_str(*b, "keyboard_layout", s.keyboard_layout, "buttons.keyboard_layout");
        if (s.keyboard_layout != "labels" && s.keyboard_layout != "positional") fail("settings: buttons.keyboard_layout is '{}': labels or positional", s.keyboard_layout);
        s.gamepad_layout = get_str(*b, "gamepad_layout", s.gamepad_layout, "buttons.gamepad_layout");
        if (s.gamepad_layout != "labels" && s.gamepad_layout != "positional") fail("settings: buttons.gamepad_layout is '{}': labels or positional", s.gamepad_layout);
        s.left_stick_dpad = get_bool(*b, "left_stick_dpad", true, "buttons.left_stick_dpad");
        if (const JsonValue* k = b->find("keys")) {
            if (k->kind != JsonValue::Kind::object) fail("settings: buttons.keys must be an object");
            for (const auto& [name, v] : k->object) {
                bool known = false;
                for (u8 i = 0; i < static_cast<u8>(DsButton::Count); ++i) known = known || name == button_name(static_cast<DsButton>(i));
                if (!known) fail("settings: buttons.keys names '{}', which is not a DS button", name);
                if (v.kind != JsonValue::Kind::string) fail("settings: buttons.keys.{} must be text (key names separated by commas)", name);
                s.key_overrides[name] = v.string;
            }
        }
    }
    if (const JsonValue* t = root.find("touch")) {
        if (t->kind != JsonValue::Kind::object) fail("settings: touch must be an object");
        s.cursor = parse_enum(*t, "cursor", kCursors, cursor_name, s.cursor, "touch.cursor");
        s.cursor_idle_hide_seconds = static_cast<float>(std::clamp(get_num(*t, "cursor_idle_hide_seconds", 3, "touch.cursor_idle_hide_seconds"), 0.0, 3600.0));
        s.confine = parse_enum(*t, "confine", kConfines, confine_name, s.confine, "touch.confine");
        s.pointer_deadzone = static_cast<float>(std::clamp(get_num(*t, "pointer_deadzone", 0.18, "touch.pointer_deadzone"), 0.0, 0.9));
        s.pointer_base_speed = static_cast<float>(std::clamp(get_num(*t, "pointer_base_speed", 55, "touch.pointer_base_speed"), 1.0, 5000.0));
        s.pointer_max_speed = static_cast<float>(std::clamp(get_num(*t, "pointer_max_speed", 520, "touch.pointer_max_speed"), 1.0, 5000.0));
        s.pointer_acceleration = static_cast<float>(std::clamp(get_num(*t, "pointer_acceleration", 2.2, "touch.pointer_acceleration"), 0.2, 8.0));
    }
    if (const JsonValue* a = root.find("audio")) {
        if (a->kind != JsonValue::Kind::object) fail("settings: audio must be an object");
        s.audio_enabled = get_bool(*a, "enabled", true, "audio.enabled");
        s.audio_volume = static_cast<float>(std::clamp(get_num(*a, "volume", 1.0, "audio.volume"), 0.0, 1.0));
        s.audio_latency_ms = static_cast<u32>(std::clamp(get_num(*a, "latency_ms", 60, "audio.latency_ms"), 20.0, 250.0));
    }
    if (const JsonValue* m = root.find("microphone")) {
        if (m->kind != JsonValue::Kind::object) fail("settings: microphone must be an object");
        s.mic_enabled = get_bool(*m, "enabled", true, "microphone.enabled");
        s.mic_device = get_str(*m, "device", "", "microphone.device");
        s.mic_gain = static_cast<float>(std::clamp(get_num(*m, "gain", 1.0, "microphone.gain"), 0.0, 16.0));
        s.mic_gate = static_cast<float>(std::clamp(get_num(*m, "gate", 0.0, "microphone.gate"), 0.0, 1.0));
        s.mic_push_to_talk = get_bool(*m, "push_to_talk", false, "microphone.push_to_talk");
        s.mic_push_to_talk_key = get_str(*m, "push_to_talk_key", "V", "microphone.push_to_talk_key");
        s.mic_blow_key = get_str(*m, "blow_key", "B", "microphone.blow_key");
        s.mic_blow_level = static_cast<float>(std::clamp(get_num(*m, "blow_level", 0.5, "microphone.blow_level"), 0.0, 1.0));
        s.mic_diagnostic = get_bool(*m, "diagnostic", false, "microphone.diagnostic");
        if (const JsonValue* c = m->find("clips")) {
            if (c->kind != JsonValue::Kind::object) fail("settings: microphone.clips must be an object (key name: WAV file name)");
            for (const auto& [key, v] : c->object) {
                if (v.kind != JsonValue::Kind::string) fail("settings: microphone.clips.{} must be text (a WAV file in data/user/mic)", key);
                s.mic_clips[key] = v.string;
            }
        }
    }
    if (const JsonValue* c = root.find("clock")) {
        if (c->kind != JsonValue::Kind::object) fail("settings: clock must be an object");
        s.clock_offset_seconds = static_cast<s64>(get_num(*c, "offset_seconds", 0, "clock.offset_seconds"));
    }
    if (const JsonValue* c = root.find("screenshots")) {
        if (c->kind != JsonValue::Kind::object) fail("settings: screenshots must be an object");
        s.screenshot_singles = get_bool(*c, "singles", false, "screenshots.singles");
    }
    return s;
}

Settings settings_load(const fs::path& file) {
    std::error_code ec;
    if (!fs::exists(file, ec)) return Settings{};
    const std::vector<u8> bytes = read_file(file);
    try {
        return settings_from_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    } catch (const Failure& f) {
        fail("{}: {} (fix the file or delete it to start from the defaults)", display(file), f.what());
    }
}

void settings_save(const fs::path& file, const Settings& s) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = fs::path(file).concat(".tmp");
    write_text(temp, settings_to_json(s));
    fs::rename(temp, file, ec);
    if (ec) {
        fs::remove(file, ec);
        fs::rename(temp, file);
    }
}

}  // namespace ndogs
