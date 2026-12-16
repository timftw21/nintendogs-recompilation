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
#include <cmath>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <format>
#include <map>
#include <mutex>
#include <print>
#include <set>
#include <thread>

#include "common/file.h"
#include "common/frame_list.h"
#include "common/input_script.h"
#include "common/json.h"
#include "cpu/dispatch.h"
#include "graphics/png.h"
#include "graphics/present_ring.h"
#include "graphics/presenter.h"
#include "system/live_input.h"
#include "system/devices.h"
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
#include "ui/pointer.h"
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
    void relayout();
    void publish_scene();
    void save_settings();
    void update_title();
    void request_screenshot();
    void write_screenshots();
    void inject_step();
    void finish_frame_hashes();
    s64 host_ns(const SDL_Event& e) const { return static_cast<s64>(e.common.timestamp) + sdl_offset_; }

    // ---- state
    const InstallPaths& paths_;
    PlayArgs args_;
    Settings settings_;
    fs::path settings_path_, save_file_, shot_dir_;
    bool script_mode_ = false, inject_mode_ = false;
    Win wins_[2];
    KeyMap keymap_;
    Gamepads pads_;
    ControllerPointer pad_ptr_;
    u16 key_buttons_ = 0, pad_buttons_ = 0, sent_buttons_ = 0;
    bool lid_closed_ = false, sent_lid_ = false, buttons_sent_once_ = false;
    struct Stylus {
        bool down = false;
        int source = 0;   // 1 mouse, 2 finger, 3 pen, 4 controller
        int slot = 1;
        float x = 0, y = 0;
        bool sent_down = false;
        float sent_x = -1, sent_y = -1;
    } stylus_;
    SDL_FingerID finger_ = 0;
    bool pad_pressing_ = false;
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
    std::string emu_error_, emu_report_;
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
    void note_injected(const LiveEvent& e);
    PlayHooks hooks_;
    AudioOutput audio_;
    // The microphone (DESIGN.txt section 15): the capture (main thread opens and closes the device), the keys, and the machine's Mic once it exists.
    std::unique_ptr<MicCapture> mic_;
    std::atomic<Mic*> mic_machine_{nullptr};
    std::vector<std::shared_ptr<const MicClip>> clip_bank_;
    std::vector<std::pair<SDL_Scancode, int>> clip_keys_;
    SDL_Scancode ptt_key_ = SDL_SCANCODE_UNKNOWN, blow_key_ = SDL_SCANCODE_UNKNOWN;
    bool ptt_down_ = false;
    int last_indicator_ = 0;
    std::string mic_diagnostic_file_;
    void init_mic();
    void write_mic_diagnostic();
    u64 game_aux_conversions_ = 0, game_aux_clipped_ = 0, game_aux_amp_off_ = 0;   // taken when the machine finishes
    void mic_key(const SDL_KeyboardEvent& k);
};

int App::slot_of(SDL_WindowID id) const {
    for (int i = 0; i < 2; ++i)
        if (wins_[i].window && wins_[i].id == id) return i;
    return -1;
}

void App::init_settings() {
    settings_path_ = args_.settings_file.empty() ? fs::path("data/user/settings.json") : utf8_path(args_.settings_file);
    settings_ = settings_load(settings_path_);
    LayoutSettings& l = settings_.layout;
    if (!args_.layout.empty()) l.kind = parse_kind(args_.layout);
    if (args_.rotation >= 0) l.rotation = args_.rotation & 3;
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
    pad_ptr_ = ControllerPointer(settings_);
    pads_.configure(settings_);
    save_file_ = args_.save_file.empty() ? fs::path("data/user/save/nintendogs.sav") : utf8_path(args_.save_file);
    shot_dir_ = args_.shot_dir.empty() ? fs::path("data/user/screenshots") : utf8_path(args_.shot_dir);
}

void App::save_settings() {
    if (args_.no_save_settings || script_mode_ || inject_mode_) return;
    try {
        settings_save(settings_path_, settings_);
    } catch (const std::exception& e) {
        std::println(stderr, "settings were not saved: {}", e.what());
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
    if (slot == 1) {
        // The second window opens beside the first.
        int x = 0, y = 0, fw = 0, fh = 0;
        SDL_GetWindowPosition(wins_[0].window, &x, &y);
        SDL_GetWindowSize(wins_[0].window, &fw, &fh);
        SDL_SetWindowPosition(w.window, x + fw + 16, y);
    }
    if (fullscreen_ && slot == 0) SDL_SetWindowFullscreen(w.window, true);
}

void App::destroy_window(int slot) {
    Win& w = wins_[slot];
    if (!w.window) return;
    {
        // The presenter drops its swap chain before the surface goes.
        std::unique_lock lock(shared_lock_);
        shared_[slot].active = false;
        scene_version_.fetch_add(1);
        shared_cv_.wait_for(lock, std::chrono::seconds(5), [&] { return shared_[slot].target == 0; });
    }
    if (w.surface) SDL_Vulkan_DestroySurface(vk().instance, w.surface, nullptr);
    SDL_DestroyWindow(w.window);
    w = Win{};
}

void App::sync_windows() {
    const bool want_second = settings_.layout.kind == LayoutKind::separate;
    if (want_second && !wins_[1].window) {
        create_window(1);
        wins_[1].surface = make_surface(vk().instance, wins_[1].window);
        relayout();   // sizes first, then the presenter may add the target
        std::lock_guard lock(shared_lock_);
        shared_[1].surface = wins_[1].surface;
        shared_[1].active = true;
    } else if (!want_second && wins_[1].window) {
        if (stylus_.down && stylus_.slot == 1) stylus_set(stylus_.source, false, 0, 0, Pacer::now_ns());
        destroy_window(1);
    }
    relayout();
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
        scene.mic_indicator = mic_ ? mic_->indicator() : 0;
        // The drawn cursor: the stylus where it is while it is down (clamped to the screen), else the mouse over the touch screen, else the controller's pointer; hidden when idle.
        CursorDraw& c = scene.cursor;
        const bool idle = settings_.cursor_idle_hide_seconds > 0 && static_cast<double>(now - last_pointer_ns_) / 1e9 > settings_.cursor_idle_hide_seconds;
        const bool styled = settings_.cursor != CursorStyle::system && settings_.cursor != CursorStyle::none;
        const ScreenPlacement& bottom = w.layout.screen[1];
        if (styled && bottom.visible && !idle) {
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
        if (!args_.cursor_at.empty() && bottom.visible) {
            float cx = 0, cy = 0;
            if (std::sscanf(args_.cursor_at.c_str(), "%f,%f", &cx, &cy) == 2) {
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
    if (buttons_sent_once_ && mask == sent_buttons_ && lid_closed_ == sent_lid_) return;
    LiveEvent e;
    e.kind = LiveEvent::Kind::buttons;
    e.host_ns = ns;
    e.keys = keyinput_from(mask);
    e.ext = extkeyin_from(mask);
    e.lid_closed = lid_closed_;
    live_.push(e);
    note_injected(e);
    sent_buttons_ = mask;
    sent_lid_ = lid_closed_;
    buttons_sent_once_ = true;
}

void App::stylus_set(int source, bool down, float x, float y, s64 ns) {
    if (stylus_.down && stylus_.source != source) return;   // one stylus at a time: the first source to touch holds it
    if (!down && !stylus_.down) return;
    stylus_.down = down;
    if (down) {
        stylus_.source = source;
        stylus_.x = std::clamp(x, 0.0f, 255.999f), stylus_.y = std::clamp(y, 0.0f, 191.999f);
    } else {
        stylus_.source = 0;
    }
    if (down == stylus_.sent_down && (!down || (stylus_.x == stylus_.sent_x && stylus_.y == stylus_.sent_y))) return;
    LiveEvent e;
    e.kind = LiveEvent::Kind::pen;
    e.host_ns = ns;
    e.down = down;
    e.x = stylus_.x, e.y = stylus_.y;
    live_.push(e);
    note_injected(e);
    stylus_.sent_down = down;
    stylus_.sent_x = stylus_.x, stylus_.sent_y = stylus_.y;
    // Confinement while the stylus is held: the pointer cannot leave the window.
    if (settings_.confine == Confine::held && source == 1 && wins_[stylus_.slot].window) SDL_SetWindowMouseGrab(wins_[stylus_.slot].window, down);
}

void App::pointer_down(int source, int slot, float wx, float wy, s64 ns) {
    if (slot < 0 || !wins_[slot].window) return;
    float sx, sy;
    if (!window_to_screen(wins_[slot].layout.screen[1], wx, wy, sx, sy)) return;   // the gap, the top screen and the margins never touch
    stylus_.slot = slot;
    stylus_set(source, true, sx, sy, ns);
    last_pointer_ns_ = ns;
}

void App::pointer_move(int source, int slot, float wx, float wy, s64 ns) {
    if (!stylus_.down || stylus_.source != source || slot < 0 || !wins_[stylus_.slot].window) return;
    float sx, sy;
    window_to_screen_clamped(wins_[stylus_.slot].layout.screen[1], wx, wy, sx, sy);   // past the edge the stylus stays on it while held
    stylus_set(source, true, sx, sy, ns);
}

void App::pointer_up(int source, s64 ns) {
    if (stylus_.down && stylus_.source == source) stylus_set(source, false, 0, 0, ns);
}

void App::key_event(const SDL_KeyboardEvent& k) {
    const u16 buttons = keymap_.buttons_for(k.scancode);
    if (buttons) {
        // One key may drive several buttons and a button several keys: recount from the keyboard's own state.
        u16 mask = 0;
        int count = 0;
        const bool* state = SDL_GetKeyboardState(&count);
        for (int sc = 0; sc < count; ++sc)
            if (state[sc]) mask |= keymap_.buttons_for(static_cast<SDL_Scancode>(sc));
        // A synthesised key event (--inject) does not change SDL's own keyboard state: take its effect directly.
        if (inject_mode_) {
            if (k.down) key_buttons_ |= buttons;
            else key_buttons_ &= static_cast<u16>(~buttons);
        } else {
            key_buttons_ = mask;
        }
        push_buttons(static_cast<s64>(k.timestamp) + sdl_offset_);
    }
    mic_key(k);
    if (k.down && !k.repeat) hotkey(k.scancode, k.mod);
}

void App::init_mic() {
    if (script_mode_ || args_.no_mic) return;   // a scripted run is deterministic and has no devices; a live (inject) run has them
    MicCapture::Config c;
    c.enabled = settings_.mic_enabled;
    c.device = settings_.mic_device;
    c.gain = settings_.mic_gain;
    c.gate = settings_.mic_gate;
    c.push_to_talk = settings_.mic_push_to_talk;
    mic_diagnostic_file_ = !args_.mic_diagnostic.empty() ? args_.mic_diagnostic : settings_.mic_diagnostic ? "data/user/mic-diagnostic.json" : "";
    c.diagnostic = !mic_diagnostic_file_.empty();
    mic_ = std::make_unique<MicCapture>(make_sdl_mic_backend());
    mic_->configure(c);
    auto scancode = [](const std::string& name, const char* what) {
        if (name.empty()) return SDL_SCANCODE_UNKNOWN;
        const SDL_Scancode s = SDL_GetScancodeFromName(name.c_str());
        if (s == SDL_SCANCODE_UNKNOWN) std::println(stderr, "nintendogs: microphone: {} '{}' is not a key name (settings.json): ignored", what, name);
        return s;
    };
    ptt_key_ = scancode(settings_.mic_push_to_talk_key, "push_to_talk_key");
    blow_key_ = scancode(settings_.mic_blow_key, "blow_key");
    for (const auto& [key, file] : settings_.mic_clips) {
        const SDL_Scancode s = scancode(key, "clips key");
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
        clip_keys_.emplace_back(s, static_cast<int>(clip_bank_.size()));
        clip_bank_.push_back(std::move(clip));
    }
    std::println(stderr, "nintendogs: microphone: opens only while the game samples it{}; push-to-talk {} ({}), blow {}, {} clip key(s)", settings_.mic_push_to_talk ? " and the push-to-talk key is held" : "", settings_.mic_push_to_talk ? "on" : "off", settings_.mic_push_to_talk_key, settings_.mic_blow_key, clip_keys_.size());
}

void App::mic_key(const SDL_KeyboardEvent& k) {
    if (!mic_) return;
    if (k.scancode == ptt_key_) ptt_down_ = k.down;
    Mic* mm = mic_machine_.load(std::memory_order_acquire);
    if (!mm) return;
    if (k.scancode == blow_key_) mm->set_blow_held(k.down);
    if (k.down && !k.repeat)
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
        case SDL_SCANCODE_F4:
            lid_closed_ = !lid_closed_;
            push_buttons(Pacer::now_ns());
            break;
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
            fullscreen_ = !fullscreen_;
            settings_.fullscreen = fullscreen_;
            if (wins_[0].window) SDL_SetWindowFullscreen(wins_[0].window, fullscreen_);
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

void App::request_screenshot() { screenshot_requested_ = true; }

void App::write_screenshots() {
    std::vector<ScreenCapture> done;
    {
        std::lock_guard lock(capture_lock_);
        done.swap(captures_);
    }
    for (const ScreenCapture& c : done) {
        const std::vector<u32>& top = c.engine_a_upper ? c.engine[0] : c.engine[1];
        const std::vector<u32>& bottom = c.engine_a_upper ? c.engine[1] : c.engine[0];
        std::vector<u32> both(top);
        both.insert(both.end(), bottom.begin(), bottom.end());
        const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        std::tm tm{};
        localtime_s(&tm, &t);
        char stamp[32];
        std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tm);
        std::error_code ec;
        fs::create_directories(shot_dir_, ec);
        const std::string base = std::format("nintendogs_{}_frame{}", stamp, c.frame);
        write_png(shot_dir_ / (base + ".png"), 256, 384, both.data());
        if (settings_.screenshot_singles) {
            write_png(shot_dir_ / (base + "_top.png"), 256, 192, top.data());
            write_png(shot_dir_ / (base + "_bottom.png"), 256, 192, bottom.data());
        }
        std::println(stderr, "screenshot: {}", display(shot_dir_ / (base + ".png")));
    }
}

void App::update_title() {
    if (!wins_[0].window) return;
    const u64 v = pacer_.vblank_count();
    const s64 now = Pacer::now_ns();
    double hz = 0;
    if (last_title_ns_ && now > last_title_ns_) hz = static_cast<double>(v - last_title_vblanks_) * 1e9 / static_cast<double>(now - last_title_ns_);
    last_title_ns_ = now, last_title_vblanks_ = v;
    const std::string save_problem = saver_ ? saver_->failure_text() : std::string();
    const std::string text = std::format("Nintendogs: Best Friends  [{}{}]  {:.2f} Hz{}{}{}", layout_name(settings_.layout.kind), pads_.any() ? ", gamepad" : "", hz, pacer_.paused() ? "  PAUSED" : "", save_problem.empty() ? "" : "  ", save_problem);
    SDL_SetWindowTitle(wins_[0].window, text.c_str());
}

void App::handle(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_QUIT: quit_ = true; break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
            const int slot = slot_of(e.window.windowID);
            if (slot == 1) {
                settings_.layout.kind = LayoutKind::vertical;
                sync_windows();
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
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            key_buttons_ = 0;
            push_buttons(host_ns(e));
            if (stylus_.down && stylus_.source != 4) pointer_up(stylus_.source, host_ns(e));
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
            if (slot < 0) break;
            const float wx = e.motion.x * wins_[slot].sx, wy = e.motion.y * wins_[slot].sy;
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
                if (slot >= 0) pointer_down(1, slot, e.button.x * wins_[slot].sx, e.button.y * wins_[slot].sy, host_ns(e));
                publish_scene();
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                pointer_up(1, host_ns(e));
                publish_scene();
            }
            break;
        case SDL_EVENT_FINGER_DOWN: {
            const int slot = slot_of(e.tfinger.windowID);
            if (slot < 0 || stylus_.down) break;
            finger_ = e.tfinger.fingerID;
            pointer_down(2, slot, e.tfinger.x * static_cast<float>(wins_[slot].pw), e.tfinger.y * static_cast<float>(wins_[slot].ph), host_ns(e));
            if (!stylus_.down) finger_ = 0;
            publish_scene();
            break;
        }
        case SDL_EVENT_FINGER_MOTION: {
            const int slot = slot_of(e.tfinger.windowID);
            if (slot >= 0 && e.tfinger.fingerID == finger_ && stylus_.source == 2)
                pointer_move(2, slot, e.tfinger.x * static_cast<float>(wins_[slot].pw), e.tfinger.y * static_cast<float>(wins_[slot].ph), host_ns(e));
            publish_scene();
            break;
        }
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (e.tfinger.fingerID == finger_ && stylus_.source == 2) pointer_up(2, host_ns(e));
            publish_scene();
            break;
        case SDL_EVENT_PEN_DOWN: {
            const int slot = slot_of(e.ptouch.windowID);
            if (slot >= 0 && !e.ptouch.eraser) pointer_down(3, slot, e.ptouch.x * wins_[slot].sx, e.ptouch.y * wins_[slot].sy, host_ns(e));
            publish_scene();
            break;
        }
        case SDL_EVENT_PEN_MOTION: {
            const int slot = slot_of(e.pmotion.windowID);
            if (slot >= 0 && stylus_.source == 3) pointer_move(3, slot, e.pmotion.x * wins_[slot].sx, e.pmotion.y * wins_[slot].sy, host_ns(e));
            publish_scene();
            break;
        }
        case SDL_EVENT_PEN_UP:
            pointer_up(3, host_ns(e));
            publish_scene();
            break;
        case SDL_EVENT_GAMEPAD_ADDED: pads_.added(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_REMOVED: pads_.removed(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: pads_.on_button(e.gbutton.which, static_cast<SDL_GamepadButton>(e.gbutton.button), e.gbutton.down); break;
        default: break;
    }
}

void App::tick() {
    const s64 now = Pacer::now_ns();
    if (mic_) {
        Mic* mm = mic_machine_.load(std::memory_order_acquire);
        mic_->update(static_cast<double>(now - run_start_ns_) / 1e9, mm ? mm->conversions() : 0, ptt_down_);
        if (const int indicator = mic_->indicator(); indicator != last_indicator_) {
            last_indicator_ = indicator;
            publish_scene();
        }
    }
    const float dt = last_tick_ns_ ? static_cast<float>(static_cast<double>(now - last_tick_ns_) / 1e9) : 0.0f;
    last_tick_ns_ = now;
    sdl_offset_ = now - static_cast<s64>(SDL_GetTicksNS());
    // Gamepad: buttons, and the pointer.
    if (pads_.any()) {
        pad_buttons_ = pads_.buttons();
        float px, py;
        bool press;
        pads_.pointer(px, py, press);
        if (pads_.take_centre()) {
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
            if (press) {
                stylus_.slot = wins_[1].window ? 1 : 0;
                if (wins_[stylus_.slot].layout.screen[1].visible) {
                    stylus_set(4, true, pad_ptr_.x(), pad_ptr_.y(), now);
                    pad_pointer_active_ = true;
                    last_pointer_ns_ = now;
                }
            } else {
                pointer_up(4, now);
            }
        } else if (press && stylus_.down && stylus_.source == 4 && pad_ptr_.moved()) {
            stylus_set(4, true, pad_ptr_.x(), pad_ptr_.y(), now);
        }
        push_buttons(now);
    } else if (pad_buttons_) {
        pad_buttons_ = 0;
        push_buttons(now);
    }
    // The drawn cursor goes when it has been idle (publish_scene decides; keep it fresh a few times a second), and the system cursor with it over the touch screen.
    if (now - last_publish_ns_ > 100'000'000 || (pad_pointer_active_ && pad_ptr_.moved())) {
        last_publish_ns_ = now;
        publish_scene();
        const bool over = hover_slot_ >= 0 && hover_over_bottom_;
        if (over && settings_.cursor != CursorStyle::system) SDL_HideCursor();
    }
    if (!press_keys_.empty() && pacer_.started() && pacer_.vblank_count() >= press_keys_.front().first) {
        const SDL_Scancode sc = SDL_GetScancodeFromName(press_key_names_.front().c_str());
        if (sc == SDL_SCANCODE_UNKNOWN) fail("--press-keys: '{}' is not a key name SDL knows", press_key_names_.front());
        for (bool down : {true, false}) {
            SDL_Event k{};
            k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            k.key.timestamp = SDL_GetTicksNS();
            k.key.windowID = wins_[0].id;
            k.key.scancode = sc;
            k.key.down = down;
            SDL_PushEvent(&k);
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
            const std::string names = key_names_for(settings_, b);
            const std::string first = names.substr(0, names.find(','));
            const SDL_Scancode sc = SDL_GetScancodeFromName(first.c_str());
            SDL_Event k{};
            k.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            k.key.timestamp = SDL_GetTicksNS();
            k.key.windowID = wins_[0].id;
            k.key.scancode = sc;
            k.key.down = down;
            SDL_PushEvent(&k);
        };
        for (u8 b = 0; b < 10; ++b)
            if (changed & (1u << b)) inject_due_.push_back(due), key(static_cast<DsButton>(b), !(ev.keys & (1u << b)));
        for (u8 b = 0; b < 2; ++b)
            if (ext_changed & (1u << b)) inject_due_.push_back(due), key(static_cast<DsButton>(10 + b), !(ev.ext & (1u << b)));
        inject_state_.keys = ev.keys, inject_state_.ext = ev.ext;
        // The stylus: motion to the pixel's centre in the window, then the button.
        const int slot = wins_[1].window ? 1 : 0;
        if (ev.pen) {
            float wx, wy;
            screen_to_window(wins_[slot].layout.screen[1], static_cast<float>(ev.pen_x) + 0.5f, static_cast<float>(ev.pen_y) + 0.5f, wx, wy);
            SDL_Event m{};
            m.type = SDL_EVENT_MOUSE_MOTION;
            m.motion.timestamp = SDL_GetTicksNS();
            m.motion.windowID = wins_[slot].id;
            m.motion.x = wx / wins_[slot].sx, m.motion.y = wy / wins_[slot].sy;
            SDL_PushEvent(&m);
            if (!inject_pen_) {
                inject_due_.push_back(due);   // the press makes the live event; a motion before it makes none
                SDL_Event b{};
                b.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
                b.button.timestamp = SDL_GetTicksNS();
                b.button.windowID = wins_[slot].id;
                b.button.button = SDL_BUTTON_LEFT;
                b.button.down = true;
                b.button.x = m.motion.x, b.button.y = m.motion.y;
                SDL_PushEvent(&b);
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
            b.button.button = SDL_BUTTON_LEFT;
            SDL_PushEvent(&b);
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
    ring_ = std::make_unique<PresentRing>(script_mode_);
    presenter_ = std::make_unique<Presenter>(*ring_);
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
        u64 drawn = ~0ull;
        while (!presenter_quit_.load()) {
            std::vector<Presenter::View>& views = views_;
            views.clear();
            {
                std::unique_lock lock(shared_lock_);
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
                        views.push_back(v);
                    }
                }
            }
            const u64 version = scene_version_.load();
            const bool redraw = version != drawn;
            drawn = version;
            if (screenshot_requested_.exchange(false))
                presenter_->capture_screens([this](ScreenCapture&& c) {
                    std::lock_guard lock(capture_lock_);
                    captures_.push_back(std::move(c));
                });
            try {
                presenter_->pass(views, 4, redraw);
            } catch (const Failure& f) {
                std::println(stderr, "the presenter stopped: {}", f.what());
                emu_error_ = f.what();
                emu_code_ = 3;
                quit_ = true;
                presenter_cpu_s_ = thread_cpu_seconds();
                return;
            }
        }
        presenter_cpu_s_ = thread_cpu_seconds();
    });
    // The emulation thread: boots the machine and runs it.
    hooks_.live = (script_mode_ || !args_.script.empty()) ? nullptr : &live_;
    hooks_.pacer = &pacer_;
    hooks_.ring = ring_.get();
    hooks_.save_writer = saver_.get();
    hooks_.rtc_host_clock = !(script_mode_ || inject_mode_);
    hooks_.rtc_offset_seconds = settings_.clock_offset_seconds;
    hooks_.booted = [this](Machine& m) {
        {
            std::lock_guard lock(machine_lock_);
            machine_ = &m;
        }
        if (audio_.is_open()) sound_set_sink(m, &audio_);
        if (mic_) {
            m.mic->set_source(mic_.get());
            m.mic->set_clip_bank(clip_bank_);
            m.mic->set_blow_level(settings_.mic_blow_level);
            mic_machine_.store(m.mic.get(), std::memory_order_release);
        }
        pacer_.start(!script_mode_);
    };
    hooks_.finished = [this] {
        if (Mic* mm = mic_machine_.load(std::memory_order_acquire)) {
            game_aux_conversions_ = mm->conversions(), game_aux_clipped_ = mm->clipped_conversions(), game_aux_amp_off_ = mm->amplifier_off_conversions();
        }
        mic_machine_.store(nullptr, std::memory_order_release);
        std::lock_guard lock(machine_lock_);
        machine_ = nullptr;
    };
    hooks_.stopped = [this](const std::string& report) {
        emu_report_ = report;
        const std::string text = report.substr(0, 1400);
        quit_ = true;
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The game stopped",
                                 ("The game stopped on something that is not implemented yet or went wrong. The full report is in data\\local\\reports\\run.json.\n\n" + text).c_str(), nullptr);
    };
    emu_thread_ = std::thread([this] {
        try {
#ifdef NDOGS_HAVE_GUEST
            tables_install(&guest_tables());
            RunOptions ro;
            ro.frames = args_.frames;
            ro.script = script_mode_ ? args_.script : std::string();
            ro.rtc = args_.rtc.empty() ? ro.rtc : args_.rtc;
            ro.play = &hooks_;
            ro.watchdog_ms = 60000;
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
    pacer_.abort();
    {
        std::lock_guard lock(machine_lock_);
        if (machine_) machine_->request_stop();
    }
    if (emu_thread_.joinable()) emu_thread_.join();
    presenter_quit_ = true;
    if (ring_) ring_->wake();
    if (presenter_thread_.joinable()) presenter_thread_.join();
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
        j.key("save").begin_object().field("file", display(save_file_)).field("requests", s.requests).field("writes", s.writes).field("failures", s.failures).field("retries", s.retries).field("failing_at_exit", s.failing);
        if (!s.last_error.empty()) j.field("last_error", s.last_error);
        j.end_object();
    }
    j.key("threads_cpu_seconds").begin_object().field("wall", wall_s_).field("emulation", emu_cpu_s_).field("presenter", presenter_cpu_s_).field("main", main_cpu_s_).end_object();
    j.field("vblanks", pacer_.vblank_count());
    if (inject_mode_) {
        const double us = 1e6 / static_cast<double>(kMasterClockHz);
        j.key("inject_stamping_jitter").begin_object().field("events", jitter_.count).field("mean_us", jitter_.count ? jitter_.sum / static_cast<double>(jitter_.count) * us : 0.0).field("min_us", jitter_.min * us).field("max_us", jitter_.max * us);
        j.field("note", "virtual time the live event was stamped with minus the scripted time of the event it was made from").end_object();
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
    j.field("input_events_dropped", live_.dropped());
    j.field("gamepads", pads_.describe());
    j.end_object();
    try {
        write_text(paths_.local / "reports" / "nintendogs.json", j.text());
    } catch (...) {
    }
}

int App::run() {
    script_mode_ = !args_.script.empty();
    inject_mode_ = !args_.inject.empty();
    if (script_mode_ && inject_mode_) fail("--script and --inject are two ways to drive the game: use one");
    init_settings();
    if (inject_mode_) {
        const std::vector<u8> bytes = read_file(utf8_path(args_.inject));
        inject_script_ = input_script::parse(std::string(bytes.begin(), bytes.end()), args_.inject);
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
        press_keys_.emplace_back(std::strtoull(item.c_str(), nullptr, 10), SDL_SCANCODE_UNKNOWN);
        press_key_names_.push_back(item.substr(colon + 1));
    }
    if (!args_.screens.empty())
        for (u64 f : parse_frame_list(args_.screens, "--screens")) screen_frames_.insert(f);
    // The save: the player's own, or in a scripted run a blank scratch one (the run must repeat).
    if ((script_mode_ || inject_mode_) && args_.save_file.empty()) {
        save_file_ = paths_.local / "play_scratch.sav";
        write_file(save_file_, std::vector<u8>(kSaveBytes, 0xFF));
    }
    hooks_.save_image = save_load(save_file_, false);
    init_video();
    if (script_mode_) {
        presenter_->set_frame_hook([this](const ScreenCapture& c) {
            const std::vector<u32>& top = c.engine_a_upper ? c.engine[0] : c.engine[1];
            const std::vector<u32>& bottom = c.engine_a_upper ? c.engine[1] : c.engine[0];
            const std::array<u64, 3> row{c.frame, fnv_screen(top), fnv_screen(bottom)};
            std::lock_guard lock(hash_lock_);
            hashes_.push_back(row);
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
        std::string why;
        if (!audio_.open(as, why)) std::println(stderr, "nintendogs: no sound: {}", why);
        else std::println(stderr, "nintendogs: sound on {}", audio_.device_name());
    }
    init_mic();
    run_start_ns_ = Pacer::now_ns();
    start_threads();
    std::println(stderr, "nintendogs: {} layout, {}, gamepads: {}; save {}", layout_name(settings_.layout.kind), vsync_ ? "vsync" : "no vsync", pads_.describe(), display(save_file_));
    try {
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
        emu_error_ = ex.what();
        emu_code_ = 3;
        std::println(stderr, "error: {}", ex.what());
    }
    // Wind down: the machine stops, the presenter stops, the save is flushed, the files are written.
    main_cpu_s_ = thread_cpu_seconds();
    wall_s_ = static_cast<double>(Pacer::now_ns() - run_start_ns_) / 1e9;
    stop_threads();
    audio_.close();
    if (mic_) {
        mic_->finish(static_cast<double>(Pacer::now_ns() - run_start_ns_) / 1e9);
        write_mic_diagnostic();
    }
    save_stats_ = saver_->finish();   // writes what is pending (a failed image gets one last try)
    write_screenshots();
    finish_frame_hashes();
    for (const ScreenCapture& c : screen_shots_) {
        std::error_code ec;
        fs::create_directories(shot_dir_, ec);
        const std::vector<u32>& top = c.engine_a_upper ? c.engine[0] : c.engine[1];
        const std::vector<u32>& bottom = c.engine_a_upper ? c.engine[1] : c.engine[0];
        write_png(shot_dir_ / std::format("frame_{:06}_top.png", c.frame), 256, 192, top.data());
        write_png(shot_dir_ / std::format("frame_{:06}_bottom.png", c.frame), 256, 192, bottom.data());
    }
    {
        std::lock_guard lock(capture_lock_);
        std::error_code ec;
        for (const WindowShot& s : window_shots_) {
            fs::create_directories(shot_dir_, ec);
            write_png(shot_dir_ / std::format("window_frame_{:06}_window{}.png", s.frame, s.target), static_cast<u32>(s.capture.width), static_cast<u32>(s.capture.height), s.capture.rgba.data());
        }
    }
    if (!script_mode_ && !inject_mode_ && !args_.no_save_settings) {
        for (int i = 0; i < 2; ++i)
            if (wins_[i].window && !fullscreen_) {
                int w = 0, h = 0;
                SDL_GetWindowSize(wins_[i].window, &w, &h);
                (i == 0 ? settings_.window_width : settings_.second_window_width) = w;
                (i == 0 ? settings_.window_height : settings_.second_window_height) = h;
            }
        save_settings();
    }
    if (save_stats_.failing && !script_mode_ && !inject_mode_)
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "The save was not written", ("The game's save could not be written to " + display(save_file_) + ".\n\n" + save_stats_.last_error + "\n\nThe save of this session is lost unless the problem is fixed and the game is played on.").c_str(), nullptr);
    const int code = emu_code_;
    if (!args_.pacing_trace.empty()) {
        std::string text = "vblank\tlate_us\n";
        const std::vector<float>& series = pacer_.series();
        for (size_t i = 0; i < series.size(); ++i) text += std::format("{}\t{:.1f}\n", i + 1, series[i]);
        write_text(utf8_path(args_.pacing_trace), text);
    }
    write_report(code);
    presenter_.reset();
    ring_.reset();
    if (vk().surface) vkDestroySurfaceKHR(vk().instance, vk().surface, nullptr);
    vk().surface = VK_NULL_HANDLE;
    for (int i = 0; i < 2; ++i) {
        if (wins_[i].window) {
            if (i == 1 && wins_[i].surface) SDL_Vulkan_DestroySurface(vk().instance, wins_[i].surface, nullptr);
            SDL_DestroyWindow(wins_[i].window);
        }
    }
    SDL_Quit();
    std::fflush(stdout);
    std::fflush(stderr);
    return code;
}

}  // namespace

int play_main(const InstallPaths& paths, const PlayArgs& args) {
    App app(paths, args);
    return app.run();
}

}  // namespace ndogs
