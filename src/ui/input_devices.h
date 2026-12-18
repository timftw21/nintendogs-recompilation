#pragma once
// The host's input devices (DESIGN.txt sections 9 and 10): the keyboard bindings and the gamepads, as SDL3 reports them, reduced to the DS's buttons (ui/buttons.h) and the controller
// pointer's inputs. SDL is used here and in ui/play_app.cpp only.

#include <SDL3/SDL.h>

#include <array>
#include <map>
#include <vector>

#include "ui/buttons.h"
#include "ui/settings.h"

namespace ndogs {

class KeyMap {
public:
    // Builds the table from the settings' key names; a name SDL does not know is an error naming the button and the key.
    void configure(const Settings& settings);
    // The DS buttons a scancode drives (a mask), 0 for a key nothing is bound to.
    u16 buttons_for(SDL_Scancode scancode) const;

private:
    std::map<SDL_Scancode, u16> table_;
};

// The open gamepads: their buttons as DS buttons, and the pointer's stick, press and centre.
class Gamepads {
public:
    // The layout and the overrides (settings.json, buttons.pad and the actions' pad buttons); a gamepad button name SDL does not know is an error naming it.
    void configure(const Settings& settings);
    // An extra action's gamepad button is held on any pad.
    bool action_held(ExtraAction action) const;
    void open_all();
    void close_all();
    void added(SDL_JoystickID id);
    void removed(SDL_JoystickID id);
    // The DS buttons held on any pad now (polled: the pads' state is small and changes between events do not matter at this rate).
    u16 buttons() const;
    // The right stick (-1..1, y down), whether a trigger is held (the stylus press), and whether R3 was pressed since the last call (recentre).
    void pointer(float& x, float& y, bool& press);
    bool take_centre();
    bool any() const { return !pads_.empty(); }
    void on_button(SDL_JoystickID id, SDL_GamepadButton button, bool down);
    std::string describe() const;

private:
    std::vector<std::pair<SDL_JoystickID, SDL_Gamepad*>> pads_;
    Settings settings_;
    struct Override {
        u16 button;
        std::vector<SDL_GamepadButton> buttons;
    };
    std::vector<Override> overrides_;
    std::array<std::vector<SDL_GamepadButton>, static_cast<size_t>(ExtraAction::Count)> actions_;
    bool centre_ = false;
};

// Key and button names for messages.
const char* gamepad_layout_description(const std::string& layout);

}  // namespace ndogs
