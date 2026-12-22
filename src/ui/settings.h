#pragma once
// The player's settings (DESIGN.txt sections 9, 13 and 14): what the overlay (step 5 phase 3) edits and what persists in data/user/settings.json. Everything here has a default, a file
// that is missing or has fields missing is fine, and a field of the wrong kind is an error naming it (settings that silently revert would hide a typo). Pure: no SDL.

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "ui/buttons.h"
#include "ui/layout.h"

namespace ndogs {

enum class CursorStyle : u8 { stylus, crosshair, arrow, system, none };
enum class Confine : u8 { never, held, always };
enum class FullscreenMode : u8 { borderless, exclusive };

// The extra actions a key or a gamepad button can be bound to besides the DS's buttons (the overlay's Controls page).
enum class ExtraAction : u8 { lid, blow, push_to_talk, Count };
const char* extra_action_name(ExtraAction a);   // "lid", "blow", "push_to_talk"

// The owner profile the synthesised firmware carries (DESIGN.txt section 11; system/firmware.h). The game reads it at power on: a change applies at the next start.
struct ProfileSettings {
    std::string nickname = "Player";   // UTF-8, up to 10 characters
    int birth_month = 1, birth_day = 1;
    int colour = 0;                    // 0..15, the DS's favourite colours
    int language = 1;                  // 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish
};

struct Settings {
    LayoutSettings layout;
    // The window: 0 means the default size for the layout (twice the content, within the desktop).
    int window_width = 0, window_height = 0;
    int second_window_width = 0, second_window_height = 0;
    struct Position { int x, y; };
    std::optional<Position> window_position, second_window_position;
    bool fullscreen = false;
    FullscreenMode fullscreen_mode = FullscreenMode::borderless;
    int display = 0;                   // the monitor the window opens on (0 the primary, else SDL's order)
    bool vsync = true;
    // Buttons. Keyboard: a preset ("labels": the arrows and Z X A S, "positional": WASD and IJKL as the DS's diamond) plus per-button overrides (key names, comma separated, as SDL names them).
    // Gamepad: "positional" puts DS A on the east face button as on the DS, "labels" follows the printed letters.
    std::string keyboard_layout = "labels";
    std::string gamepad_layout = "positional";
    std::map<std::string, std::string> key_overrides;
    // Gamepad overrides: DS button name -> comma separated SDL gamepad button names (SDL_GetGamepadStringForButton: "a" south, "b" east, "x" west, "y" north, "leftshoulder", ...).
    std::map<std::string, std::string> pad_overrides;
    // The extra actions: a key (SDL key name, "" none) and a gamepad button ("" none) each. The lid's key defaults to F4; blow and push-to-talk keys are the microphone's below.
    std::string lid_key = "F4";
    std::string lid_pad, blow_pad, push_to_talk_pad;
    bool left_stick_dpad = true;
    // Touch.
    CursorStyle cursor = CursorStyle::stylus;
    float cursor_idle_hide_seconds = 3.0f;   // 0: never hides
    Confine confine = Confine::held;
    float pointer_deadzone = 0.18f;
    float pointer_base_speed = 55.0f;        // screen pixels a second at the edge of the dead zone
    float pointer_max_speed = 520.0f;        // at full deflection
    float pointer_acceleration = 2.2f;       // the exponent of the ramp between the two
    // Audio: off, the volume (0..1) and the latency the output steers to (milliseconds of mixer output kept in its ring).
    bool audio_enabled = true;
    float audio_volume = 1.0f;
    u32 audio_latency_ms = 60;
    std::string audio_device;                // empty: the default output device; else a part of a device's name
    // Microphone (DESIGN.txt section 15). The device opens only while the game samples it (and, with push_to_talk, only while that key is held). `gain` is the input gain, `gate` the noise gate
    // (blocks of 10 ms below that fraction of full scale read as silence, 0 is off), `blow_level` the blow action's level. Keys are SDL key names. `clips` binds a key to a WAV file in data/user/mic/.
    bool mic_enabled = true;
    std::string mic_device;                  // empty: the default recording device; else a part of a device's name
    float mic_gain = 1.0f;
    float mic_gate = 0.0f;
    bool mic_push_to_talk = true;    // on by default: the game samples from its first kennel scene on (DESIGN.txt section 15)
    std::string mic_push_to_talk_key = "V";
    std::string mic_blow_key = "B";
    float mic_blow_level = 0.5f;
    std::map<std::string, std::string> mic_clips;
    bool mic_diagnostic = false;             // write data/user/mic-diagnostic.json at exit (no audio)
    // The RTC (clock offset in seconds added to the host clock).
    s64 clock_offset_seconds = 0;
    bool screenshot_singles = false;         // F12 also writes each screen alone
    ProfileSettings profile;
    // Enhancements (DESIGN.txt section 12): the Original switch turns every one of them off.
    bool original = true;
    int render_scale = 1;                    // the internal resolution of the 3D image: 1 native (256x192) to 4 (1024x768); only with original off
};

// The internal resolution in effect: 1 while the Original switch is on.
inline int effective_render_scale(const Settings& s) { return s.original ? 1 : s.render_scale; }

// The DS's 16 favourite colours (GBATEK, DS Firmware User Settings), for the overlay: a name and an sRGB colour (0xRRGGBB).
const char* profile_colour_name(int colour);
u32 profile_colour_rgb(int colour);
const char* profile_language_name(int language);
// The settings that differ between `a` and `b` in a way that needs the game restarted to take effect (the owner profile, and the clock, which a DS's owner sets while no game runs): empty when none.
std::string restart_reason(const Settings& running, const Settings& wanted);
// UTF-8 to the firmware's UTF-16 (at most `limit` characters; what cannot be shown becomes '?').
std::u16string utf16_nickname(const std::string& utf8, size_t limit);
// The SDL names of the gamepad's buttons a DS button is on by default, for the overlay (comma separated).
std::string default_pad_names(const std::string& gamepad_layout, DsButton button);
std::string pad_names_for(const Settings& settings, DsButton button);

// The defaults for a keyboard preset: DS button -> comma separated SDL key names.
std::string default_key_names(const std::string& keyboard_layout, DsButton button);
// The key names that drive `button` now (the override or the preset).
std::string key_names_for(const Settings& settings, DsButton button);
// The names in a binding (keys or gamepad buttons, comma separated). The two keys with a comma in their own name ("," and "Keypad ,") are bound alone.
std::vector<std::string> binding_names(const std::string& list);

std::string settings_to_json(const Settings& settings);
// `notice`: what was changed to make a value usable that was good when it was written (the clock offset, whose limits move with the clock), for the player; untouched when nothing was.
Settings settings_from_json(std::string_view text, std::string* notice = nullptr);
Settings settings_load(const std::filesystem::path& file, std::string* notice = nullptr);   // missing file: the defaults
void settings_save(const std::filesystem::path& file, const Settings& settings);   // atomic (a temporary file moved over it)

const char* cursor_name(CursorStyle style);
const char* confine_name(Confine confine);
const char* fullscreen_mode_name(FullscreenMode mode);

}  // namespace ndogs
