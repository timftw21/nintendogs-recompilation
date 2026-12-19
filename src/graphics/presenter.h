#pragma once
// The presenter (DESIGN.txt section 13): the swap chain of the game window and the drawing of the two screens into it, from the frames the composer leaves in the present ring
// (graphics/present_ring.h). It runs on its own thread and the screens are never copied to the CPU for display: a fragment shader reads the ring slot's buffer and the nearest, sharp
// bilinear or bilinear filter happens there. The window's layout (ui/layout.h) arrives per pass; the cursor is drawn over the screens, never into them.
//
// Not for use outside src/graphics: it includes the Vulkan headers.

#include <volk.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "graphics/present_ring.h"
#include "ui/layout.h"

namespace ndogs {

// What the presenter draws last into a view that asks for it: the settings overlay (graphics/overlay_layer.h, in the game executable only). Both run on the presenter's thread.
class PresenterOverlay {
public:
    virtual ~PresenterOverlay() = default;
    // Before the pass records: true when there is something to draw into a swap chain of this format.
    virtual bool frame(VkFormat format, u32 image_count) = 0;
    // Inside the pass's rendering, after the screens, cursor and input indicators.
    virtual void record(VkCommandBuffer cmd) = 0;
};

struct CursorDraw {
    bool visible = false;
    int style = 0;   // 0 stylus, 1 crosshair, 2 arrow
    float x = 0, y = 0;   // window pixels: the hotspot
};

struct PresentScene {
    Layout layout;
    ScreenFilter filter = ScreenFilter::nearest;
    CursorDraw cursor;
    int mic_indicator = 0;   // 0 none, 1 the microphone is being captured (a red disc in the top right corner), 2 waiting for the push-to-talk key (grey)
    bool blow_indicator = false;   // blue wind symbol while the blow control is held
    float background[4] = {0.04f, 0.04f, 0.06f, 1.0f};
};

// The two screens of a frame as the composer made them, top then bottom (256x192 RGBA8 words each, R in the low byte).
struct ScreenCapture {
    std::vector<u32> screen[2];
    u64 frame = 0;
};
struct WindowCapture {
    int width = 0, height = 0;
    std::vector<u32> rgba;   // R in the low byte
};

class Presenter {
public:
    explicit Presenter(PresentRing& ring);
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    // A window's surface becomes a target (the presenter's thread only: the same thread that calls pass). The surface stays the caller's: remove_target before it is destroyed.
    int add_target(VkSurfaceKHR surface);
    void remove_target(int target);

    struct View {
        int target = 0;
        PresentScene scene;
        int pixel_width = 0, pixel_height = 0;
        bool vsync = true;
        bool overlay = false;   // the settings overlay (set_overlay) is drawn over this view while it is visible
    };
    // The settings overlay's ImGui layer (graphics/overlay_layer.h), drawn last into the views that ask for it. Set before the thread starts.
    void set_overlay(PresenterOverlay* overlay) { overlay_ = overlay; }
    // A window with no screens (the installer, src/setup/installer_window.cpp): every pass that asks to redraw draws the background and the overlay, though no frame ever came.
    void set_frameless(bool frameless) { frameless_ = frameless; }
    struct Result {
        bool new_frame = false;
        u64 frame = 0;
        int presented = 0;
    };
    // One pass of the presenter's thread: takes the newest frame the ring holds, waiting up to `timeout_ms` for one; draws it into every view's window and presents (it draws again the frame
    // it showed last when none came and `redraw` asks: the cursor moved, the layout or a window changed). `vsync` picks FIFO, otherwise mailbox or immediate, per window.
    Result pass(const std::vector<View>& views, u32 timeout_ms, bool redraw);

    // Diagnostics and the F12 screenshot. `screens`: the screens of the next frame shown, read back after the GPU is done with it; `done` runs on the presenter's thread.
    void capture_screens(std::function<void(ScreenCapture&&)> done) { screens_request_ = std::move(done); }
    // Every frame taken is read back and handed over, in order (a scripted run that records what is presented); the ring should then be lossless.
    void set_frame_hook(std::function<void(const ScreenCapture&)> hook) { frame_hook_ = std::move(hook); }
    // The window's own pixels (what the player sees) of the frames `wanted` says yes to, for tests and documentation.
    void set_window_capture(std::function<bool(u64 frame, int target)> wanted, std::function<void(u64 frame, int target, WindowCapture&&)> done) {
        window_wanted_ = std::move(wanted);
        window_done_ = std::move(done);
    }

    struct Stats {
        u64 passes = 0, presented = 0, new_frames = 0, redraws = 0, swapchains = 0, out_of_date = 0;
        double pass_ms_sum = 0, pass_ms_max = 0;
        double present_ms_sum = 0, present_ms_max = 0;   // time inside vkQueuePresentKHR (held under the queue lock)
        std::string present_mode;
        int width = 0, height = 0;
    };
    Stats stats() const { std::lock_guard guard(stats_lock_); return published_stats_; }

private:
    struct InFlight {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquire = VK_NULL_HANDLE;
    };
    struct Target {
        int id = 0;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent{};
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
        bool vsync = true, stale = true, can_read = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        Buffer window_buffer;
        std::vector<VkImage> images;
        std::vector<VkImageView> views;
        std::vector<VkSemaphore> render_done;
        InFlight flight[2];
        u32 flight_next = 0;
    };
    Target* find(int id);
    void init();
    void destroy();
    static void init_flight(InFlight& f, bool acquire);
    static void destroy_flight(InFlight& f);
    bool create_swapchain(Target& t, const VkSurfaceCapabilitiesKHR& caps, VkExtent2D extent, bool vsync);
    void read_screens(bool hook);
    void destroy_swapchain(Target& t);
    void destroy_target(Target& t);
    void release_finished();
    bool draw(Target& t, const View& view, bool new_frame);
    VkPipeline pipeline_for(VkFormat format);

    PresentRing& ring_;
    std::vector<std::unique_ptr<Target>> targets_;
    int next_target_ = 1;
    VkSemaphore done_timeline_ = VK_NULL_HANDLE;
    u64 done_value_ = 0;
    InFlight transfer_;
    // pipeline
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline bgra_ = VK_NULL_HANDLE, rgba_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[PresentRing::kSlots] = {};
    // the frame on screen and the slots the presenter still holds (slot -> the done value of the last submit that read it)
    bool have_current_ = false, frameless_ = false;
    PresentRing::Frame current_;
    struct Held {
        u32 slot;
        u64 last_value;
    };
    std::vector<Held> held_;
    Buffer screens_readback_;
    std::function<void(ScreenCapture&&)> screens_request_;
    std::function<void(const ScreenCapture&)> frame_hook_;
    std::function<bool(u64, int)> window_wanted_;
    std::function<void(u64, int, WindowCapture&&)> window_done_;
    Stats stats_, published_stats_;
    mutable std::mutex stats_lock_;
    PresenterOverlay* overlay_ = nullptr;
};

}  // namespace ndogs
