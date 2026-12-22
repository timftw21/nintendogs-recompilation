#include "ui/settings.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "common/file.h"
#include "common/json.h"
#include "common/json_read.h"
#include "common/local_time.h"

namespace ndogs {

namespace {

constexpr LayoutKind kKinds[] = {LayoutKind::vertical, LayoutKind::horizontal, LayoutKind::focus, LayoutKind::single, LayoutKind::separate};
constexpr ScreenFilter kFilters[] = {ScreenFilter::nearest, ScreenFilter::sharp_bilinear, ScreenFilter::bilinear};
constexpr CursorStyle kCursors[] = {CursorStyle::stylus, CursorStyle::crosshair, CursorStyle::arrow, CursorStyle::system, CursorStyle::none};
constexpr Confine kConfines[] = {Confine::never, Confine::held, Confine::always};
constexpr FullscreenMode kFullscreenModes[] = {FullscreenMode::borderless, FullscreenMode::exclusive};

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
s64 get_integer(const JsonValue& obj, std::string_view key, int fallback, const char* what,
                s64 lo = std::numeric_limits<int>::min(), s64 hi = std::numeric_limits<int>::max()) {
    const double n = get_num(obj, key, fallback, what);
    if (n != std::trunc(n) || n < static_cast<double>(lo) || n > static_cast<double>(hi))
        fail("settings: {} must be a whole number from {} to {}", what, lo, hi);
    return static_cast<s64>(n);
}
std::string get_str(const JsonValue& obj, std::string_view key, const std::string& fallback, const char* what) {
    const JsonValue* v = obj.find(key);
    if (!v) return fallback;
    if (v->kind != JsonValue::Kind::string) fail("settings: {} must be text", what);
    if (v->string.contains('\0')) fail("settings: {} contains a null character", what);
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
const char* extra_action_name(ExtraAction a) { return a == ExtraAction::lid ? "lid" : a == ExtraAction::blow ? "blow" : "push_to_talk"; }

const char* fullscreen_mode_name(FullscreenMode m) { return m == FullscreenMode::exclusive ? "exclusive" : "borderless"; }

namespace {
// The 16 favourite colours, named after GBATEK (DS Firmware User Settings, favourite colour 0..15); the swatch values approximate the DS settings screen, for the overlay only.
constexpr struct {
    const char* name;
    u32 rgb;
} kColours[16] = {{"Gray", 0x61829A}, {"Brown", 0xBA4900}, {"Red", 0xFB0018}, {"Pink", 0xFB8AFB}, {"Orange", 0xFB9200}, {"Yellow", 0xF3E300}, {"Lime", 0xAAFB00}, {"Green", 0x00FB00},
                  {"Dark green", 0x00A238}, {"Sea green", 0x49DB8A}, {"Turquoise", 0x30BAF3}, {"Blue", 0x0059F3}, {"Dark blue", 0x000092}, {"Purple", 0x8A00D3}, {"Violet", 0xD300EB}, {"Magenta", 0xFB0092}};
constexpr const char* kLanguages[6] = {"Japanese", "English", "French", "German", "Italian", "Spanish"};
}  // namespace

const char* profile_colour_name(int c) { return kColours[std::clamp(c, 0, 15)].name; }
u32 profile_colour_rgb(int c) { return kColours[std::clamp(c, 0, 15)].rgb; }
const char* profile_language_name(int l) { return kLanguages[std::clamp(l, 0, 5)]; }

std::u16string utf16_nickname(const std::string& s, size_t limit) {
    std::u16string out;
    for (size_t i = 0; i < s.size() && out.size() < limit;) {
        const u8 c = static_cast<u8>(s[i]);
        u32 cp = '?';
        const size_t n = utf8_scalar_size(std::string_view(s).substr(i));
        if (n == 1) cp = c;
        else if (n == 2) cp = ((c & 0x1Fu) << 6) | (static_cast<u8>(s[i + 1]) & 0x3Fu);
        else if (n == 3) cp = ((c & 0x0Fu) << 12) | ((static_cast<u8>(s[i + 1]) & 0x3Fu) << 6) | (static_cast<u8>(s[i + 2]) & 0x3Fu);
        // Malformed input and characters outside the firmware's character set become '?'.
        out.push_back(cp < 0x10000 && cp >= 0x20 ? static_cast<char16_t>(cp) : u'?');
        i += n ? n : 1;
    }
    return out;
}

std::string restart_reason(const Settings& a, const Settings& b) {
    const ProfileSettings &p = a.profile, &q = b.profile;
    const bool profile = p.nickname != q.nickname || p.birth_month != q.birth_month || p.birth_day != q.birth_day || p.colour != q.colour || p.language != q.language;
    const bool clock = a.clock_offset_seconds != b.clock_offset_seconds;
    return profile && clock ? "Restart to apply the owner profile and the clock." : profile ? "Restart to apply the owner profile." : clock ? "Restart to set the clock." : "";
}

std::string default_pad_names(const std::string& layout, DsButton b) {
    const bool labels = layout == "labels";
    switch (b) {
        case DsButton::A: return labels ? "label A" : "b";
        case DsButton::B: return labels ? "label B" : "a";
        case DsButton::X: return labels ? "label X" : "y";
        case DsButton::Y: return labels ? "label Y" : "x";
        case DsButton::L: return "leftshoulder";
        case DsButton::R: return "rightshoulder";
        case DsButton::Start: return "start";
        case DsButton::Select: return "back";
        case DsButton::Up: return "dpup";
        case DsButton::Down: return "dpdown";
        case DsButton::Left: return "dpleft";
        case DsButton::Right: return "dpright";
        default: return "";
    }
}

std::string pad_names_for(const Settings& s, DsButton b) {
    const auto it = s.pad_overrides.find(button_name(b));
    return it != s.pad_overrides.end() ? it->second : default_pad_names(s.gamepad_layout, b);
}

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

std::vector<std::string> binding_names(const std::string& list) {
    if (list == "," || list == "Keypad ,") return {list};
    std::vector<std::string> out;
    size_t at = 0;
    while (at <= list.size()) {
        size_t end = list.find(',', at);
        if (end == std::string::npos) end = list.size();
        std::string name = list.substr(at, end - at);
        while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (!name.empty()) out.push_back(name);
        at = end + 1;
    }
    return out;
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
    if (s.window_position) j.field("x", s.window_position->x).field("y", s.window_position->y);
    if (s.second_window_position) j.field("second_x", s.second_window_position->x).field("second_y", s.second_window_position->y);
    j.field("fullscreen", s.fullscreen).field("fullscreen_mode", fullscreen_mode_name(s.fullscreen_mode)).field("display", s.display).field("vsync", s.vsync).end_object();
    j.key("buttons").begin_object().field("keyboard_layout", s.keyboard_layout).field("gamepad_layout", s.gamepad_layout).field("left_stick_dpad", s.left_stick_dpad);
    j.key("keys").begin_object();
    for (const auto& [name, keys] : s.key_overrides) j.field(name, keys);
    j.end_object();
    j.key("pad").begin_object();
    for (const auto& [name, buttons] : s.pad_overrides) j.field(name, buttons);
    j.end_object();
    j.field("lid_key", s.lid_key).field("lid_pad", s.lid_pad).field("blow_pad", s.blow_pad).field("push_to_talk_pad", s.push_to_talk_pad).end_object();
    j.key("touch").begin_object().field("cursor", cursor_name(s.cursor)).field("cursor_idle_hide_seconds", static_cast<double>(s.cursor_idle_hide_seconds)).field("confine", confine_name(s.confine));
    j.field("pointer_deadzone", static_cast<double>(s.pointer_deadzone)).field("pointer_base_speed", static_cast<double>(s.pointer_base_speed)).field("pointer_max_speed", static_cast<double>(s.pointer_max_speed));
    j.field("pointer_acceleration", static_cast<double>(s.pointer_acceleration)).end_object();
    j.key("audio").begin_object().field("enabled", s.audio_enabled).field("volume", static_cast<double>(s.audio_volume)).field("latency_ms", static_cast<u64>(s.audio_latency_ms)).field("device", s.audio_device).end_object();
    j.key("microphone").begin_object().field("enabled", s.mic_enabled).field("device", s.mic_device).field("gain", static_cast<double>(s.mic_gain)).field("gate", static_cast<double>(s.mic_gate));
    j.field("push_to_talk", s.mic_push_to_talk).field("push_to_talk_key", s.mic_push_to_talk_key).field("blow_key", s.mic_blow_key).field("blow_level", static_cast<double>(s.mic_blow_level)).field("diagnostic", s.mic_diagnostic);
    j.key("clips").begin_object();
    for (const auto& [key, file] : s.mic_clips) j.field(key, file);
    j.end_object().end_object();
    j.key("clock").begin_object().field("offset_seconds", s.clock_offset_seconds).end_object();
    j.key("screenshots").begin_object().field("singles", s.screenshot_singles).end_object();
    j.key("profile").begin_object().field("nickname", s.profile.nickname).field("birth_month", s.profile.birth_month).field("birth_day", s.profile.birth_day);
    j.field("colour", s.profile.colour).field("language", s.profile.language).end_object();
    j.key("enhancements").begin_object().field("original", s.original).field("render_scale", s.render_scale).end_object();
    j.end_object();
    return j.text() + "\n";
}

Settings settings_from_json(std::string_view text, std::string* notice) {
    const JsonValue root = parse_json(text);
    if (root.kind != JsonValue::Kind::object) fail("settings: the file must hold a JSON object");
    get_integer(root, "version", 1, "version", 1, 1);
    Settings s;
    if (const JsonValue* l = root.find("layout")) {
        if (l->kind != JsonValue::Kind::object) fail("settings: layout must be an object");
        s.layout.kind = parse_enum(*l, "kind", kKinds, layout_name, s.layout.kind, "layout.kind");
        s.layout.rotation = static_cast<int>(get_integer(*l, "rotation", 0, "layout.rotation"));
        if (s.layout.rotation < 0 || s.layout.rotation > 3) fail("settings: layout.rotation is {}: 0 to 3 quarter turns", s.layout.rotation);
        s.layout.gap = static_cast<int>(get_integer(*l, "gap", 0, "layout.gap"));
        if (s.layout.gap < 0 || s.layout.gap > 128) fail("settings: layout.gap is {}: 0 to 128 pixels", s.layout.gap);
        s.layout.horizontal_top_right = get_bool(*l, "horizontal_top_right", false, "layout.horizontal_top_right");
        s.layout.focus_top = get_bool(*l, "focus_top", false, "layout.focus_top");
        s.layout.single_top = get_bool(*l, "single_top", false, "layout.single_top");
        s.layout.integer_scale = get_bool(*l, "integer_scale", false, "layout.integer_scale");
        s.layout.filter = parse_enum(*l, "filter", kFilters, filter_name, s.layout.filter, "layout.filter");
    }
    if (const JsonValue* w = root.find("window")) {
        if (w->kind != JsonValue::Kind::object) fail("settings: window must be an object");
        s.window_width = static_cast<int>(get_integer(*w, "width", 0, "window.width", 0, 32767));
        s.window_height = static_cast<int>(get_integer(*w, "height", 0, "window.height", 0, 32767));
        s.second_window_width = static_cast<int>(get_integer(*w, "second_width", 0, "window.second_width", 0, 32767));
        s.second_window_height = static_cast<int>(get_integer(*w, "second_height", 0, "window.second_height", 0, 32767));
        auto position = [&](const char* x, const char* y) -> std::optional<Settings::Position> {
            if (!w->find(x) && !w->find(y)) return {};
            if (!w->find(x) || !w->find(y)) fail("settings: window position needs both {} and {}", x, y);
            return Settings::Position{static_cast<int>(get_integer(*w, x, 0, x)), static_cast<int>(get_integer(*w, y, 0, y))};
        };
        s.window_position = position("x", "y");
        s.second_window_position = position("second_x", "second_y");
        s.fullscreen = get_bool(*w, "fullscreen", false, "window.fullscreen");
        s.fullscreen_mode = parse_enum(*w, "fullscreen_mode", kFullscreenModes, fullscreen_mode_name, s.fullscreen_mode, "window.fullscreen_mode");
        s.display = std::clamp(static_cast<int>(get_integer(*w, "display", 0, "window.display")), 0, 15);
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
                if (v.kind != JsonValue::Kind::string || v.string.contains('\0')) fail("settings: buttons.keys.{} must be text (key names separated by commas)", name);
                s.key_overrides[name] = v.string;
            }
        }
        if (const JsonValue* k = b->find("pad")) {
            if (k->kind != JsonValue::Kind::object) fail("settings: buttons.pad must be an object");
            for (const auto& [name, v] : k->object) {
                bool known = false;
                for (u8 i = 0; i < static_cast<u8>(DsButton::Count); ++i) known = known || name == button_name(static_cast<DsButton>(i));
                if (!known) fail("settings: buttons.pad names '{}', which is not a DS button", name);
                if (v.kind != JsonValue::Kind::string || v.string.contains('\0')) fail("settings: buttons.pad.{} must be text (gamepad button names separated by commas)", name);
                s.pad_overrides[name] = v.string;
            }
        }
        s.lid_key = get_str(*b, "lid_key", s.lid_key, "buttons.lid_key");
        s.lid_pad = get_str(*b, "lid_pad", "", "buttons.lid_pad");
        s.blow_pad = get_str(*b, "blow_pad", "", "buttons.blow_pad");
        s.push_to_talk_pad = get_str(*b, "push_to_talk_pad", "", "buttons.push_to_talk_pad");
    }
    if (const JsonValue* t = root.find("touch")) {
        if (t->kind != JsonValue::Kind::object) fail("settings: touch must be an object");
        s.cursor = parse_enum(*t, "cursor", kCursors, cursor_name, s.cursor, "touch.cursor");
        s.cursor_idle_hide_seconds = static_cast<float>(std::clamp(get_num(*t, "cursor_idle_hide_seconds", 3, "touch.cursor_idle_hide_seconds"), 0.0, 3600.0));
        s.confine = parse_enum(*t, "confine", kConfines, confine_name, s.confine, "touch.confine");
        s.pointer_deadzone = static_cast<float>(std::clamp(get_num(*t, "pointer_deadzone", 0.18, "touch.pointer_deadzone"), 0.0, 0.9));
        s.pointer_base_speed = static_cast<float>(std::clamp(get_num(*t, "pointer_base_speed", 55, "touch.pointer_base_speed"), 1.0, 5000.0));
        s.pointer_max_speed = static_cast<float>(std::clamp(get_num(*t, "pointer_max_speed", 520, "touch.pointer_max_speed"), 1.0, 5000.0));
        s.pointer_base_speed = std::min(s.pointer_base_speed, s.pointer_max_speed);
        s.pointer_acceleration = static_cast<float>(std::clamp(get_num(*t, "pointer_acceleration", 2.2, "touch.pointer_acceleration"), 0.2, 8.0));
    }
    if (const JsonValue* a = root.find("audio")) {
        if (a->kind != JsonValue::Kind::object) fail("settings: audio must be an object");
        s.audio_enabled = get_bool(*a, "enabled", true, "audio.enabled");
        s.audio_volume = static_cast<float>(std::clamp(get_num(*a, "volume", 1.0, "audio.volume"), 0.0, 1.0));
        s.audio_latency_ms = static_cast<u32>(get_integer(*a, "latency_ms", 60, "audio.latency_ms", 20, 250));
        s.audio_device = get_str(*a, "device", "", "audio.device");
    }
    if (const JsonValue* m = root.find("microphone")) {
        if (m->kind != JsonValue::Kind::object) fail("settings: microphone must be an object");
        s.mic_enabled = get_bool(*m, "enabled", true, "microphone.enabled");
        s.mic_device = get_str(*m, "device", "", "microphone.device");
        s.mic_gain = static_cast<float>(std::clamp(get_num(*m, "gain", 1.0, "microphone.gain"), 0.0, 16.0));
        s.mic_gate = static_cast<float>(std::clamp(get_num(*m, "gate", 0.0, "microphone.gate"), 0.0, 1.0));
        s.mic_push_to_talk = get_bool(*m, "push_to_talk", true, "microphone.push_to_talk");
        s.mic_push_to_talk_key = get_str(*m, "push_to_talk_key", "V", "microphone.push_to_talk_key");
        s.mic_blow_key = get_str(*m, "blow_key", "B", "microphone.blow_key");
        s.mic_blow_level = static_cast<float>(std::clamp(get_num(*m, "blow_level", 0.5, "microphone.blow_level"), 0.0, 1.0));
        s.mic_diagnostic = get_bool(*m, "diagnostic", false, "microphone.diagnostic");
        if (const JsonValue* c = m->find("clips")) {
            if (c->kind != JsonValue::Kind::object) fail("settings: microphone.clips must be an object (key name: WAV file name)");
            for (const auto& [key, v] : c->object) {
                if (v.kind != JsonValue::Kind::string || v.string.contains('\0')) fail("settings: microphone.clips.{} must be text (a WAV file in data/user/mic)", key);
                const fs::path clip = utf8_path(v.string);
                if (key.empty() || key.contains('\0') || clip.empty() || clip.has_parent_path() || clip.has_root_name() || clip == "." || clip == "..")
                    fail("settings: microphone.clips needs a key and a file name");
                s.mic_clips[key] = v.string;
            }
        }
    }
    if (const JsonValue* c = root.find("clock")) {
        if (c->kind != JsonValue::Kind::object) fail("settings: clock must be an object");
        s.clock_offset_seconds = get_integer(*c, "offset_seconds", 0, "clock.offset_seconds", -(1ll << 53), 1ll << 53);
        // The limits move with this PC's clock, so an offset that was good when it was written can be out of them now: that must not stop the game. A day is left before the end of 2099, or the
        // DS clock would go round to 2000 a second later.
        if (!valid_clock_offset(s.clock_offset_seconds)) {
            const s64 host = host_local_seconds_since_2000();
            s.clock_offset_seconds = std::clamp<s64>(s.clock_offset_seconds, -host, 36525ll * 86400 - 1 - 86400 - host);
            if (notice) *notice = "The clock offset would put the DS clock outside 2000 to 2099. It was changed to the nearest date in that range (Profile, Clock).";
        }
    }
    if (const JsonValue* c = root.find("screenshots")) {
        if (c->kind != JsonValue::Kind::object) fail("settings: screenshots must be an object");
        s.screenshot_singles = get_bool(*c, "singles", false, "screenshots.singles");
    }
    if (const JsonValue* p = root.find("profile")) {
        if (p->kind != JsonValue::Kind::object) fail("settings: profile must be an object");
        s.profile.nickname = get_str(*p, "nickname", s.profile.nickname, "profile.nickname");
        if (s.profile.nickname.empty() || utf16_nickname(s.profile.nickname, 100).size() > 10) fail("settings: profile.nickname '{}' must have 1 to 10 characters", s.profile.nickname);
        s.profile.birth_month = static_cast<int>(get_integer(*p, "birth_month", 1, "profile.birth_month"));
        s.profile.birth_day = static_cast<int>(get_integer(*p, "birth_day", 1, "profile.birth_day"));
        constexpr int kDays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        if (s.profile.birth_month < 1 || s.profile.birth_month > 12 || s.profile.birth_day < 1 || s.profile.birth_day > kDays[s.profile.birth_month - 1])
            fail("settings: profile birthday {}/{} is not a date (month 1-12, then a day of that month)", s.profile.birth_month, s.profile.birth_day);
        s.profile.colour = static_cast<int>(get_integer(*p, "colour", 0, "profile.colour"));
        if (s.profile.colour < 0 || s.profile.colour > 15) fail("settings: profile.colour is {}: 0 to 15", s.profile.colour);
        s.profile.language = static_cast<int>(get_integer(*p, "language", 1, "profile.language"));
        if (s.profile.language < 0 || s.profile.language > 5) fail("settings: profile.language is {}: 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish", s.profile.language);
    }
    if (const JsonValue* e = root.find("enhancements")) {
        if (e->kind != JsonValue::Kind::object) fail("settings: enhancements must be an object");
        s.original = get_bool(*e, "original", true, "enhancements.original");
        s.render_scale = static_cast<int>(get_integer(*e, "render_scale", 1, "enhancements.render_scale", 1, 4));
    }
    return s;
}

Settings settings_load(const fs::path& file, std::string* notice) {
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        if (ec) fail("cannot check {} ({})", display(file), ec.message());
        return Settings{};
    }
    const std::vector<u8> bytes = read_file(file, 1u << 20);
    try {
        return settings_from_json(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), notice);
    } catch (const Failure& f) {
        fail("{}: {} (fix the file or delete it to start from the defaults)", display(file), f.what());
    }
}

void settings_save(const fs::path& file, const Settings& s) {
    std::error_code ec;
    const fs::path temp = fs::path(file).concat(".tmp");
    write_text(temp, settings_to_json(s));
    fs::rename(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        fail("cannot replace {} ({})", display(file), ec.message());
    }
}

}  // namespace ndogs
