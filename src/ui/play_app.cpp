// nintendogs: the window, the input and the threads (play_app.h).

#include "ui/play_app.h"

#include <volk.h>

#define NO_SDL_VULKAN_TYPEDEFS 1
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <print>
#include <set>
#include <thread>

#include "common/file.h"
#include "common/frame_list.h"
#include "common/input_script.h"
#include "common/json.h"
#include "common/local_time.h"
#include "cpu/dispatch.h"
#include "graphics/overlay_layer.h"
#include "graphics/png.h"
#include "graphics/present_ring.h"
#include "graphics/presenter.h"
#include "system/live_input.h"
#include "system/devices.h"
#include "system/host.h"
#include "system/machine.h"
#include "system/pacer.h"
#include "system/run.h"
#include "system/save_file.h"
#include "ui/audio_output.h"
#include "ui/input_devices.h"
#include "ui/mic_capture.h"
#include "ui/mic_sdl.h"
#include "system/audio_wav.h"
#include "system/mic.h"
#include "ui/layout.h"
#include "ui/overlay.h"
#include "ui/pointer.h"
#include "ui/pen_track.h"
#include "ui/play_end.h"
#include "ui/settings.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace ndogs {

namespace {

// CPU seconds (kernel plus user) the calling thread has used: the measure of how busy each thread is (play.json).
double thread_cpu_seconds() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    auto seconds = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
    return seconds(kernel) + seconds(user);
#else
    return 0;
#endif
}

// The same for another thread (F10's load figures).
double thread_cpu_seconds_of(void* handle) {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!handle || !GetThreadTimes(static_cast<HANDLE>(handle), &created, &exited, &kernel, &user)) return 0;
    auto seconds = [](FILETIME f) { return static_cast<double>((static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
    return seconds(kernel) + seconds(user);
#else
    (void)handle;
    return 0;
#endif
}

std::string time_stamp() {
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tm);
    return stamp;
}

std::string civil_text(s64 seconds_since_2000) {
    constexpr const char* kDays[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    const CivilTime c = civil_from_seconds_since_2000(seconds_since_2000);
    return std::format("{} {:04}-{:02}-{:02} {:02}:{:02}:{:02}", kDays[c.weekday], c.year, c.month, c.day, c.hour, c.minute, c.second);
}

// The input script's names of the DS buttons (tests/README-input-script.txt).
constexpr const char* kScriptButtons[12] = {"a", "b", "select", "start", "right", "left", "up", "down", "r", "l", "x", "y"};

constexpr u64 kCyclesPerFrame = 263ull * 2130ull;

struct Win {
    SDL_Window* window = nullptr;
    SDL_WindowID id = 0;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    int pw = 0, ph = 0;      // client size in pixels
    float sx = 1, sy = 1;    // pixels per SDL window unit
    Layout layout;
};

// What the presenter thread needs to know about one window (written by the main thread under the lock).
struct SharedWindow {
    bool active = false;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    PresentScene scene;
    int pw = 0, ph = 0;
    bool vsync = true;
    int target = 0;      // the presenter's own handle once it has added the window
};

VkSurfaceKHR make_surface(VkInstance instance, void* user) {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(user), instance, nullptr, &surface)) fail("SDL could not create the window's Vulkan surface: {}", SDL_GetError());
    return surface;
}

u64 fnv_screen(const std::vector<u32>& image) {
    u64 h = 0xCBF29CE484222325ull;
    for (u32 p : image)
        for (int shift : {0, 8, 16}) h = (h ^ ((p >> shift) & 0xFF)) * 0x100000001B3ull;
    return h;
}

LayoutKind parse_kind(const std::string& s) {
    for (LayoutKind k : {LayoutKind::vertical, LayoutKind::horizontal, LayoutKind::focus, LayoutKind::single, LayoutKind::separate})
        if (s == layout_name(k)) return k;
    fail("--layout '{}': vertical, horizontal, focus, single or separate", s);
}

class App {
public:
    App(const InstallPaths& paths, const PlayArgs& args) : paths_(paths), args_(args), pad_ptr_(Settings{}) {}
    int run();

private:
    // ---- setup and teardown
    void init_settings();
    void init_video();
    void create_window(int slot);
    void destroy_window(int slot);
    void remember_window(int slot);
    void remember_display();
    void sync_windows();
    void start_threads();
    void stop_threads();
    void write_report(int code);
    // ---- the loop
    void handle(const SDL_Event& e);
    void tick();
    void key_event(const SDL_KeyboardEvent& k);
    void hotkey(SDL_Scancode code, SDL_Keymod mod);
    int slot_of(SDL_WindowID id) const;
    void pointer_down(int source, int slot, float wx, float wy, s64 ns);
    void pointer_move(int source, int slot, float wx, float wy, s64 ns);
    void pointer_up(int source, s64 ns);
    void stylus_set(int source, bool down, float x, float y, s64 ns);
    void push_buttons(s64 ns);
    void release_input(s64 ns);
    void update_confinement();
    void relayout();
    static bool SDLCALL live_resize(void* app, SDL_Event* e);
    void publish_scene();
    void save_settings();
    void update_title();
    void request_screenshot();
    void write_screenshots();
    void write_script_captures();
    void inject_step();
    void finish_frame_hashes();
    s64 host_ns(const SDL_Event& e) const { return static_cast<s64>(e.common.timestamp) + sdl_offset_; }

    // ---- state
    const InstallPaths& paths_;
    PlayArgs args_;
    Settings settings_, saved_settings_;
    fs::path settings_path_, save_file_, shot_dir_;
    bool script_mode_ = false, inject_mode_ = false;
    Win wins_[2];
    KeyMap keymap_;
    Gamepads pads_;
    ControllerPointer pad_ptr_;
    std::array<bool, SDL_SCANCODE_COUNT> held_keys_{};
    u16 key_buttons_ = 0, pad_buttons_ = 0, sent_buttons_ = 0;
    bool lid_closed_ = false, sent_lid_ = false, buttons_sent_once_ = false;
    struct Stylus {
        bool down = false;
        int source = 0;   // 1 mouse, 2 finger, 3 pen, 4 controller
        int slot = 1;
        float x = 0, y = 0;
        StylusHandover sent;
    } stylus_;
    SDL_FingerID finger_ = 0;
    SDL_TouchID touch_ = 0;
    SDL_PenID pen_ = 0;
    bool retry_pen_ = false, retry_buttons_ = false;
    bool pad_pressing_ = false, wait_pad_release_ = false;
    int hover_slot_ = -1;                 // the window the mouse is over
    float hover_wx_ = 0, hover_wy_ = 0;   // and where (pixels)
    bool hover_over_bottom_ = false;
    s64 last_pointer_ns_ = 0;
    bool pad_pointer_active_ = false;
    s64 sdl_offset_ = 0;
    s64 last_tick_ns_ = 0, last_title_ns_ = 0, last_publish_ns_ = 0;
    u64 last_title_vblanks_ = 0;
    bool fullscreen_ = false;
    // the shared machinery
    LiveInput live_;
    Pacer pacer_;
    std::unique_ptr<PresentRing> ring_;
    std::unique_ptr<Presenter> presenter_;
    std::optional<SaveLock> save_lock_;   // from before the save is read until it has been written for the last time
    std::unique_ptr<SaveWriter> saver_;
    SaveWriter::Stats save_stats_;
    std::thread presenter_thread_, emu_thread_;
    std::vector<Presenter::View> views_;   // the presenter thread's, reserved before it starts
    std::atomic<bool> quit_{false}, presenter_quit_{false}, emu_done_{false};
    std::mutex machine_lock_;
    Machine* machine_ = nullptr;   // while the machine exists (booted to finished), under machine_lock_
    int emu_code_ = 0;
    double emu_cpu_s_ = 0, presenter_cpu_s_ = 0, main_cpu_s_ = 0, wall_s_ = 0;   // thread CPU time, at the end of each thread
    s64 run_start_ns_ = 0;
    std::string emu_error_, emu_report_, presenter_error_;
    std::mutex shared_lock_;
    std::condition_variable shared_cv_;
    SharedWindow shared_[2];
    std::atomic<u64> scene_version_{1};
    std::atomic<bool> screenshot_requested_{false};
    std::mutex capture_lock_;
    std::vector<ScreenCapture> captures_;
    struct WindowShot {
        u64 frame;
        int target;
        WindowCapture capture;
    };
    std::vector<WindowShot> window_shots_;
    std::set<u64> shot_frames_, screen_frames_;
    std::vector<ScreenCapture> screen_shots_;
    std::mutex hash_lock_;
    std::vector<std::array<u64, 3>> hashes_;   // frame, top, bottom
    bool vsync_ = true;
    std::set<u64> shot_at_;
    std::deque<std::pair<u64, SDL_Scancode>> press_keys_;   // --press-keys
    std::deque<std::string> press_key_names_;
    // injection
    input_script::Script inject_script_;
    size_t inject_next_ = 0;
    input_script::Event inject_state_;
    bool inject_pen_ = false;
    float inject_pen_x_ = -1, inject_pen_y_ = -1;
    // The stamping jitter of the injected events: each scripted event's due virtual time waits in the queue until the live event it makes is stamped; the difference is the jitter.
    std::deque<u64> inject_due_;
    struct Jitter {
        u64 count = 0;
        double sum = 0, min = 0, max = 0;   // master clock cycles, stamped minus scripted
    } jitter_;
    // While a script is injected, the host's own input (a person using the machine: the mouse over the window, keys, a gamepad, a focus change) would mix with the script's events and
    // could move or lift the injected stylus: it is ignored and counted. The injected events carry kInjectedId as their device.
    static constexpr Uint32 kInjectedId = 0x4E44494Au;   // "NDIJ"
    u64 ignored_host_input_ = 0, ignored_focus_losses_ = 0;
    bool foreign_input(const SDL_Event& e) const;
    void note_injected(const LiveEvent& e);
    PlayHooks hooks_;
    AudioOutput audio_;
    std::string audio_error_;   // why there is no sound though the settings want it, for the overlay
    // The microphone (DESIGN.txt section 15): the capture (main thread opens and closes the device), the keys, and the machine's Mic once it exists.
    std::unique_ptr<MicCapture> mic_;
    // Access to the machine and its microphone ends when the emulation thread calls finished().
    float blow_level_ = 0.5f;   // under machine_lock_
    std::string recording_key_;
    void send_blow();
    std::vector<std::shared_ptr<const MicClip>> clip_bank_;
    std::vector<std::pair<SDL_Scancode, int>> clip_keys_;
    SDL_Scancode ptt_key_ = SDL_SCANCODE_UNKNOWN, blow_key_ = SDL_SCANCODE_UNKNOWN;
    bool ptt_down_ = false;
    int mic_indicator_ = 0;
    bool blow_indicator_ = false;
    std::string mic_diagnostic_file_;
    void init_mic();
    void configure_mic();
    void write_mic_diagnostic();
    u64 game_aux_conversions_ = 0, game_aux_clipped_ = 0, game_aux_amp_off_ = 0;   // taken when the machine finishes
    void mic_key(const SDL_KeyboardEvent& k);
    void rebuild_clip_bank();
    void resolve_action_keys();
    bool key_blow_ = false, key_ptt_ = false, pad_blow_ = false, pad_ptt_ = false, pad_lid_ = false;
    SDL_Scancode lid_key_ = SDL_SCANCODE_UNKNOWN;

    // ---- the settings overlay (DESIGN.txt section 11)
    std::unique_ptr<SettingsOverlay> overlay_;
    std::unique_ptr<OverlayLayer> overlay_layer_;
    bool overlay_was_open_ = false, overlay_page_opened_ = false;
    struct {
        s64 opened_ns = 0;
        u64 opened_vblank = 0, last_open_vblank = 0;
        double held_ms = 0;
        bool closed = false;
    } overlay_test_;   // --overlay-page with --overlay-hold
    Settings running_settings_;   // as the game started: the owner profile and the clock need a restart
    s64 last_status_ns_ = 0, last_lists_ns_ = 0;
    std::vector<std::string> audio_devices_, mic_devices_, displays_, clip_files_;
    bool overlay_input(const SDL_Event& e);
    bool overlay_open() const { return overlay_ && overlay_->is_open(); }
    void open_overlay();
    void close_overlay();
    void overlay_tick(s64 now);
    void publish_overlay_status(s64 now);
    void apply_settings(const Settings& next);
    // The internal resolution for the composer: --scale, else 1 in script mode (deterministic tests), else the settings' (1 while Original is on).
    u32 render_scale() const { return args_.scale > 0 ? static_cast<u32>(args_.scale) : script_mode_ ? 1u : static_cast<u32>(effective_render_scale(settings_)); }
    void apply_window_mode();
    void overlay_command(const OverlayCommand& c);
    void notify(const std::string& message, bool error = false);
    void tell_player(const std::string& text);
    // Restart (the owner profile, an imported save) and the save dialogs. The file dialog answers on its own thread.
    bool restart_ = false;
    fs::path import_save_;
    // SDL can complete the dialog on another thread, even after the window has closed.
    struct DialogResult { std::string path, error; };
    std::future<DialogResult> dialog_;
    int dialog_kind_ = 0;   // 1 import, 2 export
    void show_save_dialog(int kind);
    void dialog_tick();
    // The debug captures: F9 (the emulation thread writes it) and F10 (a thread of its own samples the emulation thread for 5 s).
    fs::path debug_dir_;
    std::atomic<u32> frame_capture_request_{0};
    std::atomic<s32> debug_pixel_{-1};
    std::thread perf_thread_;
    std::atomic<bool> perf_running_{false}, perf_abort_{false};
    bool perf_pending_ = false;
    std::mutex perf_lock_;
    std::string perf_done_, perf_error_;
    void request_frame_capture();
    void start_perf_capture();
    void debug_tick();
    // Recording the session's input as an input script (the Advanced view).
    bool recording_script_ = false;
    std::string script_text_;
    fs::path script_file_;
    PenTrack recorded_pen_;
    std::vector<std::pair<u64, std::string>> recorded_events_;
    u16 script_buttons_ = 0;
    bool script_lid_ = false, script_pen_ = false;
    int script_x_ = -1, script_y_ = -1;
    void start_script();
    void stop_script();
    void script_line(s64 ns, std::string line, bool pen = false);
};

int App::slot_of(SDL_WindowID id) const {
    for (int i = 0; i < 2; ++i)
        if (wins_[i].window && wins_[i].id == id) return i;
    return -1;
}

void App::init_settings() {
    settings_path_ = args_.settings_file.empty() ? fs::path("data/user/settings.json") : utf8_path(args_.settings_file);
    std::string notice;
    settings_ = saved_settings_ = settings_load(settings_path_, &notice);
    LayoutSettings& l = settings_.layout;
    if (!args_.layout.empty()) l.kind = parse_kind(args_.layout);
    if (args_.rotation >= 0) l.rotation = args_.rotation;
    if (args_.gap >= 0) l.gap = args_.gap;
    if (args_.swap >= 0) l.focus_top = l.single_top = l.horizontal_top_right = args_.swap != 0;
    if (args_.integer_scale >= 0) l.integer_scale = args_.integer_scale != 0;
    if (!args_.filter.empty()) {
        if (args_.filter == "nearest") l.filter = ScreenFilter::nearest;
        else if (args_.filter == "sharp") l.filter = ScreenFilter::sharp_bilinear;
        else if (args_.filter == "bilinear") l.filter = ScreenFilter::bilinear;
        else fail("--filter '{}': nearest, sharp or bilinear", args_.filter);
    }
    if (args_.vsync >= 0) settings_.vsync = args_.vsync != 0;
    if (args_.screenshot_singles) settings_.screenshot_singles = true;
    if (args_.width > 0) settings_.window_width = args_.width, settings_.window_height = args_.height;
    vsync_ = settings_.vsync;
    if (script_mode_) vsync_ = false;   // every frame is presented as it comes: no monitor in the loop
    fullscreen_ = settings_.fullscreen && !script_mode_;
    pad_ptr_.configure(settings_);
    pads_.configure(settings_);
    save_file_ = args_.save_file.empty() ? fs::path("data/user/save/nintendogs.sav") : utf8_path(args_.save_file);
    shot_dir_ = args_.shot_dir.empty() ? fs::path("data/user/screenshots") : utf8_path(args_.shot_dir);
    running_settings_ = settings_;
    debug_dir_ = paths_.local / "debug";
    overlay_ = std::make_unique<SettingsOverlay>(settings_);
    if (!notice.empty()) notify(notice);
}

void App::save_settings() {
    if (args_.no_save_settings || script_mode_ || inject_mode_) return;
    try {
        // Command-line overrides apply only to this run.
        Settings s = settings_;
        const LayoutSettings& old = saved_settings_.layout;
        if (!args_.layout.empty()) s.layout.kind = old.kind;
        if (!args_.filter.empty()) s.layout.filter = old.filter;
        if (args_.rotation >= 0) s.layout.rotation = old.rotation;
        if (args_.gap >= 0) s.layout.gap = old.gap;
        if (args_.swap >= 0) s.layout.focus_top = old.focus_top, s.layout.single_top = old.single_top, s.layout.horizontal_top_right = old.horizontal_top_right;
        if (args_.integer_scale >= 0) s.layout.integer_scale = old.integer_scale;
        if (args_.vsync >= 0) s.vsync = saved_settings_.vsync;
        if (args_.screenshot_singles) s.screenshot_singles = saved_settings_.screenshot_singles;
        if (args_.width > 0) s.window_width = saved_settings_.window_width, s.window_height = saved_settings_.window_height;
        settings_save(settings_path_, s);
    } catch (const std::exception& e) {
        notify(std::format("Settings could not be saved. {}", e.what()), true);
    }
}

void App::create_window(int slot) {
    Win& w = wins_[slot];
    int cw = 0, ch = 0;
    LayoutSettings ls = settings_.layout;
    ls.window = slot;
    layout_content_size(ls, cw, ch);
    SDL_Rect usable{0, 0, 1920, 1080};
    SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable);
    int scale = 2;
    while (scale > 1 && (cw * scale > usable.w * 9 / 10 || ch * scale > usable.h * 85 / 100)) --scale;
    int width = cw * scale, height = ch * scale;
    const int saved_w = slot == 0 ? settings_.window_width : settings_.second_window_width, saved_h = slot == 0 ? settings_.window_height : settings_.second_window_height;
    if (saved_w > 0 && saved_h > 0) width = saved_w, height = saved_h;
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (args_.hidden) flags |= SDL_WINDOW_HIDDEN;
    w.window = SDL_CreateWindow(slot == 0 ? "Nintendogs: Best Friends" : "Nintendogs: Best Friends (touch screen)", width, height, flags);
    if (!w.window) fail("SDL could not create the game window: {}", SDL_GetError());
    w.id = SDL_GetWindowID(w.window);
    // Ignore a stale position after a display is disconnected or the desktop is rearranged.
    const auto& pos = slot == 0 ? settings_.window_position : settings_.second_window_position;
    bool placed = false;
    if (pos && !args_.hidden && !script_mode_ && !inject_mode_) {
        const SDL_Point origin{pos->x, pos->y};
        SDL_Rect bounds{};
        if (const SDL_DisplayID id = SDL_GetDisplayForPoint(&origin); id && SDL_GetDisplayUsableBounds(id, &bounds) && SDL_PointInRect(&origin, &bounds)) {
            placed = SDL_SetWindowPosition(w.window, std::min(pos->x, bounds.x + std::max(0, bounds.w - width)),
                                            std::clamp(pos->y, bounds.y, bounds.y + std::max(0, bounds.h - height)));
        }
    }
    if (slot == 1 && !placed) {
        // The second window opens beside the first.
        int x = 0, y = 0, fw = 0, fh = 0;
        SDL_GetWindowPosition(wins_[0].window, &x, &y);
        SDL_GetWindowSize(wins_[0].window, &fw, &fh);
        SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(wins_[0].window), &usable);
        const int right = x + fw + 16;
        const int left = x - width - 16;
        const int next = right + width <= usable.x + usable.w ? right : left >= usable.x ? left : x + 32;
        SDL_SetWindowPosition(w.window, std::clamp(next, usable.x, usable.x + std::max(0, usable.w - width)),
                              std::clamp(y, usable.y, usable.y + std::max(0, usable.h - height)));
    }
    if (slot == 0) {   // the display and the full screen mode the settings ask for
        fullscreen_ = false;
        apply_window_mode();
    }
}

void App::remember_window(int slot) {
    SDL_Window* window = wins_[slot].window;
    if (!window || (SDL_GetWindowFlags(window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_MAXIMIZED))) return;
    int width, height;
    if (SDL_GetWindowSize(window, &width, &height) && width > 0 && height > 0) {
        (slot ? settings_.second_window_width : settings_.window_width) = width;
        (slot ? settings_.second_window_height : settings_.window_height) = height;
    }
    Settings::Position pos{};
    if (args_.hidden || !SDL_GetWindowPosition(window, &pos.x, &pos.y)) return;
    (slot ? settings_.second_window_position : settings_.window_position) = pos;
    if (!slot) remember_display();
}

// The display setting follows the window: the player may have dragged it to another monitor. In full screen the setting already says where it is.
void App::remember_display() {
    if (fullscreen_ || !wins_[0].window) return;
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    const auto display = SDL_GetDisplayForWindow(wins_[0].window);
    for (int i = 0; ids && i < count; ++i)
        if (ids[i] == display) settings_.display = i;
    SDL_free(ids);
}

void App::destroy_window(int slot) {
    Win& w = wins_[slot];
    if (!w.window) return;
    {
        // The presenter drops its swap chain before the surface goes.
        std::unique_lock lock(shared_lock_);
        shared_[slot].active = false;
        scene_version_.fetch_add(1);
        if (!shared_cv_.wait_for(lock, std::chrono::seconds(5), [&] { return shared_[slot].target == 0 || presenter_quit_.load(); }) || shared_[slot].target)
            fail("the presenter did not release window {}", slot);
    }
    if (w.surface) SDL_Vulkan_DestroySurface(vk().instance, w.surface, nullptr);
    if (hover_slot_ == slot) hover_slot_ = -1;
    SDL_DestroyWindow(w.window);
    w = Win{};
}

void App::sync_windows() {
    const bool want_second = settings_.layout.kind == LayoutKind::separate;
    if (want_second && !wins_[1].window) {
        create_window(1);
        wins_[1].surface = make_surface(vk().instance, wins_[1].window);
        relayout();   // sizes first, then the presenter may add the target
        {
            std::lock_guard lock(shared_lock_);
            shared_[1].surface = wins_[1].surface;
            shared_[1].active = true;
        }
        if (overlay_open() && !args_.hidden) SDL_RaiseWindow(wins_[0].window);   // the new window took the keyboard from the overlay
    } else if (!want_second && wins_[1].window) {
        if (stylus_.down && stylus_.slot == 1) stylus_set(stylus_.source, false, 0, 0, Pacer::now_ns());
        remember_window(1);
        destroy_window(1);
    }
    relayout();
}

// While the player drags a window's border Windows keeps the event loop inside SDL, which asks for the redraw from there: this event (data1 is 1 only then), on the main thread
// (SDL_AddEventWatch's documentation). It comes from the message loop alone, so never inside one of this class's own functions; and shared_lock_, which relayout takes, is never held around a call
// into SDL.
bool SDLCALL App::live_resize(void* app, SDL_Event* e) {
    if (e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1) static_cast<App*>(app)->relayout();
    return true;
}

void App::relayout() {
    for (int i = 0; i < 2; ++i) {
        Win& w = wins_[i];
        if (!w.window) continue;
        int pw = 0, ph = 0, lw = 0, lh = 0;
        SDL_GetWindowSizeInPixels(w.window, &pw, &ph);
        SDL_GetWindowSize(w.window, &lw, &lh);
        w.pw = pw, w.ph = ph;
        w.sx = lw > 0 ? static_cast<float>(pw) / static_cast<float>(lw) : 1.0f;
        w.sy = lh > 0 ? static_cast<float>(ph) / static_cast<float>(lh) : 1.0f;
        LayoutSettings ls = settings_.layout;
        ls.window = i;
        w.layout = compute_layout(pw, ph, ls);
    }
    if (stylus_.down && !wins_[stylus_.slot].layout.screen[1].visible) pointer_up(stylus_.source, Pacer::now_ns());
    if (hover_slot_ >= 0) {
        float x, y;
        hover_over_bottom_ = window_to_screen(wins_[hover_slot_].layout.screen[1], hover_wx_, hover_wy_, x, y);
        if (!hover_over_bottom_) SDL_ShowCursor();
    }
    update_confinement();
    publish_scene();
}

void App::publish_scene() {
    const s64 now = Pacer::now_ns();
    for (int i = 0; i < 2; ++i) {
        Win& w = wins_[i];
        if (!w.window) continue;
        PresentScene scene;
        scene.layout = w.layout;
        scene.filter = settings_.layout.filter;
        scene.mic_indicator = mic_indicator_;
        scene.blow_indicator = blow_indicator_;
        // The drawn cursor: the stylus where it is while it is down (clamped to the screen), else the mouse over the touch screen, else the controller's pointer; hidden when idle.
        CursorDraw& c = scene.cursor;
        const bool idle = settings_.cursor_idle_hide_seconds > 0 && static_cast<double>(now - last_pointer_ns_) / 1e9 > settings_.cursor_idle_hide_seconds;
        const bool styled = settings_.cursor != CursorStyle::system && settings_.cursor != CursorStyle::none;
        const ScreenPlacement& bottom = w.layout.screen[1];
        if (styled && bottom.visible && (!idle || stylus_.down)) {
            if (stylus_.down && stylus_.slot == i) {
                screen_to_window(bottom, stylus_.x, stylus_.y, c.x, c.y);
                c.visible = true;
            } else if (pad_pointer_active_) {
                screen_to_window(bottom, pad_ptr_.x(), pad_ptr_.y(), c.x, c.y);
                c.visible = true;
            } else if (hover_slot_ == i && hover_over_bottom_) {
                c.x = hover_wx_, c.y = hover_wy_;
                c.visible = true;
            }
            c.style = static_cast<int>(settings_.cursor);
        }
        if (overlay_open()) c = CursorDraw{};
        if (!args_.cursor_at.empty() && bottom.visible) {
            float cx = 0, cy = 0;
            if (std::sscanf(args_.cursor_at.c_str(), "%f,%f", &cx, &cy) == 2 && cx >= 0 && cx < 256 && cy >= 0 && cy < 192) {
                screen_to_window(bottom, cx + 0.5f, cy + 0.5f, c.x, c.y);
                c.visible = true;
                c.style = static_cast<int>(settings_.cursor == CursorStyle::none || settings_.cursor == CursorStyle::system ? CursorStyle::stylus : settings_.cursor);
            }
        }
        std::lock_guard lock(shared_lock_);
        shared_[i].scene = scene;
        shared_[i].pw = w.pw, shared_[i].ph = w.ph;
        shared_[i].vsync = vsync_;
    }
    scene_version_.fetch_add(1);
}

void App::note_injected(const LiveEvent& e) {
    if (!inject_mode_ || inject_due_.empty()) return;
    const double j = static_cast<double>(pacer_.virtual_from_ns(e.host_ns)) - static_cast<double>(inject_due_.front());
    inject_due_.pop_front();
    if (!jitter_.count || j < jitter_.min) jitter_.min = j;
    if (!jitter_.count || j > jitter_.max) jitter_.max = j;
    jitter_.sum += j;
    ++jitter_.count;
}

void App::push_buttons(s64 ns) {
    const u16 mask = cancel_opposites(static_cast<u16>(key_buttons_ | pad_buttons_));
    retry_buttons_ = false;
    if (script_mode_) return;
    if (buttons_sent_once_ && mask == sent_buttons_ && lid_closed_ == sent_lid_) return;
    LiveEvent e;
    e.kind = LiveEvent::Kind::buttons;
    e.host_ns = ns;
    e.keys = keyinput_from(mask);
    e.ext = extkeyin_from(mask);
    e.lid_closed = lid_closed_;
    retry_buttons_ = !live_.push(e);
    if (retry_buttons_) return;
    note_injected(e);
    if (recording_script_) {
        for (int b = 0; b < 12; ++b)
            if (((mask ^ script_buttons_) >> b) & 1) script_line(ns, std::format("key {} {}", (mask >> b) & 1 ? "down" : "up", kScriptButtons[b]));
        if (lid_closed_ != script_lid_) script_line(ns, lid_closed_ ? "lid close" : "lid open");
        script_buttons_ = mask, script_lid_ = lid_closed_;
    }
    sent_buttons_ = mask;
    sent_lid_ = lid_closed_;
    buttons_sent_once_ = true;
}

void App::stylus_set(int source, bool down, float x, float y, s64 ns) {
    if (stylus_.down && stylus_.source != source) return;   // one stylus at a time: the first source to touch holds it
    const bool transition = down != stylus_.down;
    stylus_.down = down;
    if (down) {
        stylus_.source = source;
        stylus_.x = std::clamp(x, 0.0f, 255.999f), stylus_.y = std::clamp(y, 0.0f, 191.999f);
    } else {
        stylus_.source = 0;
    }
    if (source == 1 && transition) update_confinement();
    retry_pen_ = false;
    if (script_mode_) return;
    const StylusHandover::Next next = stylus_.sent.next(down, stylus_.x, stylus_.y, pacer_.paused());
    retry_pen_ = next == StylusHandover::Next::later;
    if (next != StylusHandover::Next::now) return;
    LiveEvent e;
    e.kind = LiveEvent::Kind::pen;
    e.host_ns = ns;
    e.down = down;
    e.x = stylus_.x, e.y = stylus_.y;
    retry_pen_ = !live_.push(e);
    if (retry_pen_) return;
    note_injected(e);
    if (recording_script_) {
        const int px = static_cast<int>(stylus_.x), py = static_cast<int>(stylus_.y);
        if (!down) script_line(ns, "touch up", true);
        else if (!script_pen_) script_line(ns, std::format("touch down {} {}", px, py), true);
        else if (px != script_x_ || py != script_y_) script_line(ns, std::format("touch move {} {}", px, py), true);
        script_pen_ = down, script_x_ = px, script_y_ = py;
    }
    stylus_.sent = {down, stylus_.x, stylus_.y};
}

void App::update_confinement() {
    if (args_.hidden || script_mode_ || inject_mode_) return;
    for (Win& w : wins_) {
        if (!w.window) continue;
        const ScreenPlacement& bottom = w.layout.screen[1];
        const bool held = stylus_.down && stylus_.source == 1;
        const bool confine = settings_.confine == Confine::always || (settings_.confine == Confine::held && held);
        if (!confine || overlay_open() || !bottom.visible || SDL_GetKeyboardFocus() != w.window || w.sx <= 0 || w.sy <= 0) {
            SDL_SetWindowMouseRect(w.window, nullptr);
            continue;
        }
        const WindowRect area = screen_window_rect(bottom, w.sx, w.sy);
        const SDL_Rect rect{area.x, area.y, area.width, area.height};
        SDL_SetWindowMouseRect(w.window, &rect);
    }
}

void App::pointer_down(int source, int slot, float wx, float wy, s64 ns) {
    if (stylus_.down || slot < 0 || !wins_[slot].window) return;
    float sx, sy;
    if (!window_to_screen(wins_[slot].layout.screen[1], wx, wy, sx, sy)) return;   // the gap, the top screen and the margins never touch
    stylus_.slot = slot;
    stylus_set(source, true, sx, sy, ns);
    last_pointer_ns_ = ns;
}

void App::pointer_move(int source, int slot, float wx, float wy, s64 ns) {
    if (!stylus_.down || stylus_.source != source || slot < 0 || slot != stylus_.slot || !wins_[slot].window || !std::isfinite(wx) || !std::isfinite(wy)) return;
    float sx, sy;
    window_to_screen_clamped(wins_[stylus_.slot].layout.screen[1], wx, wy, sx, sy);   // past the edge the stylus stays on it while held
    stylus_set(source, true, sx, sy, ns);
}

void App::pointer_up(int source, s64 ns) {
    if (stylus_.down && stylus_.source == source) stylus_set(source, false, 0, 0, ns);
}

void App::key_event(const SDL_KeyboardEvent& k) {
    if (k.scancode <= SDL_SCANCODE_UNKNOWN || k.scancode >= SDL_SCANCODE_COUNT || k.repeat) return;
    if (keymap_.buttons_for(k.scancode)) {
        // Polling SDL here sees the end of the event batch and misses transitions within it.
        held_keys_[k.scancode] = k.down;
        key_buttons_ = 0;
        for (size_t sc = 0; sc < held_keys_.size(); ++sc)
            if (held_keys_[sc]) key_buttons_ |= keymap_.buttons_for(static_cast<SDL_Scancode>(sc));
        push_buttons(static_cast<s64>(k.timestamp) + sdl_offset_);
    }
    mic_key(k);
    if (k.scancode == lid_key_ && k.down && !k.repeat && !(k.mod & SDL_KMOD_ALT)) {   // Alt+F4 closes a window: SDL sends the key as well, and the game can go on in the other one
        lid_closed_ = !lid_closed_;
        push_buttons(static_cast<s64>(k.timestamp) + sdl_offset_);
        return;
    }
    if (k.down && !k.repeat) hotkey(k.scancode, k.mod);
}

void App::init_mic() {
    if (script_mode_ || inject_mode_ || args_.no_mic) return;
    blow_level_ = settings_.mic_blow_level;
    mic_ = std::make_unique<MicCapture>(make_sdl_mic_backend());
    configure_mic();
    rebuild_clip_bank();
    std::println(stderr, "nintendogs: microphone: opens only while the game samples it{}; push-to-talk {} ({}), blow {}, {} clip key(s)", settings_.mic_push_to_talk ? " and the push-to-talk key is held" : "", settings_.mic_push_to_talk ? "on" : "off", settings_.mic_push_to_talk_key, settings_.mic_blow_key, clip_keys_.size());
}

void App::configure_mic() {
    MicCapture::Config c;
    c.enabled = settings_.mic_enabled;
    c.device = settings_.mic_device;
    c.gain = settings_.mic_gain;
    c.gate = settings_.mic_gate;
    c.push_to_talk = settings_.mic_push_to_talk;
    mic_diagnostic_file_ = !args_.mic_diagnostic.empty() ? args_.mic_diagnostic : settings_.mic_diagnostic ? "data/user/mic-diagnostic.json" : "";
    c.diagnostic = !mic_diagnostic_file_.empty();
    if (!c.enabled && mic_->recording()) mic_->stop_recording();
    mic_->configure(c);
}

namespace {
SDL_Scancode scancode_named(const std::string& name, const char* what) {
    if (name.empty()) return SDL_SCANCODE_UNKNOWN;
    SDL_Scancode s = SDL_GetScancodeFromName(name.c_str());
    if (s == SDL_SCANCODE_UNKNOWN) s = SDL_GetScancodeFromKey(SDL_GetKeyFromName(name.c_str()), nullptr);
    if (s == SDL_SCANCODE_UNKNOWN) std::println(stderr, "nintendogs: {} '{}' is not a key name (settings.json): ignored", what, name);
    return s;
}
}  // namespace

void App::resolve_action_keys() {
    const SDL_Scancode talk = scancode_named(settings_.mic_push_to_talk_key, "microphone.push_to_talk_key");
    if (talk != ptt_key_) key_ptt_ = false, ptt_down_ = pad_ptt_;   // the old key's release would go unseen and leave the microphone open
    ptt_key_ = talk;
    blow_key_ = scancode_named(settings_.mic_blow_key, "microphone.blow_key");
    lid_key_ = scancode_named(settings_.lid_key, "buttons.lid_key");
}

void App::rebuild_clip_bank() {
    clip_keys_.clear();
    decltype(clip_bank_) bank;
    for (const auto& [key, file] : settings_.mic_clips) {
        const SDL_Scancode s = scancode_named(key, "microphone.clips key");
        if (s == SDL_SCANCODE_UNKNOWN) continue;
        auto clip = std::make_shared<MicClip>();
        const fs::path path = fs::path("data/user/mic") / utf8_path(file);
        try {
            if (!read_wav_mono(path, clip->samples, clip->rate)) {
                std::println(stderr, "nintendogs: microphone: {} is not a 16-bit PCM WAV: the key {} is not bound", display(path), key);
                continue;
            }
        } catch (const std::exception& ex) {
            std::println(stderr, "nintendogs: microphone: {}: the key {} is not bound", ex.what(), key);
            continue;
        }
        clip_keys_.emplace_back(s, static_cast<int>(bank.size()));
        bank.push_back(std::move(clip));
    }
    std::lock_guard lock(machine_lock_);
    clip_bank_ = std::move(bank);
    if (machine_) machine_->mic->set_clip_bank(clip_bank_);
}

void App::send_blow() {
    std::lock_guard lock(machine_lock_);
    if (mic_ && machine_) machine_->mic->set_blow_held(key_blow_ || pad_blow_);
}

void App::mic_key(const SDL_KeyboardEvent& k) {
    if (k.scancode == ptt_key_) key_ptt_ = k.down, ptt_down_ = key_ptt_ || pad_ptt_;
    std::lock_guard lock(machine_lock_);
    if (!mic_ || !machine_) return;
    Mic* mm = machine_->mic.get();
    if (k.scancode == blow_key_) key_blow_ = k.down, mm->set_blow_held(key_blow_ || pad_blow_);
    if (k.down && !k.repeat && !pacer_.paused())   // it would play when the game runs again
        for (const auto& [code, index] : clip_keys_)
            if (code == k.scancode) mm->request_clip(index);
}

void App::write_mic_diagnostic() {
    if (mic_diagnostic_file_.empty()) return;
    JsonWriter j;
    j.begin_object().field("note", "no audio is written: levels, counts and times only");
    j.key("capture");
    JsonWriter m;
    mic_->report(m);
    j.json(m.text());
    j.key("game").begin_object().field("aux_conversions", game_aux_conversions_).field("conversions_clipped_by_the_converter", game_aux_clipped_).field("conversions_with_the_amplifier_off", game_aux_amp_off_).end_object();
    j.end_object();
    try {
        write_text(utf8_path(mic_diagnostic_file_), j.text());
    } catch (const std::exception& ex) {
        std::println(stderr, "nintendogs: microphone diagnostic: {}", ex.what());
    }
}

void App::hotkey(SDL_Scancode code, SDL_Keymod mod) {
    LayoutSettings& l = settings_.layout;
    const bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool changed = false, windows = false;
    switch (code) {
        case SDL_SCANCODE_F2:
            if (pacer_.paused()) pacer_.resume();
            else pacer_.pause();
            audio_.set_paused(pacer_.paused());
            update_title();
            break;
        case SDL_SCANCODE_F3: l.kind = next_layout(l.kind), changed = windows = true; break;
        case SDL_SCANCODE_F9: request_frame_capture(); break;
        case SDL_SCANCODE_F10: start_perf_capture(); break;
        case SDL_SCANCODE_F5:
            if (l.kind == LayoutKind::focus) l.focus_top = !l.focus_top, changed = true;
            else if (l.kind == LayoutKind::single) l.single_top = !l.single_top, changed = true;
            else if (l.kind == LayoutKind::horizontal) l.horizontal_top_right = !l.horizontal_top_right, changed = true;
            break;
        case SDL_SCANCODE_F6: l.rotation = (l.rotation + 1) & 3, changed = true; break;
        case SDL_SCANCODE_F7:
            l.filter = static_cast<ScreenFilter>((static_cast<int>(l.filter) + 1) % 3);
            changed = true;
            break;
        case SDL_SCANCODE_F8:
            if (ctrl) settings_.vsync = !settings_.vsync, vsync_ = settings_.vsync && !script_mode_;
            else l.integer_scale = !l.integer_scale;
            changed = true;
            break;
        case SDL_SCANCODE_F11:
            settings_.fullscreen = !fullscreen_;
            remember_display();
            apply_window_mode();
            changed = true;
            break;
        case SDL_SCANCODE_F12: request_screenshot(); break;
        case SDL_SCANCODE_LEFTBRACKET: l.gap = std::max(0, l.gap - 2), changed = true; break;
        case SDL_SCANCODE_RIGHTBRACKET: l.gap = std::min(128, l.gap + 2), changed = true; break;
        case SDL_SCANCODE_Q:
            if (ctrl) quit_ = true;
            break;
        default: break;
    }
    if (changed) {
        if (windows) sync_windows();
        else relayout();
        save_settings();
        update_title();
    }
}

// ---- the settings overlay (DESIGN.txt section 11; ui/overlay.h) ------------------------------------------------------------------------------

bool App::overlay_input(const SDL_Event& e) {
    if (overlay_layer_ && (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED)) overlay_layer_->process_event(e);   // open or not: ImGui lists the gamepads only then
    if (!overlay_ || inject_mode_) return false;   // an injected run is a test of the game's input: no overlay
    auto toggle = [&] {
        if (overlay_->is_open()) close_overlay();
        else open_overlay();
    };
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_F1 && !overlay_->capturing()) {
        toggle();
        return true;
    }
    if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !overlay_->capturing()) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(e.gbutton.which);
        const bool chord = (e.gbutton.button == SDL_GAMEPAD_BUTTON_START && pad && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK)) ||
                           (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && pad && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START));
        if (chord || e.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
            toggle();
            return true;
        }
    }
    if (!overlay_->is_open()) return false;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
        case SDL_EVENT_PEN_DOWN:
        case SDL_EVENT_PEN_MOTION:
        case SDL_EVENT_PEN_UP:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: break;
        default: return false;   // window events, gamepads arriving and leaving: as always
    }
    // Push-to-talk works on the Microphone page, for its meter (the game hears nothing meanwhile).
    if ((e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP) && e.key.scancode == ptt_key_ && ptt_key_ != SDL_SCANCODE_UNKNOWN && (!e.key.down || (overlay_->showing_microphone() && !overlay_->capturing())))
        key_ptt_ = e.key.down, ptt_down_ = key_ptt_ || pad_ptt_;
    if (overlay_->capturing()) {
        // A rebinding waits for the next key or button: it goes to the overlay, not to ImGui.
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
            const auto sc = e.key.scancode;
            const char* name = SDL_GetScancodeName(sc);
            if (sc == SDL_SCANCODE_ESCAPE) overlay_->deliver_capture("");
            else if (!name || !*name || SDL_GetScancodeFromName(name) != sc || sc == SDL_SCANCODE_F1)
                notify("Choose a key with a unique name. F1 opens settings.", true);
            else overlay_->deliver_capture(std::string("key:") + name);
        } else if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE)
            if (const char* name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(e.gbutton.button))) overlay_->deliver_capture(std::string("pad:") + name);
        // The release of what chose the box is ImGui's: it would think it held, and miss its next press.
        if (e.type == SDL_EVENT_KEY_UP || e.type == SDL_EVENT_MOUSE_BUTTON_UP) overlay_layer_->process_event(e);
        return true;
    }
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && e.key.scancode == SDL_SCANCODE_ESCAPE) overlay_->request_back();
    overlay_layer_->process_event(e);
    return true;
}

void App::open_overlay() {
    if (!overlay_ || overlay_->is_open()) return;
    remember_display();
    overlay_->sync(settings_);
    overlay_->set_running(running_settings_);
    // The game keeps running but takes no input while the window is open: what is held is let go, and the microphone gives it silence.
    const s64 now = Pacer::now_ns();
    release_input(now);
    if (mic_) mic_->set_game_muted(true);
    if (wins_[1].window && !args_.hidden) SDL_RaiseWindow(wins_[0].window);   // the overlay is in this window, and gets no keys while the other has the keyboard
    SDL_StartTextInput(wins_[0].window);
    SDL_ShowCursor();
    last_status_ns_ = 0, last_lists_ns_ = 0;
    publish_overlay_status(now);
    overlay_->set_open(true);
    overlay_was_open_ = true;
    update_confinement();
    publish_scene();
    update_title();
}

void App::release_input(s64 now) {
    held_keys_.fill(false);
    key_buttons_ = 0, pad_buttons_ = 0;
    pad_pressing_ = pad_pointer_active_ = false;
    key_ptt_ = pad_ptt_ = ptt_down_ = false;
    key_blow_ = pad_blow_ = false;
    push_buttons(now);
    if (stylus_.down) stylus_set(stylus_.source, false, 0, 0, now);
    send_blow();
}

void App::close_overlay() {
    if (overlay_) overlay_->set_open(false);
    if (!overlay_was_open_) return;
    overlay_was_open_ = false;
    overlay_tick(Pacer::now_ns());   // drain edits even when the overlay closed itself
    overlay_layer_->clear_input();
    wait_pad_release_ = pads_.any();
    if (mic_ && mic_->recording()) mic_->stop_recording();   // an unfinished clip is dropped
    if (mic_) mic_->set_game_muted(false);
    SDL_StopTextInput(wins_[0].window);
    update_confinement();
    publish_scene();   // a last pass without the overlay
    update_title();
    if (perf_pending_) {
        perf_pending_ = false;
        start_perf_capture();
    }
}

void App::notify(const std::string& message, bool error) {
    std::println(stderr, "nintendogs: {}", message);
    if (overlay_) overlay_->notify(message, error);
}

void App::overlay_tick(s64 now) {
    Settings next;
    if (overlay_->take_settings(next)) apply_settings(next);
    for (const OverlayCommand& c : overlay_->take_commands()) overlay_command(c);
    publish_overlay_status(now);
}

void App::apply_window_mode() {
    SDL_Window* w = wins_[0].window;
    if (!w) return;
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    const SDL_DisplayID target = ids && settings_.display >= 0 && settings_.display < count ? ids[settings_.display] : SDL_GetPrimaryDisplay();
    SDL_free(ids);
    const bool want = settings_.fullscreen && !script_mode_ && !args_.hidden;
    if (fullscreen_ && (!want || SDL_GetDisplayForWindow(w) != target)) {
        if (!SDL_SetWindowFullscreen(w, false)) {
            notify(std::format("Could not leave full screen. {}", SDL_GetError()), true);
            settings_.fullscreen = true;
            return;
        }
        fullscreen_ = false;
    }
    if (SDL_GetDisplayForWindow(w) != target) SDL_SetWindowPosition(w, static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(target)), static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(target)));
    const bool exclusive = settings_.fullscreen_mode == FullscreenMode::exclusive;
    const SDL_DisplayMode* mode = exclusive ? SDL_GetDesktopDisplayMode(target) : nullptr;
    if ((exclusive && !mode) || !SDL_SetWindowFullscreenMode(w, mode)) {
        notify(std::format("Could not select the full screen mode. {}", SDL_GetError()), true);
        settings_.fullscreen_mode = FullscreenMode::borderless;
        SDL_SetWindowFullscreenMode(w, nullptr);
    }
    if (want && !SDL_SetWindowFullscreen(w, true)) {
        notify(std::format("Could not enter full screen. {}", SDL_GetError()), true);
        settings_.fullscreen = fullscreen_ = false;
        return;
    }
    fullscreen_ = want;
}

void App::apply_settings(const Settings& next) {
    const Settings before = settings_;
    settings_ = next;
    std::string problem;
    // Display.
    vsync_ = settings_.vsync && !script_mode_;
    if (next.fullscreen != before.fullscreen || next.fullscreen_mode != before.fullscreen_mode || next.display != before.display) {
        if (next.display == before.display) remember_display();   // else the player chose one
        apply_window_mode();
    }
    // Input. A name SDL does not know (a hand-edited file) leaves the bindings as they were.
    try {
        keymap_.configure(settings_);
        pads_.configure(settings_);
    } catch (const Failure& f) {
        problem = f.what();
        settings_.key_overrides = before.key_overrides, settings_.pad_overrides = before.pad_overrides;
        settings_.lid_pad = before.lid_pad, settings_.blow_pad = before.blow_pad, settings_.push_to_talk_pad = before.push_to_talk_pad;
        keymap_.configure(settings_);
        pads_.configure(settings_);
    }
    resolve_action_keys();
    pad_ptr_.configure(settings_);
    // Enhancements: the composer reads the internal resolution each frame.
    if (ring_) ring_->set_render_scale(render_scale());
    // Audio: a new device or latency reopens the output; the sink is paused meanwhile, so the emulation thread looks at nothing but the pause.
    if (next.audio_volume != before.audio_volume) audio_.set_volume(next.audio_volume);
    if ((next.audio_enabled != before.audio_enabled || next.audio_device != before.audio_device || next.audio_latency_ms != before.audio_latency_ms) && !script_mode_ && !args_.no_audio) {
        audio_.set_paused(true);
        audio_.close();
        audio_error_.clear();
        if (next.audio_enabled) {
            AudioOutput::Settings as;
            as.enabled = true;
            as.volume = next.audio_volume;
            as.target_latency_ms = next.audio_latency_ms;
            as.device = next.audio_device;
            std::string why;
            if (!audio_.open(as, why)) problem = audio_error_ = "No sound: " + why;
        }
        audio_.set_paused(pacer_.paused());
    }
    // The microphone.
    if (mic_) configure_mic();
    {
        std::lock_guard lock(machine_lock_);
        blow_level_ = settings_.mic_blow_level;
        if (machine_) machine_->mic->set_blow_level(blow_level_);
    }
    if (mic_ && next.mic_clips != before.mic_clips) rebuild_clip_bank();
    // The windows last.
    if (next.layout.kind != before.layout.kind) sync_windows();
    else relayout();
    save_settings();
    update_title();
    overlay_->sync(settings_);
    if (!problem.empty()) notify(problem, true);
}

void App::publish_overlay_status(s64 now) {
    if (now - last_status_ns_ < 100'000'000) return;
    last_status_ns_ = now;
    // The device lists change rarely: every 2 seconds.
    if (now - last_lists_ns_ > 2'000'000'000) {
        last_lists_ns_ = now;
        auto names = [](SDL_AudioDeviceID* ids, int count) {
            std::vector<std::string> out;
            for (int i = 0; ids && i < count; ++i)
                if (const char* n = SDL_GetAudioDeviceName(ids[i])) out.emplace_back(n);
            SDL_free(ids);
            return out;
        };
        int count = 0;
        if (SDL_WasInit(SDL_INIT_AUDIO) || ((!args_.no_audio || mic_) && SDL_InitSubSystem(SDL_INIT_AUDIO))) {
            SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
            audio_devices_ = names(ids, count);
            ids = SDL_GetAudioRecordingDevices(&count);
            mic_devices_ = names(ids, count);
        }
        displays_.clear();
        SDL_DisplayID* displays = SDL_GetDisplays(&count);
        for (int i = 0; displays && i < count; ++i) {
            const char* n = SDL_GetDisplayName(displays[i]);
            displays_.push_back(std::format("{}{}", n ? n : "A display", displays[i] == SDL_GetPrimaryDisplay() ? " (primary)" : ""));
        }
        SDL_free(displays);
        clip_files_.clear();
        std::error_code ec;
        for (fs::directory_iterator it("data/user/mic", ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec) && lower(display(it->path().extension())) == ".wav") clip_files_.push_back(display(it->path().filename()));
        std::sort(clip_files_.begin(), clip_files_.end());
    }
    OverlayStatus s;
    const s64 host = host_local_seconds_since_2000();
    s.host_time = civil_text(host);
    s.guest_time = (script_mode_ || inject_mode_) ? std::string("a test run: the clock starts at --rtc and follows the virtual clock") : civil_text(host + running_settings_.clock_offset_seconds);
    if (!script_mode_ && !inject_mode_ && settings_.clock_offset_seconds != running_settings_.clock_offset_seconds) s.guest_time_next = civil_text(host + settings_.clock_offset_seconds);
    if (mic_) {
        s.mic_level = mic_->meter();
        s.mic_open = mic_->open();
        s.mic_waiting_for_key = mic_->indicator() == 2;
        s.mic_recording = mic_->recording();
        s.mic_recorded_seconds = mic_->recorded_seconds();
        if (!mic_->last_error().empty()) s.mic_error = "The recording device did not open: " + mic_->last_error();
    }
    s.audio_devices = audio_devices_, s.mic_devices = mic_devices_, s.displays = displays_, s.clip_files = clip_files_;
    s.audio_error = audio_error_;
    s.gamepads.push_back(pads_.describe());
    s.save_file = display(save_file_);
    if (saver_) {
        const SaveWriter::Stats st = saver_->stats();
        const std::string failure = saver_->failure_text();
        s.save_state = !failure.empty() ? failure : st.writes ? std::format("Written {} time{} this session.", st.writes, st.writes == 1 ? "" : "s") : "Not written yet this session (the game saves on its own).";
    }
    s.game_files = std::format("The game folder: {}\nThe ROM is checked against the USA cartridge (game code AD5E) each time the game starts; the translated code is built into this program.",
                               display(paths_.game));
    const Presenter::Stats ps = presenter_ ? presenter_->stats() : Presenter::Stats{};
    const PresentRing::Stats rs = ring_ ? ring_->stats() : PresentRing::Stats{};
    s.diagnostics = std::format("VBlank {} of the game (59.83 Hz).\nPresenter: {} presents, {} new frames, {} dropped by the ring; a pass takes {:.2f} ms on average, {:.2f} ms at most ({}).\n"
                                "Saves written {}; input events dropped {}; gamepads: {}.",
                                pacer_.vblank_count(), ps.presented, ps.new_frames, rs.dropped, ps.passes ? ps.pass_ms_sum / static_cast<double>(ps.passes) : 0.0, ps.pass_ms_max,
                                ps.present_mode, saver_ ? saver_->stats().writes : 0, live_.dropped(), pads_.describe());
    s.recording_script = recording_script_;
    s.script_file = script_file_.empty() ? std::string() : display(script_file_);
    s.user_folder = display(fs::absolute("data/user"));
    s.debug_folder = display(fs::absolute(debug_dir_));
    overlay_->publish(std::move(s));
}

void App::overlay_command(const OverlayCommand& c) {
    switch (c.action) {
        case OverlayAction::quit: quit_ = true; break;
        case OverlayAction::restart:
            restart_ = true;
            quit_ = true;
            break;
        case OverlayAction::import_save: show_save_dialog(1); break;
        case OverlayAction::export_save: show_save_dialog(2); break;
        case OverlayAction::start_script: start_script(); break;
        case OverlayAction::stop_script: stop_script(); break;
        case OverlayAction::frame_capture: request_frame_capture(); break;
        case OverlayAction::perf_capture:
            if (overlay_open()) {
                perf_pending_ = true;
                notify("The performance capture starts when this window closes.");
            } else {
                start_perf_capture();
            }
            break;
        case OverlayAction::open_user_folder:
        case OverlayAction::open_debug_folder: {
            const fs::path folder = fs::absolute(c.action == OverlayAction::open_user_folder ? fs::path("data/user") : debug_dir_);
            std::error_code ec;
            fs::create_directories(folder, ec);
            if (ec) return notify("Cannot create the folder. " + ec.message(), true);
            const auto path = folder.generic_u8string();
            std::string url = path.starts_with(u8"/") ? "file://" : "file:///";
            for (const char8_t ch : path) {
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || std::u8string_view(u8"/:-._~").contains(ch))
                    url += static_cast<char>(ch);
                else url += std::format("%{:02X}", static_cast<u8>(ch));
            }
            if (!SDL_OpenURL(url.c_str())) notify(std::format("The folder did not open: {}", SDL_GetError()), true);
            break;
        }
        case OverlayAction::record_clip_start:
            if (!mic_ || !settings_.mic_enabled || !overlay_open()) {
                notify("Turn on the microphone before recording a clip.", true);
            } else {
                if (mic_->recording()) break;
                recording_key_ = c.text;
                mic_->start_recording();
                notify(std::format("Recording for the key {}: speak, then choose Stop (4 s at most).", c.text));
            }
            break;
        case OverlayAction::record_clip_stop: {
            if (!mic_ || !mic_->recording()) break;
            const std::vector<float> samples = mic_->stop_recording();
            if (samples.size() < MicCapture::kRate / 10) {
                notify("Nothing was recorded: is the microphone connected and on (the Microphone page)?", true);
                break;
            }
            std::vector<s16> pcm(samples.size());
            for (size_t i = 0; i < samples.size(); ++i) pcm[i] = static_cast<s16>(std::lround(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f));
            const std::string& key = recording_key_;
            std::string safe;
            for (char ch : key) safe += std::isalnum(static_cast<unsigned char>(ch)) ? ch : '_';
            std::string file = std::format("clip_{}_{}.wav", safe, time_stamp());
            try {
                std::error_code ec;
                fs::create_directories("data/user/mic", ec);
                if (fs::exists(fs::path("data/user/mic") / file)) file = std::format("clip_{}_{}_{}.wav", safe, time_stamp(), Pacer::now_ns());
                write_wav(fs::path("data/user/mic") / file, pcm, 1, MicCapture::kRate);
            } catch (const std::exception& ex) {
                notify(std::format("The clip was not written: {}", ex.what()), true);
                break;
            }
            Settings next = settings_;
            next.mic_clips[key] = file;
            overlay_->amend([&](Settings& s) { s.mic_clips[key] = file; });
            apply_settings(next);
            last_lists_ns_ = 0;
            notify(std::format("Recorded {:.1f} s as data\\user\\mic\\{} and bound it to {}.", static_cast<double>(samples.size()) / MicCapture::kRate, file, key));
            break;
        }
    }
}

void App::show_save_dialog(int kind) {
    if (dialog_.valid()) return;
    dialog_kind_ = kind;
    using Reply = std::promise<DialogResult>;
    auto reply = std::make_unique<Reply>();
    dialog_ = reply->get_future();
    static const SDL_DialogFileFilter save{"A DS save (raw, 256 KiB)", "sav"}, save_or_backup{"DS saves (raw, 256 KiB) and backups of them", "sav;bak"};
    auto done = +[](void* user, const char* const* files, int) {
        std::unique_ptr<Reply> reply(static_cast<Reply*>(user));
        DialogResult result;
        if (!files) result.error = SDL_GetError();
        else if (files[0]) result.path = files[0];
        reply->set_value(std::move(result));
    };
    if (kind == 1) SDL_ShowOpenFileDialog(done, reply.release(), wins_[0].window, &save_or_backup, 1, nullptr, false);
    else SDL_ShowSaveFileDialog(done, reply.release(), wins_[0].window, &save, 1, "nintendogs.sav");
}

void App::dialog_tick() {
    if (!dialog_.valid() || dialog_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const auto [path, error] = dialog_.get();
    if (!error.empty()) return notify("Save dialog failed. " + error, true);
    if (path.empty()) return;   // cancelled
    const int kind = dialog_kind_;
    if (saver_->stats().failing) return notify("Resolve the current save error before importing or exporting.", true);
    std::error_code ec;
    if (fs::equivalent(save_file_, utf8_path(path), ec)) return notify("Choose a different file from the current save.", true);
    if (kind == 1) {
        try {
            save_load(utf8_path(path), true);   // the size and the kind of file are checked here
        } catch (const std::exception& ex) {
            notify(std::format("That save was not imported: {}", ex.what()), true);
            return;
        }
        import_save_ = utf8_path(path);
        notify("The game restarts with the imported save. The save it replaces is kept beside it as a .bak file.");
        restart_ = true;
        quit_ = true;
    } else {
        try {
            save_write_atomic(utf8_path(path), save_load(save_file_, true));
            notify(std::format("The save was exported to {}.", path));
        } catch (const std::exception& ex) {
            notify(std::format("The save could not be exported. {}", ex.what()), true);
        }
    }
}

// ---- the debug captures (DESIGN.txt section 11: F9 and F10) ---------------------------------------------------------------------------------

void App::request_frame_capture() {
    if (frame_capture_request_.load(std::memory_order_acquire) != 0) {
        notify("A frame capture is already being taken.");
        return;
    }
    // The pixel under the mouse, on the screen it is over.
    s32 pixel = -1;
    if (hover_slot_ >= 0 && wins_[hover_slot_].window)
        for (int screen = 0; screen < 2; ++screen) {
            float sx = 0, sy = 0;
            if (window_to_screen(wins_[hover_slot_].layout.screen[screen], hover_wx_, hover_wy_, sx, sy)) pixel = (screen << 16) | (static_cast<int>(sy) << 8) | static_cast<int>(sx);
        }
    debug_pixel_.store(pixel);
    std::error_code ec;
    fs::create_directories(debug_dir_, ec);
    if (ec) return notify("Cannot create the frame capture directory. " + ec.message(), true);
    frame_capture_request_.store(1, std::memory_order_release);
    notify(pacer_.paused() ? "The frame capture is taken when the game runs again." : "Taking a frame capture...");
}

void App::start_perf_capture() {
    if (!pacer_.started()) return notify("Wait for the game to start before capturing performance.", true);
    if (perf_running_.exchange(true)) {
        notify("A performance capture is already running.");
        return;
    }
    if (perf_thread_.joinable()) perf_thread_.join();
    perf_abort_ = false;
    notify("Capturing 5 s of performance...");
    perf_thread_ = std::thread([this] {
        try {
            void* emu = nullptr;
            void* presenter = nullptr;
#ifdef _WIN32
            emu = emu_thread_.native_handle();
            presenter = presenter_thread_.native_handle();
#endif
            const u64 first = pacer_.vblank_count();
            const double emu0 = thread_cpu_seconds_of(emu), presenter0 = thread_cpu_seconds_of(presenter);
            const Presenter::Stats p0 = presenter_->stats();
            const auto t0 = std::chrono::steady_clock::now();
            const std::string samples = sample_emulation_thread(5.0, 40, perf_abort_);
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            const double emu1 = thread_cpu_seconds_of(emu), presenter1 = thread_cpu_seconds_of(presenter);
            const Presenter::Stats p1 = presenter_->stats();
            const u64 last = pacer_.vblank_count();
            const std::vector<float> window = pacer_.lateness(first, last);
            JsonWriter j;
            j.begin_object().field("command", "nintendogs F10").field("taken_at", time_stamp()).field("seconds", wall);
            j.field("vblanks", static_cast<u64>(window.size())).field("vblanks_expected", wall * 59.8261);
            j.key("vblank_lateness_us").begin_object();
            if (!window.empty()) {
                std::vector<float> sorted = window;
                std::sort(sorted.begin(), sorted.end());
                double sum = 0;
                for (float v : window) sum += v;
                j.field("mean", sum / static_cast<double>(window.size())).field("p50", sorted[sorted.size() / 2]).field("p99", sorted[std::min(sorted.size() - 1, sorted.size() * 99 / 100)]).field("max", sorted.back());
            }
            j.field("note", "how long after its due host time each VBlank was handled: the game's own frame times are the 16.715 ms period plus the change in this").end_object();
            j.key("hitches").begin_array();   // VBlanks more than 2 ms late
            int hitches = 0;
            for (size_t i = 0; i < window.size() && hitches < 64; ++i)
                if (window[i] > 2000.0f) {
                    j.begin_object().field("vblank", first + i + 1).field("late_us", window[i]).end_object();
                    ++hitches;
                }
            j.end_array();
            j.key("threads").begin_object();
            j.field("emulation_cpu_seconds", emu1 - emu0).field("emulation_load", wall > 0 ? (emu1 - emu0) / wall : 0.0);
            j.field("presenter_cpu_seconds", presenter1 - presenter0).field("presenter_load", wall > 0 ? (presenter1 - presenter0) / wall : 0.0).end_object();
            j.key("presenter").begin_object().field("presents", p1.presented - p0.presented).field("passes", p1.passes - p0.passes);
            j.field("pass_ms_mean", p1.passes > p0.passes ? (p1.pass_ms_sum - p0.pass_ms_sum) / static_cast<double>(p1.passes - p0.passes) : 0.0).end_object();
            j.key("emulation_thread_samples").json(samples);
            j.field("not_measured", "GPU time and per-zone timings are not measured in play (run --profile times the scheduler, events and I/O handlers headless); step 6 adds them");
            j.end_object();
            const fs::path file = debug_dir_ / std::format("perf_{}.json", time_stamp());
            write_text(file, j.text());
            std::lock_guard lock(perf_lock_);
            perf_done_ = display(file);
        } catch (const std::exception& ex) {
            std::lock_guard lock(perf_lock_);
            perf_error_ = ex.what();
        }
        perf_running_ = false;
    });
}

void App::debug_tick() {
    const u32 r = frame_capture_request_.load(std::memory_order_acquire);
    if (r & 0x80000000u) {
        frame_capture_request_.store(0);
        const u32 frame = r & 0x7FFFFFFFu;
        const fs::path dir = debug_dir_ / std::format("frame_{:06}_f9", frame);
        if (!frame) notify(std::format("The frame capture could not be written in {}. Is there room on that drive?", display(debug_dir_)), true);
        else notify(std::format("Frame capture: {} (read it with nintendogs-tool frame {}{})", display(dir), display(dir),
                           debug_pixel_.load() >= 0 ? std::format(" --pixel {},{},{}", (debug_pixel_.load() >> 16) ? "bottom" : "top", debug_pixel_.load() & 0xFF, (debug_pixel_.load() >> 8) & 0xFF) : std::string()));
    }
    std::string done, error;
    {
        std::lock_guard lock(perf_lock_);
        done.swap(perf_done_);
        error.swap(perf_error_);
    }
    if (!error.empty()) notify("Performance capture failed. " + error, true);
    if (!done.empty()) notify("Performance capture: " + done);
}

// ---- recording the session's input as an input script --------------------------------------------------------------------------------------

void App::start_script() {
    if (recording_script_) return;
    recording_script_ = true;
    recorded_pen_.clear();
    recorded_events_.clear();
    script_text_ = std::format("ndogs-input-script 1\n# Recorded by nintendogs on {} from {}: the buttons, the stylus and the lid at the frames they reached the game. The frames count from\n"
                               "# this session's start: played back from power on (nintendogs-tool run --script) it follows the same frames only from the same save.\n",
                               time_stamp(), display(save_file_));
    script_buttons_ = 0, script_lid_ = false, script_pen_ = false, script_x_ = script_y_ = -1;
    const s64 now = Pacer::now_ns();
    for (int b = 0; b < 12; ++b)
        if ((sent_buttons_ >> b) & 1) script_line(now, std::format("key down {}", kScriptButtons[b]));
    script_buttons_ = sent_buttons_;
    if (sent_lid_) script_line(now, "lid close"), script_lid_ = true;
    if (stylus_.sent.down) script_line(now, std::format("touch down {} {}", static_cast<int>(stylus_.sent.x), static_cast<int>(stylus_.sent.y)), true), script_pen_ = true;
    script_file_.clear();
    notify("Recording the input as a script.");
}

void App::script_line(s64 ns, std::string line, bool pen) {
    u64 at = pacer_.virtual_from_ns(ns);
    if (pen) at = recorded_pen_.push({at, stylus_.x, stylus_.y, stylus_.down});
    recorded_events_.emplace_back(at / kCyclesPerLine, std::move(line));
}

void App::stop_script() {
    if (!recording_script_) return;
    recording_script_ = false;
    script_file_ = fs::path("data/user/scripts") / std::format("session_{}.txt", time_stamp());
    try {
        std::error_code ec;
        fs::create_directories(script_file_.parent_path(), ec);
        // A short touch's delayed lift can land after a later keyboard event.
        std::stable_sort(recorded_events_.begin(), recorded_events_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        u64 frame = 0, scanline = 0;
        for (const auto& [at, command] : recorded_events_) {
            const u64 f = at / kLinesPerFrame + 1, line = at % kLinesPerFrame;
            if (f != frame) script_text_ += std::format("at {}\n", f), frame = f;
            if (line != scanline) script_text_ += std::format("line {}\n", line), scanline = line;
            script_text_ += command + "\n";
        }
        if (script_text_.size() > input_script::kMaxScriptBytes || recorded_events_.size() > input_script::kMaxEdits)
            fail("this recording is too long for an input script");
        write_text(script_file_, script_text_);
        recorded_events_.clear();
        notify(std::format("The input script is {}.", display(script_file_)));
    } catch (const std::exception& ex) {
        notify(std::format("The input script was not written: {}", ex.what()), true);
    }
}

void App::request_screenshot() { screenshot_requested_ = true; }

void App::write_screenshots() {
    std::vector<ScreenCapture> done;
    {
        std::lock_guard lock(capture_lock_);
        done.swap(captures_);
    }
    for (const ScreenCapture& c : done) {
        const std::vector<u32>& top = c.screen[0];
        const std::vector<u32>& bottom = c.screen[1];
        std::vector<u32> both(top);
        both.insert(both.end(), bottom.begin(), bottom.end());
        const std::string stamp = time_stamp();
        std::error_code ec;
        fs::create_directories(shot_dir_, ec);
        const std::string base = std::format("nintendogs_{}_frame{}", stamp, c.frame);
        try {
            write_png(shot_dir_ / (base + ".png"), 256, 384, both.data());
            if (settings_.screenshot_singles) {
                write_png(shot_dir_ / (base + "_top.png"), 256, 192, top.data());
                write_png(shot_dir_ / (base + "_bottom.png"), 256, 192, bottom.data());
            }
            std::println(stderr, "screenshot: {}", display(shot_dir_ / (base + ".png")));
        } catch (const std::exception& ex) {
            notify(std::format("The screenshot was not written. {}", ex.what()), true);
        }
    }
}

// Drain completed images during the run. Holding all requested frames until exit can exhaust
// the memory limit. Never hold a lock shared with the presenter while encoding or writing.
void App::write_script_captures() {
    if (screen_frames_.empty() && shot_frames_.empty()) return;
    std::vector<ScreenCapture> screens;
    std::vector<WindowShot> windows;
    {
        std::lock_guard lock(hash_lock_);
        screens.swap(screen_shots_);
    }
    {
        std::lock_guard lock(capture_lock_);
        windows.swap(window_shots_);
    }
    if (screens.empty() && windows.empty()) return;
    fs::create_directories(shot_dir_);
    for (const ScreenCapture& c : screens) {
        write_png(shot_dir_ / std::format("frame_{:06}_top.png", c.frame), 256, 192, c.screen[0].data());
        write_png(shot_dir_ / std::format("frame_{:06}_bottom.png", c.frame), 256, 192, c.screen[1].data());
    }
    for (const WindowShot& s : windows)
        write_png(shot_dir_ / std::format("window_frame_{:06}_window{}.png", s.frame, s.target), static_cast<u32>(s.capture.width), static_cast<u32>(s.capture.height), s.capture.rgba.data());
}

void App::update_title() {
    if (!wins_[0].window) return;
    const u64 v = pacer_.vblank_count();
    const s64 now = Pacer::now_ns();
    double hz = 0;
    if (last_title_ns_ && now > last_title_ns_) hz = static_cast<double>(v - last_title_vblanks_) * 1e9 / static_cast<double>(now - last_title_ns_);
    last_title_ns_ = now, last_title_vblanks_ = v;
    const std::string save_problem = saver_ ? saver_->failure_text() : std::string();
    const std::string text = std::format("Nintendogs: Best Friends  [{}{}]  {:.2f} Hz{}{}{}{}", layout_name(settings_.layout.kind), pads_.any() ? ", gamepad" : "", hz, pacer_.paused() ? "  PAUSED" : "", lid_closed_ ? "  LID CLOSED" : "", save_problem.empty() ? "" : "  ", save_problem);
    SDL_SetWindowTitle(wins_[0].window, text.c_str());
}

bool App::foreign_input(const SDL_Event& e) const {
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: return e.key.which != kInjectedId;
        case SDL_EVENT_MOUSE_MOTION: return e.motion.which != kInjectedId;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: return e.button.which != kInjectedId;
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
        case SDL_EVENT_PEN_DOWN:
        case SDL_EVENT_PEN_MOTION:
        case SDL_EVENT_PEN_UP:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

void App::handle(const SDL_Event& e) {
    if (script_mode_ && foreign_input(e)) return;
    if (overlay_input(e)) return;
    if (inject_mode_) {
        if (foreign_input(e)) {
            ++ignored_host_input_;
            return;
        }
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {   // the injected keys and stylus stay as the script holds them
            ++ignored_focus_losses_;
            return;
        }
    }
    switch (e.type) {
        case SDL_EVENT_QUIT: quit_ = true; break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
            const int slot = slot_of(e.window.windowID);
            if (slot < 0) break;
            if (slot == 1) {
                settings_.layout.kind = LayoutKind::vertical;
                sync_windows();
                overlay_->amend([&](Settings& s) {
                    s.layout.kind = settings_.layout.kind;
                    s.second_window_width = settings_.second_window_width, s.second_window_height = settings_.second_window_height, s.second_window_position = settings_.second_window_position;
                });
                save_settings();
            } else {
                quit_ = true;
            }
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_MAXIMIZED: relayout(); break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED: update_confinement(); break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            release_input(host_ns(e));
            update_confinement();
            SDL_ShowCursor();
            hover_slot_ = -1;
            publish_scene();
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (slot_of(e.window.windowID) == hover_slot_ && !stylus_.down) hover_slot_ = -1;
            publish_scene();
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: key_event(e.key); break;
        case SDL_EVENT_MOUSE_MOTION: {
            const int slot = slot_of(e.motion.windowID);
            if (slot < 0 || e.motion.which == SDL_TOUCH_MOUSEID || e.motion.which == SDL_PEN_MOUSEID) break;
            const float wx = mouse_pixel(e.motion.x, wins_[slot].sx), wy = mouse_pixel(e.motion.y, wins_[slot].sy);
            hover_slot_ = slot, hover_wx_ = wx, hover_wy_ = wy;
            float sx, sy;
            hover_over_bottom_ = window_to_screen(wins_[slot].layout.screen[1], wx, wy, sx, sy);
            last_pointer_ns_ = host_ns(e);
            pad_pointer_active_ = false;
            pointer_move(1, slot, wx, wy, host_ns(e));
            // The system cursor gives way to the drawn one over the touch screen (and while the stylus is held).
            if (settings_.cursor == CursorStyle::system) SDL_ShowCursor();
            else if (hover_over_bottom_ || (stylus_.down && stylus_.source == 1)) SDL_HideCursor();
            else SDL_ShowCursor();
            publish_scene();
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID && e.button.which != SDL_PEN_MOUSEID) {
                const int slot = slot_of(e.button.windowID);
                if (slot >= 0) pointer_down(1, slot, mouse_pixel(e.button.x, wins_[slot].sx), mouse_pixel(e.button.y, wins_[slot].sy), host_ns(e));
                publish_scene();
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID && e.button.which != SDL_PEN_MOUSEID) {
                pointer_up(1, host_ns(e));
                publish_scene();
            }
            break;
        case SDL_EVENT_FINGER_DOWN: {
            const int slot = slot_of(e.tfinger.windowID);
            if (slot < 0 || stylus_.down) break;
            touch_ = e.tfinger.touchID;
            finger_ = e.tfinger.fingerID;
            pointer_down(2, slot, finger_pixel(e.tfinger.x, wins_[slot].pw), finger_pixel(e.tfinger.y, wins_[slot].ph), host_ns(e));
            if (!stylus_.down) finger_ = 0;
            publish_scene();
            break;
        }
        case SDL_EVENT_FINGER_MOTION: {
            const int slot = slot_of(e.tfinger.windowID);
            if (slot >= 0 && e.tfinger.touchID == touch_ && e.tfinger.fingerID == finger_ && stylus_.source == 2)
                pointer_move(2, slot, finger_pixel(e.tfinger.x, wins_[slot].pw), finger_pixel(e.tfinger.y, wins_[slot].ph), host_ns(e));
            publish_scene();
            break;
        }
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (e.tfinger.touchID == touch_ && e.tfinger.fingerID == finger_ && stylus_.source == 2) pointer_up(2, host_ns(e));
            publish_scene();
            break;
        case SDL_EVENT_PEN_DOWN: {
            const int slot = slot_of(e.ptouch.windowID);
            if (slot >= 0 && !e.ptouch.eraser && !stylus_.down) {
                pen_ = e.ptouch.which;
                pointer_down(3, slot, e.ptouch.x * wins_[slot].sx, e.ptouch.y * wins_[slot].sy, host_ns(e));
            }
            publish_scene();
            break;
        }
        case SDL_EVENT_PEN_MOTION: {
            const int slot = slot_of(e.pmotion.windowID);
            if (slot >= 0 && e.pmotion.which == pen_ && stylus_.source == 3) pointer_move(3, slot, e.pmotion.x * wins_[slot].sx, e.pmotion.y * wins_[slot].sy, host_ns(e));
            publish_scene();
            break;
        }
        case SDL_EVENT_PEN_UP:
            if (e.ptouch.which == pen_) pointer_up(3, host_ns(e));
            publish_scene();
            break;
        case SDL_EVENT_AUDIO_DEVICE_ADDED:
        case SDL_EVENT_AUDIO_DEVICE_REMOVED: {
            std::string why;
            if (audio_.device_event(e.adevice, why)) {
                audio_error_ = why.empty() ? std::string() : "No sound: " + why;
                if (!why.empty()) notify(audio_error_, true);
            }
            if (mic_) mic_device_event(*mic_, e.adevice);
            last_lists_ns_ = 0;   // the overlay's device lists
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED: pads_.added(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_REMOVED: pads_.removed(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: pads_.on_button(e.gbutton.which, static_cast<SDL_GamepadButton>(e.gbutton.button), e.gbutton.down); break;
        default: break;
    }
}

void App::tick() {
    const s64 now = Pacer::now_ns();
    if (overlay_) {
        if (overlay_was_open_ && !overlay_->is_open()) close_overlay();   // it closed itself (Close, Escape, B)
        if (overlay_->is_open()) {
            overlay_tick(now);
            overlay_layer_->prepare();
        }
    }
    dialog_tick();
    debug_tick();
    if (args_.overlay_page >= 0 && !overlay_page_opened_ && pacer_.vblank_count() > 0) {   // --overlay-page: after the first VBlank, once the pacer has started
        overlay_page_opened_ = true;
        open_overlay();
        overlay_test_.opened_ns = now;
        overlay_test_.opened_vblank = pacer_.vblank_count();
    }
    if (args_.overlay_hold_ms > 0 && overlay_page_opened_ && !overlay_test_.closed && overlay_open() && now - overlay_test_.opened_ns >= static_cast<s64>(args_.overlay_hold_ms) * 1'000'000) {
        overlay_test_.last_open_vblank = pacer_.vblank_count();
        close_overlay();
        overlay_test_.closed = true;
        overlay_test_.held_ms = static_cast<double>(now - overlay_test_.opened_ns) / 1e6;
    }
    if (mic_) {
        u64 conversions = 0;
        {
            std::lock_guard lock(machine_lock_);
            if (machine_) conversions = machine_->mic->conversions();
        }
        mic_->update(static_cast<double>(now - run_start_ns_) / 1e9, conversions, ptt_down_, pacer_.paused() || overlay_open() || !SDL_GetKeyboardFocus(),
                     overlay_->showing_microphone() && SDL_GetKeyboardFocus());
        if (mic_->recording() && !mic_->open()) {
            mic_->stop_recording();
            notify("Recording failed. " + mic_->last_error(), true);
        } else if (mic_->recording() && mic_->recorded_seconds() >= MicCapture::kRecordSeconds) {
            overlay_command({OverlayAction::record_clip_stop, recording_key_});
        }
    }
    const float dt = last_tick_ns_ ? static_cast<float>(static_cast<double>(now - last_tick_ns_) / 1e9) : 0.0f;
    last_tick_ns_ = now;
    sdl_offset_ = now - static_cast<s64>(SDL_GetTicksNS());
    // Gamepad: buttons, and the pointer.
    if (retry_pen_) stylus_set(stylus_.source, stylus_.down, stylus_.x, stylus_.y, now);
    if (retry_buttons_) push_buttons(now);
    // Do not send the button used to dismiss the overlay to the game.
    if (wait_pad_release_) {
        float x, y;
        bool press;
        pads_.pointer(x, y, press);
        wait_pad_release_ = press || pads_.buttons() || pads_.action_held(ExtraAction::lid) ||
                            pads_.action_held(ExtraAction::push_to_talk) || pads_.action_held(ExtraAction::blow);
    }
    if (!wait_pad_release_ && pads_.any() && SDL_GetKeyboardFocus() && !script_mode_ && !inject_mode_ && !overlay_open()) {   // an injected script ignores the host's own input (foreign_input); the overlay takes it while open
        pad_buttons_ = pads_.buttons();
        if (const bool lid = pads_.action_held(ExtraAction::lid); lid != pad_lid_) {
            pad_lid_ = lid;
            if (lid) lid_closed_ = !lid_closed_;
        }
        if (const bool blow = pads_.action_held(ExtraAction::blow); blow != pad_blow_) {
            pad_blow_ = blow;
            send_blow();
        }
        if (const bool ptt = pads_.action_held(ExtraAction::push_to_talk); ptt != pad_ptt_) pad_ptt_ = ptt, ptt_down_ = key_ptt_ || pad_ptt_;
        float px, py;
        bool press;
        pads_.pointer(px, py, press);
        const bool centre = pads_.take_centre();
        if (centre) {
            pad_ptr_.centre();
            pad_pointer_active_ = true;
            last_pointer_ns_ = now;
        }
        pad_ptr_.step(dt, px, py);
        if (pad_ptr_.moved()) {
            pad_pointer_active_ = true;
            last_pointer_ns_ = now;
        }
        if (press != pad_pressing_) {
            pad_pressing_ = press;
            if (press && !stylus_.down) {
                stylus_.slot = wins_[1].window ? 1 : 0;
                if (wins_[stylus_.slot].layout.screen[1].visible) {
                    stylus_set(4, true, pad_ptr_.x(), pad_ptr_.y(), now);
                    pad_pointer_active_ = true;
                    last_pointer_ns_ = now;
                }
            } else {
                pointer_up(4, now);
            }
        } else if (press && stylus_.down && stylus_.source == 4 && (centre || pad_ptr_.moved())) {
            stylus_set(4, true, pad_ptr_.x(), pad_ptr_.y(), now);
        }
        push_buttons(now);
    } else if (pad_buttons_ || pad_lid_ || pad_ptt_ || pad_blow_ || pad_pressing_ || pad_pointer_active_) {
        pad_buttons_ = 0;
        pad_lid_ = pad_ptt_ = pad_blow_ = pad_pressing_ = pad_pointer_active_ = false;
        ptt_down_ = key_ptt_;
        send_blow();
        pointer_up(4, now);
        push_buttons(now);
    }
    if (overlay_ && overlay_->showing_microphone() && SDL_GetKeyboardFocus()) pad_ptt_ = pads_.action_held(ExtraAction::push_to_talk), ptt_down_ = key_ptt_ || pad_ptt_;   // as in overlay_input
    // Refresh both indicators after keyboard and controller input have settled.
    if (mic_) {
        const bool blowing = key_blow_ || pad_blow_;
        if (const int indicator = mic_->indicator(); indicator != mic_indicator_ || blowing != blow_indicator_) {
            mic_indicator_ = indicator;
            blow_indicator_ = blowing;
            publish_scene();
        }
    }
    // The drawn cursor goes when it has been idle (publish_scene decides; keep it fresh a few times a second), and the system cursor with it over the touch screen.
    if (now - last_publish_ns_ > 100'000'000 || (pad_pointer_active_ && pad_ptr_.moved())) {
        last_publish_ns_ = now;
        publish_scene();
        const bool over = hover_slot_ >= 0 && hover_over_bottom_;
        if (over && settings_.cursor != CursorStyle::system && !overlay_open()) SDL_HideCursor();
    }
    if (!press_keys_.empty() && pacer_.started() && pacer_.vblank_count() >= press_keys_.front().first) {
        const SDL_Scancode sc = SDL_GetScancodeFromName(press_key_names_.front().c_str());
        if (sc == SDL_SCANCODE_UNKNOWN) fail("--press-keys: '{}' is not a key name SDL knows", press_key_names_.front());
        for (bool down : {true, false}) {
            SDL_Event k{};
            k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            k.key.timestamp = SDL_GetTicksNS();
            k.key.windowID = wins_[0].id;
            k.key.which = kInjectedId;
            k.key.scancode = sc;
            k.key.down = down;
            if (!SDL_PushEvent(&k)) fail("cannot inject input event ({})", SDL_GetError());
        }
        press_keys_.pop_front();
        press_key_names_.pop_front();
    }
    if (inject_mode_) inject_step();
    if (!shot_at_.empty() && pacer_.vblank_count() >= *shot_at_.begin()) {
        shot_at_.erase(shot_at_.begin());
        request_screenshot();
    }
    write_screenshots();
    if (script_mode_) write_script_captures();
    if (now - last_title_ns_ > 500'000'000) update_title();
    if (emu_done_.load() && !quit_.load()) quit_ = true;
}

void App::inject_step() {
    // The script's events become real SDL events when their frame comes up in the paced run: the keyboard and the mouse take the same path a player's do.
    if (!pacer_.started()) return;   // the machine is still booting: its clock has not begun
    const u64 cycles = pacer_.virtual_from_ns(Pacer::now_ns());
    while (inject_next_ < inject_script_.events.size()) {
        const input_script::Event& ev = inject_script_.events[inject_next_];
        const u64 due = (ev.frame - 1) * kCyclesPerFrame + static_cast<u64>(ev.line) * 2130ull;
        if (due > cycles) break;
        ++inject_next_;
        // Buttons: a key event for each that changed.
        const u16 changed = static_cast<u16>(ev.keys ^ inject_state_.keys);
        const u8 ext_changed = static_cast<u8>(ev.ext ^ inject_state_.ext);
        auto key = [&](DsButton b, bool down) {
            const std::vector<std::string> names = binding_names(key_names_for(settings_, b));
            const SDL_Scancode sc = scancode_named(names.empty() ? std::string() : names.front(), "injected key");
            if (sc == SDL_SCANCODE_UNKNOWN) fail("--inject needs a key for {}", button_name(b));
            SDL_Event k{};
            k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            k.key.timestamp = SDL_GetTicksNS();
            k.key.windowID = wins_[0].id;
            k.key.which = kInjectedId;
            k.key.scancode = sc;
            k.key.down = down;
            if (!SDL_PushEvent(&k)) fail("cannot inject input event ({})", SDL_GetError());
        };
        for (u8 b = 0; b < 10; ++b)
            if (changed & (1u << b)) inject_due_.push_back(due), key(static_cast<DsButton>(b), !(ev.keys & (1u << b)));
        for (u8 b = 0; b < 2; ++b)
            if (ext_changed & (1u << b)) inject_due_.push_back(due), key(static_cast<DsButton>(10 + b), !(ev.ext & (1u << b)));
        if (ev.lid_closed != inject_state_.lid_closed) {
            if (lid_key_ == SDL_SCANCODE_UNKNOWN) fail("--inject needs a key for the lid");
            inject_due_.push_back(due);
            for (bool down : {true, false}) {
                SDL_Event k{};
                k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                k.key.timestamp = SDL_GetTicksNS();
                k.key.windowID = wins_[0].id;
                k.key.which = kInjectedId;
                k.key.scancode = lid_key_;
                k.key.down = down;
                if (!SDL_PushEvent(&k)) fail("cannot inject lid event ({})", SDL_GetError());
            }
        }
        inject_state_ = ev;
        // The stylus: motion to the pixel's centre in the window, then the button.
        const int slot = wins_[1].window ? 1 : 0;
        if (ev.pen) {
            if (!wins_[slot].layout.screen[1].visible) fail("--inject needs a visible touch screen");
            float wx, wy;
            screen_to_window(wins_[slot].layout.screen[1], static_cast<float>(ev.pen_x) + 0.5f, static_cast<float>(ev.pen_y) + 0.5f, wx, wy);
            SDL_Event m{};
            m.type = SDL_EVENT_MOUSE_MOTION;
            m.motion.timestamp = SDL_GetTicksNS();
            m.motion.windowID = wins_[slot].id;
            m.motion.which = kInjectedId;
            m.motion.x = wx / wins_[slot].sx, m.motion.y = wy / wins_[slot].sy;
            if (!SDL_PushEvent(&m)) fail("cannot inject input event ({})", SDL_GetError());
            if (!inject_pen_) {
                inject_due_.push_back(due);   // the press makes the live event; a motion before it makes none
                SDL_Event b{};
                b.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                b.button.timestamp = SDL_GetTicksNS();
                b.button.windowID = wins_[slot].id;
                b.button.which = kInjectedId;
                b.button.button = SDL_BUTTON_LEFT;
                b.button.down = true;
                b.button.x = m.motion.x, b.button.y = m.motion.y;
                if (!SDL_PushEvent(&b)) fail("cannot inject input event ({})", SDL_GetError());
            }
            else if (wx != inject_pen_x_ || wy != inject_pen_y_) inject_due_.push_back(due);   // a move of the held stylus
            inject_pen_x_ = wx, inject_pen_y_ = wy;
            inject_pen_ = true;
        } else if (inject_pen_) {
            inject_due_.push_back(due);
            SDL_Event b{};
            b.type = SDL_EVENT_MOUSE_BUTTON_UP;
            b.button.timestamp = SDL_GetTicksNS();
            b.button.windowID = wins_[slot].id;
            b.button.which = kInjectedId;
            b.button.button = SDL_BUTTON_LEFT;
            if (!SDL_PushEvent(&b)) fail("cannot inject input event ({})", SDL_GetError());
            inject_pen_ = false;
        }
    }
}

void App::init_video() {
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");   // touch and pen arrive as their own events: a mouse event made from them would press the stylus twice
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) fail("SDL could not start: {}", SDL_GetError());
    keymap_.configure(settings_);
    create_window(0);
    Uint32 count = 0;
    const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&count);
    VkOptions vo;
    vo.validation = args_.vk_validation;
    for (Uint32 i = 0; ext && i < count; ++i) vo.instance_extensions.emplace_back(ext[i]);
    vo.create_surface = make_surface;
    vo.surface_user = wins_[0].window;
    vk_init(vo);
    wins_[0].surface = vk().surface;
    ring_ = std::make_unique<PresentRing>(script_mode_, PresentRing::kMaxScale);
    ring_->set_render_scale(render_scale());
    presenter_ = std::make_unique<Presenter>(*ring_);
    overlay_layer_ = std::make_unique<OverlayLayer>(wins_[0].window, [this](float scale) { overlay_->draw(scale); }, [this] { return overlay_->is_open(); });
    presenter_->set_overlay(overlay_layer_.get());
    {
        std::lock_guard lock(shared_lock_);
        shared_[0].surface = wins_[0].surface;
        shared_[0].active = true;
    }
    pads_.open_all();
    relayout();
    sync_windows();
}

void App::start_threads() {
    // The presenter's thread.
    views_.reserve(2);
    presenter_thread_ = std::thread([this] {
        try {
            u64 drawn = ~0ull;
            for (;;) {
                // Once the producer has stopped there can be one last published frame.
                const bool finishing = presenter_quit_.load();

                std::vector<Presenter::View>& views = views_;
                views.clear();
                u64 version;
                {
                    std::unique_lock lock(shared_lock_);
                    version = scene_version_.load();
                    for (int s = 0; s < 2; ++s) {
                        SharedWindow& sw = shared_[s];
                        if (sw.active && sw.target == 0) {
                            sw.target = presenter_->add_target(sw.surface);
                        } else if (!sw.active && sw.target != 0) {
                            presenter_->remove_target(sw.target);
                            sw.target = 0;
                            shared_cv_.notify_all();
                        }
                        if (sw.active && sw.target) {
                            Presenter::View v;
                            v.target = sw.target;
                            v.scene = sw.scene;
                            v.pixel_width = sw.pw, v.pixel_height = sw.ph;
                            v.vsync = sw.vsync;
                            v.overlay = s == 0;
                            views.push_back(v);
                        }
                    }
                }
                const bool redraw = version != drawn || overlay_->is_open();   // the overlay animates and answers input even while the game is paused
                drawn = version;
                if (screenshot_requested_.exchange(false))
                    presenter_->capture_screens([this](ScreenCapture&& c) {
                        std::lock_guard lock(capture_lock_);
                        captures_.push_back(std::move(c));
                    });
                presenter_->pass(views, finishing ? 0 : 4, redraw);
                if (finishing) break;
            }
        } catch (const std::exception& ex) {
            std::println(stderr, "the presenter stopped: {}", ex.what());
            presenter_error_ = ex.what();
            quit_ = true;
            presenter_quit_ = true;
            shared_cv_.notify_all();
        }
        presenter_cpu_s_ = thread_cpu_seconds();
    });
    // The emulation thread: boots the machine and runs it.
    hooks_.live = (script_mode_ || !args_.script.empty()) ? nullptr : &live_;
    hooks_.pacer = &pacer_;
    hooks_.ring = ring_.get();
    hooks_.save_writer = saver_.get();
    hooks_.rtc_host_clock = !(script_mode_ || inject_mode_);
    hooks_.frame_capture_request = &frame_capture_request_;
    hooks_.debug_pixel = &debug_pixel_;
    hooks_.debug_dir = debug_dir_;
    if (!script_mode_ && !inject_mode_) {   // the player's profile; tests keep the defaults so that they repeat
        hooks_.owner_profile.nickname = utf16_nickname(settings_.profile.nickname, 10);
        hooks_.owner_profile.birth_month = static_cast<u8>(settings_.profile.birth_month);
        hooks_.owner_profile.birth_day = static_cast<u8>(settings_.profile.birth_day);
        hooks_.owner_profile.colour = static_cast<u8>(settings_.profile.colour);
        hooks_.owner_profile.language = static_cast<u8>(settings_.profile.language);
        hooks_.owner_profile.rtc_offset_seconds = settings_.clock_offset_seconds;
    }
    hooks_.booted = [this](Machine& m) {
        std::lock_guard lock(machine_lock_);
        machine_ = &m;
        if (quit_) m.request_stop();
        if (!script_mode_ && !args_.no_audio) sound_set_sink(m, &audio_);   // also when no device is open now: the overlay may open one (the sink drops samples meanwhile)
        if (mic_) {
            m.mic->set_source(mic_.get());
            m.mic->set_clip_bank(clip_bank_);
            m.mic->set_blow_level(blow_level_);
        }
        pacer_.start(!script_mode_);
    };
    hooks_.finished = [this] {
        std::lock_guard lock(machine_lock_);
        if (mic_ && machine_) {
            Mic* mm = machine_->mic.get();
            game_aux_conversions_ = mm->conversions(), game_aux_clipped_ = mm->clipped_conversions(), game_aux_amp_off_ = mm->amplifier_off_conversions();
        }
        machine_ = nullptr;
    };
    hooks_.stopped = [this](const std::string& report) {
        emu_report_ = report;
        const std::string text = report.substr(0, 1400);
        quit_ = true;
        if (args_.hidden || script_mode_ || inject_mode_) return;
        if (report.find("\"no_progress_ms\"") != std::string::npos) {   // the watchdog: the emulation made no progress; the process ends when the box closes
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The game stopped responding",
                                     "The game stopped responding: it made no progress for 5 seconds, and it will close now. The report of where it was is in "
                                     "data\\local\\reports\\run.json: please include it when you report this.", nullptr);
            return;
        }
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The game stopped",
                                 ("The game stopped on something that is not implemented yet or went wrong. The full report is in data\\local\\reports\\run.json.\n\n" + text).c_str(), nullptr);
    };
    emu_thread_ = std::thread([this] {
        try {
#if defined(NDOGS_HAVE_GUEST) || defined(NDOGS_PLAYER)
#ifdef NDOGS_HAVE_GUEST
            tables_install(&guest_tables());
#else
            if (!tables_installed()) fail("the game module is not loaded. To reinstall the game, first copy the data\\user folder (your save and settings) somewhere safe and remove the game's folder; then run KennelSetup.exe and copy data\\user back.");   // play.cpp loads it at start
#endif
            RunOptions ro;
            ro.frames = args_.frames;
            ro.script = script_mode_ ? args_.script : std::string();
            ro.rtc = args_.rtc.empty() ? ro.rtc : args_.rtc;
            ro.play = &hooks_;
            ro.watchdog_ms = 5000;   // a game that stops responding is reported (and can be closed) within seconds; waits, the pause and the overlay count as progress
            ro.vk_validation = args_.vk_validation;
            ro.touch_trace = args_.touch_trace;
            ro.touch_trace_frames = args_.touch_trace_frames;
            JsonWriter result;
            result.begin_object();
            emu_code_ = command_run(paths_, ro, result);
            result.end_object();
#else
            fail("this nintendogs was built without the translated game: run nintendogs-tool recompile --stage all, then build again");
#endif
        } catch (const Failure& f) {
            emu_error_ = f.what();
            emu_code_ = 3;
            std::println(stderr, "error: {}", f.what());
        } catch (const std::exception& e) {
            emu_error_ = e.what();
            emu_code_ = 3;
            std::println(stderr, "internal error: {}", e.what());
        }
        emu_cpu_s_ = thread_cpu_seconds();
        emu_done_ = true;
    });
}

void App::stop_threads() {
    quit_ = true;
    perf_abort_ = true;
    if (perf_thread_.joinable()) perf_thread_.join();
    pacer_.abort();
    {
        std::lock_guard lock(machine_lock_);
        if (machine_) machine_->request_stop();
    }
    if (emu_thread_.joinable()) emu_thread_.join();
    presenter_quit_ = true;
    if (ring_) ring_->wake();
    if (presenter_thread_.joinable()) presenter_thread_.join();
    if (!presenter_error_.empty()) {
        emu_error_ = presenter_error_;
        emu_code_ = 3;
    }
    {
        QueueGuard guard(QueueUser::presenter);
        vkQueueWaitIdle(vk().queue);
    }
    overlay_layer_->shutdown();
}

void App::finish_frame_hashes() {
    if (args_.frame_hashes.empty()) return;
    std::string text = "frame\ttop\tbottom\n";
    std::lock_guard lock(hash_lock_);
    for (const auto& h : hashes_) text += std::format("{}\t{:016x}\t{:016x}\n", h[0], h[1], h[2]);
    write_text(utf8_path(args_.frame_hashes), text);
}

void App::write_report(int code) {
    JsonWriter j;
    j.begin_object().field("command", "nintendogs").field("mode", script_mode_ ? "script" : inject_mode_ ? "inject" : "play");
    j.field("ok", code == 0).field("exit_code", code);
    if (!emu_error_.empty()) j.field("error", emu_error_);
    const Pacer::Stats ps = pacer_.stats();
    j.key("pacing").begin_object().field("paced", !script_mode_).field("vblanks_measured", ps.vblanks).field("lateness_mean_us", ps.lateness_mean_us).field("lateness_p99_us", ps.lateness_p99_us).field("lateness_max_us", ps.lateness_max_us);
    j.field("earliness_max_us", ps.earliness_max_us).field("resyncs", ps.resyncs).field("waits", ps.waits);
    j.key("worst_vblanks").begin_array();
    for (const auto& w : ps.worst)
        if (w.vblank) j.begin_object().field("vblank", w.vblank).field("late_us", w.us).end_object();
    j.end_array().end_object();
    if (presenter_) {
        const Presenter::Stats s = presenter_->stats();
        j.key("presenter").begin_object().field("passes", s.passes).field("frames_taken", s.new_frames).field("presented", s.presented).field("redraws", s.redraws).field("swapchains", s.swapchains).field("out_of_date", s.out_of_date);
        j.field("present_mode", s.present_mode).field("width", s.width).field("height", s.height);
        j.field("pass_ms_mean", s.passes ? s.pass_ms_sum / static_cast<double>(s.passes) : 0.0).field("pass_ms_max", s.pass_ms_max);
        j.field("present_ms_mean", s.presented ? s.present_ms_sum / static_cast<double>(s.presented) : 0.0).field("present_ms_max", s.present_ms_max).end_object();
    }
    if (ring_) {
        const PresentRing::Stats s = ring_->stats();
        j.key("ring").begin_object().field("published", s.published).field("dropped", s.dropped).field("taken", s.taken).end_object();
    }
    {
        const SaveWriter::Stats s = save_stats_;
        j.key("save").begin_object().field("file", display(save_file_)).field("requests", s.requests).field("writes", s.writes).field("failures", s.failures).field("retries", s.retries).field("failing_at_exit", s.failing).field("kept_as", display(s.kept_as));
        if (!s.last_error.empty()) j.field("last_error", s.last_error);
        j.end_object();
    }
    j.key("threads_cpu_seconds").begin_object().field("wall", wall_s_).field("emulation", emu_cpu_s_).field("presenter", presenter_cpu_s_).field("main", main_cpu_s_).end_object();
    j.field("vblanks", pacer_.vblank_count());
    if (inject_mode_) {
        const double us = 1e6 / static_cast<double>(kMasterClockHz);
        j.key("inject_stamping_jitter").begin_object().field("events", jitter_.count).field("mean_us", jitter_.count ? jitter_.sum / static_cast<double>(jitter_.count) * us : 0.0).field("min_us", jitter_.min * us).field("max_us", jitter_.max * us);
        j.field("note", "virtual time the live event was stamped with minus the scripted time of the event it was made from").end_object();
        j.key("inject_ignored").begin_object().field("host_input_events", ignored_host_input_).field("focus_losses", ignored_focus_losses_);
        j.field("note", "the machine's own mouse, keyboard, touch, pen and gamepad input, and focus changes, ignored while the script is injected").end_object();
    }
    if (vk_ready()) {
        vk_report(j);
        vk_queue_lock_report(j);
    }
    audio_.report(j);
    if (mic_) {
        j.key("microphone");
        JsonWriter m;
        mic_->report(m);
        j.json(m.text());
    }
    if (args_.overlay_page >= 0)
        j.key("overlay").begin_object().field("opened_at_vblank", overlay_test_.opened_vblank).field("vblank_when_closed", overlay_test_.last_open_vblank).field("held_ms", overlay_test_.held_ms).field("closed", overlay_test_.closed).end_object();
    j.field("input_events_dropped", live_.dropped());
    j.field("gamepads", pads_.describe());
    j.end_object();
    write_text(paths_.local / "reports" / "nintendogs.json", j.text());
}

int App::run() {
    script_mode_ = !args_.script.empty();
    inject_mode_ = !args_.inject.empty();
    if (script_mode_ && inject_mode_) fail("--script and --inject are two ways to drive the game: use one");
    init_settings();
    if (inject_mode_) {
        const std::vector<u8> bytes = read_file(utf8_path(args_.inject), input_script::kMaxScriptBytes);
        inject_script_ = input_script::parse(std::string(bytes.begin(), bytes.end()), args_.inject);
        if (!inject_script_.mic_events.empty()) fail("--inject supports keyboard and pointer events. Use --script for microphone input.");
    }
    if (!args_.window_shots.empty())
        for (u64 f : parse_frame_list(args_.window_shots, "--window-shots")) shot_frames_.insert(f);
    if (!args_.screenshot_at.empty())
        for (u64 f : parse_frame_list(args_.screenshot_at, "--screenshot-at")) shot_at_.insert(f);
    for (size_t at = 0; at < args_.press_keys.size();) {
        size_t end = args_.press_keys.find(',', at);
        if (end == std::string::npos) end = args_.press_keys.size();
        const std::string item = args_.press_keys.substr(at, end - at);
        at = end + 1;
        const size_t colon = item.find(':');
        if (colon == std::string::npos) fail("--press-keys wants FRAME:KEY, not '{}'", item);
        u64 frame = 0;
        const auto [p, ec] = std::from_chars(item.data(), item.data() + colon, frame);
        if (ec != std::errc{} || p != item.data() + colon || frame == 0 || (!press_keys_.empty() && frame < press_keys_.back().first))
            fail("--press-keys requires positive frame numbers in order");
        press_keys_.emplace_back(frame, SDL_SCANCODE_UNKNOWN);
        press_key_names_.push_back(item.substr(colon + 1));
    }
    if (!args_.screens.empty())
        for (u64 f : parse_frame_list(args_.screens, "--screens")) screen_frames_.insert(f);
    // The save: the player's own, or in a scripted run a blank scratch one (the run must repeat).
    if ((script_mode_ || inject_mode_) && args_.save_file.empty()) {
        save_file_ = paths_.local / "play_scratch.sav";
        write_file(save_file_, std::vector<u8>(kSaveBytes, 0xFF));
    } else {
        save_lock_.emplace(save_file_);
    }
    hooks_.save_image = save_load(save_file_, false);
    init_video();
    if (script_mode_) {
        presenter_->set_frame_hook([this](const ScreenCapture& c) {
            const std::vector<u32>& top = c.screen[0];
            const std::vector<u32>& bottom = c.screen[1];
            const std::array<u64, 3> row{c.frame, fnv_screen(top), fnv_screen(bottom)};
            std::lock_guard lock(hash_lock_);
            if (!args_.frame_hashes.empty()) hashes_.push_back(row);
            if (screen_frames_.contains(c.frame)) screen_shots_.push_back(c);
        });
        if (!shot_frames_.empty())
            presenter_->set_window_capture([this](u64 frame, int) { return shot_frames_.contains(frame); },
                                           [this](u64 frame, int target, WindowCapture&& c) {
                                               std::lock_guard lock(capture_lock_);
                                               window_shots_.push_back({frame, target, std::move(c)});
                                           });
    }
    saver_ = std::make_unique<SaveWriter>(save_file_);
    if (!script_mode_ && !args_.no_audio) {
        AudioOutput::Settings as;
        as.enabled = settings_.audio_enabled;
        as.volume = settings_.audio_volume;
        as.target_latency_ms = settings_.audio_latency_ms;
        as.device = settings_.audio_device;
        std::string why;
        if (!audio_.open(as, why)) {
            std::println(stderr, "nintendogs: no sound: {}", why);
            if (as.enabled) audio_error_ = "No sound: " + why;
        } else std::println(stderr, "nintendogs: sound on {}", audio_.device_name());
    }
    init_mic();
    resolve_action_keys();
    run_start_ns_ = Pacer::now_ns();
    std::string main_error;
    try {
        start_threads();
        if (args_.overlay_page >= 0) overlay_->open_page(std::clamp(args_.overlay_page, 0, SettingsOverlay::kPages - 1));   // opened once the game runs (tick)
        SDL_AddEventWatch(live_resize, this);
        std::println(stderr, "nintendogs: {} layout, {}, gamepads: {}; save {}", layout_name(settings_.layout.kind), vsync_ ? "vsync" : "no vsync", pads_.describe(), display(save_file_));
        while (!quit_.load()) {
            SDL_Event e;
            if (SDL_WaitEventTimeout(&e, 2)) {
                sdl_offset_ = Pacer::now_ns() - static_cast<s64>(SDL_GetTicksNS());
                do {
                    handle(e);
                } while (SDL_PollEvent(&e));
            }
            tick();
        }
    } catch (const std::exception& ex) {
        main_error = ex.what();
        std::println(stderr, "error: {}", ex.what());
    }
    SDL_RemoveEventWatch(live_resize, this);
    // Wind down: the machine stops, the presenter stops, the save is flushed, the files are written.
    main_cpu_s_ = thread_cpu_seconds();
    wall_s_ = static_cast<double>(Pacer::now_ns() - run_start_ns_) / 1e9;
    stop_threads();
    if (recording_script_) stop_script();
    if (mic_ && mic_->recording()) mic_->stop_recording();
    if (!main_error.empty() && emu_error_.empty()) {
        emu_error_ = main_error;
        emu_code_ = 3;
    }
    audio_.close();
    if (mic_) {
        mic_->finish(static_cast<double>(Pacer::now_ns() - run_start_ns_) / 1e9);
        write_mic_diagnostic();
    }
    save_stats_ = saver_->finish();   // writes what is pending, or keeps it beside the save
    write_screenshots();
    finish_frame_hashes();
    write_script_captures();
    if (!script_mode_ && !inject_mode_ && !args_.no_save_settings) {
        remember_window(0);
        remember_window(1);
        save_settings();
    }
    int code = save_stats_.failing ? 3 : emu_code_;
    try {
        if (!args_.pacing_trace.empty()) {
            std::string text = "vblank\tlate_us\n";
            const u64 last = pacer_.vblank_count();
            const std::vector<float> series = pacer_.lateness(0, last);
            for (size_t i = 0; i < series.size(); ++i) text += std::format("{}\t{:.1f}\n", last - series.size() + i + 1, series[i]);
            write_text(utf8_path(args_.pacing_trace), text);
        }
        write_report(code);
    } catch (const std::exception& ex) {
        std::println(stderr, "Could not write the run report. {}", ex.what());
        code = 3;
    }
    // The import, now that the game has written its last save; then one box for everything the player must know.
    PlayEnd end;
    end.error = emu_error_, end.started = pacer_.started();
    if (save_stats_.failing) end.save_file = display(save_file_), end.save_error = save_stats_.last_error, end.save_kept_as = display(save_stats_.kept_as);
    end.import = !import_save_.empty(), end.restart = restart_;
    const bool restart = restart_ && end.error.empty() && end.save_error.empty();
    if (restart && end.import) {
        try {
            const fs::path backup = save_import(import_save_, save_file_);
            std::println(stderr, "nintendogs: imported {} (the save it replaces is {})", display(import_save_), backup.empty() ? "none" : display(backup));
        } catch (const std::exception& ex) {
            end.import_error = ex.what();
        }
    }
    tell_player(play_end_text(end));
    presenter_.reset();
    ring_.reset();
    if (wins_[1].surface) SDL_Vulkan_DestroySurface(vk().instance, wins_[1].surface, nullptr);
    vk_shutdown();
    for (int i = 0; i < 2; ++i) {
        if (wins_[i].window) {
            SDL_DestroyWindow(wins_[i].window);
        }
    }
    pads_.close_all();
    SDL_Quit();
    std::fflush(stdout);
    std::fflush(stderr);
    save_lock_.reset();
    if (restart)
        if (const u32 error = start_program_again(args_.started_in, false)) tell_player(std::format("The game could not be started again (Windows error {}). Please open it yourself.", error));
    return code;
}

// A box over the game, or after it. Never in a run without a player, which would wait for someone to close it.
void App::tell_player(const std::string& text) {
    if (text.empty()) return;
    std::println(stderr, "nintendogs: {}", text);
    if (!args_.hidden && !script_mode_ && !inject_mode_) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Nintendogs: Best Friends", text.c_str(), nullptr);
}

}  // namespace

int play_main(const InstallPaths& paths, const PlayArgs& args) {
    App app(paths, args);
    return app.run();
}

}  // namespace ndogs
