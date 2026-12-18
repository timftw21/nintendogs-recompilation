#pragma once
// The player's settings (DESIGN.txt sections 9, 13 and 14): what the overlay (step 5 phase 3) edits and what persists in data/user/settings.json. Everything here has a default, a file
// that is missing or has fields missing is fine, and a field of the wrong kind is an error naming it (settings that silently revert would hide a typo). Pure: no SDL.

#include <filesystem>
#include <map>
#include <string>

#include "common/bytes.h"
#include "ui/buttons.h"
#include "ui/layout.h"

namespace ndogs {

enum class CursorStyle : u8 { stylus, crosshair, arrow, system, none };
enum class Confine : u8 { never, held, always };

struct Settings {
    LayoutSettings layout;
    // The window: 0 means the default size for the layout (twice the content, within the desktop).
    int window_width = 0, window_height = 0;
    int second_window_width = 0, second_window_height = 0;
    bool fullscreen = false;
    bool vsync = true;
    // Buttons. Keyboard: a preset ("labels": the arrows and Z X A S, "positional": WASD and IJKL as the DS's diamond) plus per-button overrides (key names, comma separated, as SDL names them).
    // Gamepad: "positional" puts DS A on the east face button as on the DS, "labels" follows the printed letters.
    std::string keyboard_layout = "labels";
    std::string gamepad_layout = "positional";
    std::map<std::string, std::string> key_overrides;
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
};

// The defaults for a keyboard preset: DS button -> comma separated SDL key names.
std::string default_key_names(const std::string& keyboard_layout, DsButton button);
// The key names that drive `button` now (the override or the preset).
std::string key_names_for(const Settings& settings, DsButton button);

std::string settings_to_json(const Settings& settings);
Settings settings_from_json(std::string_view text);
Settings settings_load(const std::filesystem::path& file);   // missing file: the defaults
void settings_save(const std::filesystem::path& file, const Settings& settings);   // atomic (a temporary file moved over it)

const char* cursor_name(CursorStyle style);
const char* confine_name(Confine confine);

}  // namespace ndogs
