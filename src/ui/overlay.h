#pragma once
// The settings overlay (DESIGN.txt section 11): a Dear ImGui window over the game, opened and closed with F1 (or the gamepad's Back + Start), that edits the player's settings
// (ui/settings.h). Pure ImGui and the standard library: no SDL, no Vulkan. Its pages, listed down the left side: Display, Touch, Microphone, Audio, Controls, Profile (the owner and the
// clock), Saves, Enhancements and Advanced.
//
// Threads. `draw` runs on the presenter's thread between ImGui's NewFrame and Render (graphics/overlay_layer.h) and edits a working copy of the settings; everything else is the main
// thread's. They meet under one lock: the main thread hands the overlay the settings as they are (sync) and a status (publish: the guest clock, the meters, the device lists, the save,
// the game files, diagnostics), and takes the edited settings (take_settings) and the player's commands (take_commands: import a save, restart, record a clip or an input script, the
// debug captures). While the overlay is open the game keeps running and sounding but takes no input (the main thread releases what is held and mutes the microphone to it).
//
// Navigation: the mouse; the keyboard and the gamepad through ImGui's navigation (arrows or D-pad, Enter/Space or A to choose, Escape or B to back out); Page Up/Down, Q/E (outside a
// text field) or the shoulder buttons change the page; Escape (outside a popup) or F1 closes. Rebinding: choosing a key's box asks the main thread for the next key or gamepad button
// (capturing, deliver_capture); Escape cancels.

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "ui/settings.h"

namespace ndogs {

// What the main thread shows in the overlay, published a few times a second while it is open.
struct OverlayStatus {
    std::string guest_time;                  // the RTC as the game reads it: "Thursday 2026-12-17 14:03:22"
    std::string guest_time_next;             // the same after a restart, when the offset has been changed; empty otherwise
    std::string host_time;                   // the host's local time, same form
    float mic_level = 0;                     // the meter: the largest sample since the last status, after gain and gate (0..1)
    bool mic_open = false, mic_waiting_for_key = false, mic_recording = false;
    float mic_recorded_seconds = 0;
    std::vector<std::string> audio_devices, mic_devices, displays, gamepads, clip_files;   // clip_files: the WAVs in data/user/mic
    std::string mic_error, audio_error;      // why the recording or the sound device did not open, shown under its choice; empty when nothing failed
    std::string save_file, save_state;       // the .sav in use; "saved 12 s ago", a failure, ...
    std::string game_files;                  // the ROM's verification and the generated code, a few lines
    std::string diagnostics;                 // the Advanced view's live figures, a few lines
    bool recording_script = false;
    std::string script_file;                 // the input script being recorded or last written
    std::string user_folder, debug_folder;
};

enum class OverlayAction : u8 {
    import_save,       // ask for a .sav (the main thread's file dialog), check it, put it in place and restart
    export_save,       // ask where to write a copy of the save
    restart,           // restart the game (the settings that need it take effect)
    quit,
    start_script, stop_script,   // record the input of this session as an input script (tests/README-input-script.txt) in data/user/scripts
    frame_capture,     // F9
    perf_capture,      // F10
    open_user_folder, open_debug_folder,
    record_clip_start, record_clip_stop,   // text: the key the recorded clip is bound to
};
struct OverlayCommand {
    OverlayAction action;
    std::string text;
};

class SettingsOverlay {
public:
    static constexpr int kPages = 9;
    explicit SettingsOverlay(const Settings& initial);

    // ---- the main thread
    bool is_open() const { return open_.load(std::memory_order_relaxed); }
    void set_open(bool open);
    // The settings as they are now (a hotkey changed one, or the overlay's changes were applied): the overlay's working copy follows unless it holds an edit not yet taken.
    void sync(const Settings& settings);
    // The main thread changed a setting itself while the window is open (the second window was closed, a recorded clip got its key): every copy held here gets the change too, or the
    // player's next edit, or one not taken yet, would put the old value back.
    void amend(const std::function<void(Settings&)>& change);
    // The settings the game started with: those that differ in what needs a restart (restart_reason) show the Restart button.
    void set_running(const Settings& running);
    void publish(OverlayStatus status);
    // The settings the player changed since the last call (true), whole.
    bool take_settings(Settings& out);
    std::vector<OverlayCommand> take_commands();
    // A message at the bottom of the window ("The save was exported to ...", or an error).
    void notify(std::string message, bool error = false);
    // Rebinding: while true, the main thread sends the next key ("key:<SDL key name>") or gamepad button ("pad:<SDL gamepad button name>") here; "" cancels.
    bool capturing() const { return capture_active_.load(std::memory_order_relaxed); }
    void deliver_capture(const std::string& source);
    // True while the Microphone page is on screen: its meter needs the device.
    bool showing_microphone() const { return is_open() && microphone_page_.load(std::memory_order_relaxed); }
    // Asks the overlay to close (Escape, B), on the next frame: it may still need the key (a popup closes first).
    void request_back() { back_requested_.store(true, std::memory_order_relaxed); }
    // For tests and screenshots: the page shown next (0..kPages-1).
    void open_page(int page) { requested_page_.store(page, std::memory_order_relaxed); }
    // For tests: start the rebinding of a DS button (0..11 in the Controls page's order: A B X Y L R Start Select Up Down Left Right) as choosing its keyboard (pad false) or
    // gamepad box does. The presenter's thread only, between frames.
    void begin_button_binding(int row, bool pad) { begin_capture(pad ? Capture::Kind::ds_pad : Capture::Kind::ds_key, row); }

    // ---- the presenter's thread, inside an ImGui frame (`scale`: the display's content scale). False when the overlay closed itself (Close, Escape).
    void draw(float scale);

    static const char* page_name(int page);

private:
    struct Capture {
        enum class Kind : u8 { none, ds_key, ds_pad, action_key, action_pad, clip_key } kind = Kind::none;
        int index = 0;
    };
    void page_display();
    void page_touch();
    void page_microphone();
    void page_audio();
    void page_controls();
    void page_profile();
    void page_saves();
    void page_enhancements();
    void page_advanced();
    void footer();
    int footer_rows_ = 1;   // 2 when a restart reason does not fit beside the buttons (measured by the last frame)
    void changed() { dirty_ = true; }
    void command(OverlayAction action, std::string text = {});
    void begin_capture(Capture::Kind kind, int index);
    void apply_capture(const std::string& source);
    void update_pad_quiet();
    // A key or button binding: fixed width in the Controls table; `label` makes it a key-sized chip with the label after it, as the other rows of a page.
    bool binding_button(const char* id, const std::string& shown, Capture::Kind kind, int index, const char* label = nullptr);

    std::atomic<bool> open_{false}, capture_active_{false}, back_requested_{false}, microphone_page_{false};
    std::atomic<int> requested_page_{-1};
    std::mutex lock_;
    // under lock_
    Settings incoming_;
    bool has_incoming_ = false;
    Settings outgoing_;
    bool has_outgoing_ = false;
    Settings running_;
    OverlayStatus status_;
    std::vector<OverlayCommand> commands_;
    std::string message_;
    bool message_error_ = false;
    std::string delivered_capture_;
    bool has_delivered_capture_ = false;
    // the presenter thread's own
    Settings work_;
    Settings running_copy_;
    OverlayStatus shown_;
    std::string shown_message_;
    bool shown_message_error_ = false;
    bool dirty_ = false, was_open_ = false;
    bool was_busy_ = false;     // a popup was open or an item active when the last frame ended
    int pad_quiet_ = 0;         // frames the gamepad still does not work this window (a rebinding)
    bool pad_nav_off_ = false;  // and ImGui's gamepad navigation is off for it
    int clip_file_ = 0;
    int page_ = 0;
    Capture capture_;
    char nickname_[64] = {};
    float gain_at_open_ = 1.0f;
    int offset_days_ = 0, offset_hours_ = 0, offset_minutes_ = 0;
    std::string clip_key_ = "1";
    bool confirm_defaults_ = false;
    float scale_ = 1.0f;
};

// The overlay's look (colours, rounding, spacing), applied once to the current ImGui context; `scale` is the display's content scale.
void apply_overlay_style(float scale);

}  // namespace ndogs
