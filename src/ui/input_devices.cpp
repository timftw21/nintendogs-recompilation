#include "ui/input_devices.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "common/file.h"

namespace ndogs {

namespace {

std::vector<std::string> split_names(const std::string& list) {
    if (list == ",") return {list};   // SDL's name for the comma key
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

u16 face_button_for(SDL_Gamepad* pad, SDL_GamepadButton physical, const std::string& layout) {
    if (layout != "labels") {
        // Positional: the DS's diamond on the pad's own: east is A, south B, north X, west Y.
        switch (physical) {
            case SDL_GAMEPAD_BUTTON_EAST: return button_bit(DsButton::A);
            case SDL_GAMEPAD_BUTTON_SOUTH: return button_bit(DsButton::B);
            case SDL_GAMEPAD_BUTTON_NORTH: return button_bit(DsButton::X);
            case SDL_GAMEPAD_BUTTON_WEST: return button_bit(DsButton::Y);
            default: return 0;
        }
    }
    // Labels: the letter printed on the button when it is A, B, X or Y; the other families' symbols count as the Xbox position they sit in (cross is A, circle B, square X, triangle Y).
    switch (SDL_GetGamepadButtonLabel(pad, physical)) {
        case SDL_GAMEPAD_BUTTON_LABEL_A: return button_bit(DsButton::A);
        case SDL_GAMEPAD_BUTTON_LABEL_B: return button_bit(DsButton::B);
        case SDL_GAMEPAD_BUTTON_LABEL_X: return button_bit(DsButton::X);
        case SDL_GAMEPAD_BUTTON_LABEL_Y: return button_bit(DsButton::Y);
        default: break;
    }
    switch (physical) {
        case SDL_GAMEPAD_BUTTON_SOUTH: return button_bit(DsButton::A);
        case SDL_GAMEPAD_BUTTON_EAST: return button_bit(DsButton::B);
        case SDL_GAMEPAD_BUTTON_WEST: return button_bit(DsButton::X);
        case SDL_GAMEPAD_BUTTON_NORTH: return button_bit(DsButton::Y);
        default: return 0;
    }
}

}  // namespace

void KeyMap::configure(const Settings& settings) {
    table_.clear();
    for (u8 i = 0; i < static_cast<u8>(DsButton::Count); ++i) {
        const DsButton button = static_cast<DsButton>(i);
        for (const std::string& name : split_names(key_names_for(settings, button))) {
            SDL_Scancode code = SDL_GetScancodeFromName(name.c_str());
            if (code == SDL_SCANCODE_UNKNOWN) code = SDL_GetScancodeFromKey(SDL_GetKeyFromName(name.c_str()), nullptr);
            if (code == SDL_SCANCODE_UNKNOWN) fail("the key '{}' bound to the DS button {} is not a key name SDL knows (settings.json, buttons.keys; the names are the ones printed on the keys: Return, Backspace, Left, Space, A)", name, button_name(button));
            table_[code] |= button_bit(button);
        }
    }
}

u16 KeyMap::buttons_for(SDL_Scancode scancode) const {
    const auto it = table_.find(scancode);
    return it == table_.end() ? 0 : it->second;
}

void Gamepads::open_all() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    for (int i = 0; ids && i < count; ++i) added(ids[i]);
    SDL_free(ids);
}

void Gamepads::close_all() {
    for (const auto& pad : pads_) SDL_CloseGamepad(pad.second);
    pads_.clear();
}

void Gamepads::added(SDL_JoystickID id) {
    for (const auto& p : pads_)
        if (p.first == id) return;
    if (SDL_Gamepad* pad = SDL_OpenGamepad(id)) pads_.emplace_back(id, pad);
}

void Gamepads::removed(SDL_JoystickID id) {
    for (size_t i = 0; i < pads_.size(); ++i)
        if (pads_[i].first == id) {
            SDL_CloseGamepad(pads_[i].second);
            pads_.erase(pads_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
}

void Gamepads::configure(const Settings& settings) {
    settings_ = settings;
    overrides_.clear();
    auto parse = [](const std::string& list, const char* what) {
        std::vector<SDL_GamepadButton> out;
        for (const std::string& name : split_names(list)) {
            const SDL_GamepadButton b = SDL_GetGamepadButtonFromString(name.c_str());
            if (b == SDL_GAMEPAD_BUTTON_INVALID) fail("the gamepad button '{}' ({}) is not a name SDL knows (settings.json, buttons: a, b, x, y for south, east, west, north; back, start, leftshoulder, rightshoulder, leftstick, rightstick, dpup, dpdown, dpleft, dpright, misc1, paddle1-4)", name, what);
            out.push_back(b);
        }
        return out;
    };
    for (const auto& [name, list] : settings.pad_overrides)
        for (u8 i = 0; i < static_cast<u8>(DsButton::Count); ++i)
            if (name == button_name(static_cast<DsButton>(i))) overrides_.push_back({button_bit(static_cast<DsButton>(i)), parse(list, name.c_str())});
    actions_[static_cast<int>(ExtraAction::lid)] = parse(settings.lid_pad, "lid_pad");
    actions_[static_cast<int>(ExtraAction::blow)] = parse(settings.blow_pad, "blow_pad");
    actions_[static_cast<int>(ExtraAction::push_to_talk)] = parse(settings.push_to_talk_pad, "push_to_talk_pad");
}

bool Gamepads::action_held(ExtraAction a) const {
    for (const auto& [id, pad] : pads_) {
        (void)id;
        for (SDL_GamepadButton b : actions_[static_cast<int>(a)])
            if (SDL_GetGamepadButton(pad, b)) return true;
    }
    return false;
}

u16 Gamepads::buttons() const {
    u16 mask = 0;
    u16 overridden = 0;
    for (const Override& o : overrides_) overridden |= o.button;
    for (const auto& [id, pad] : pads_) {
        (void)id;
        u16 pad_mask = 0;
        for (const Override& o : overrides_)
            for (SDL_GamepadButton b : o.buttons)
                if (SDL_GetGamepadButton(pad, b)) pad_mask |= o.button;
        u16 defaults = 0;
        for (SDL_GamepadButton b : {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH})
            if (SDL_GetGamepadButton(pad, b)) defaults |= face_button_for(pad, b, settings_.gamepad_layout);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START)) defaults |= button_bit(DsButton::Start);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK)) defaults |= button_bit(DsButton::Select);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) defaults |= button_bit(DsButton::L);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) defaults |= button_bit(DsButton::R);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP)) defaults |= button_bit(DsButton::Up);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN)) defaults |= button_bit(DsButton::Down);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) defaults |= button_bit(DsButton::Left);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) defaults |= button_bit(DsButton::Right);
        mask |= pad_mask | (defaults & static_cast<u16>(~overridden));   // an overridden button is on its own buttons only
        if (settings_.left_stick_dpad) {
            const float lx = static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX)) / 32767.0f, ly = static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY)) / 32767.0f;
            if (std::sqrt(lx * lx + ly * ly) > 0.55f) {
                if (lx < -0.4f) mask |= button_bit(DsButton::Left);
                if (lx > 0.4f) mask |= button_bit(DsButton::Right);
                if (ly < -0.4f) mask |= button_bit(DsButton::Up);
                if (ly > 0.4f) mask |= button_bit(DsButton::Down);
            }
        }
    }
    return mask;
}

void Gamepads::pointer(float& x, float& y, bool& press) {
    x = y = 0;
    press = false;
    for (const auto& [id, pad] : pads_) {
        (void)id;
        const float rx = static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX)) / 32767.0f, ry = static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY)) / 32767.0f;
        if (rx * rx + ry * ry > x * x + y * y) x = rx, y = ry;
        if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 16000 || SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 16000) press = true;
    }
}

void Gamepads::on_button(SDL_JoystickID, SDL_GamepadButton button, bool down) {
    if (down && button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) centre_ = true;
}

bool Gamepads::take_centre() {
    const bool c = centre_;
    centre_ = false;
    return c;
}

std::string Gamepads::describe() const {
    std::string out;
    for (const auto& [id, pad] : pads_) {
        (void)id;
        const char* name = SDL_GetGamepadName(pad);
        out += std::format("{}{}", out.empty() ? "" : ", ", name ? name : "a gamepad");
    }
    return out.empty() ? "none" : out;
}

const char* gamepad_layout_description(const std::string& layout) {
    return layout == "labels" ? "face buttons by their printed letters" : "face buttons by position (east is A, as on the DS)";
}

}  // namespace ndogs
