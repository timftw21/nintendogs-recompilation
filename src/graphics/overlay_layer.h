#pragma once
// The main thread updates ImGui's SDL3 backend. The presenter builds the settings pages and records the draw data with the Vulkan backend,
// which draws into the game window's swap chain image after the screens (dynamic rendering, the presenter's own pass). The pages themselves are
// ui/overlay.h (pure ImGui). ImGui's texture uploads submit to the shared queue: they run under the queue lock, before the presenter's own submit.
//
// For src/graphics and src/ui/play_app.cpp only: Vulkan and SDL.

#include <volk.h>

#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "common/bytes.h"
#include "graphics/presenter.h"

struct SDL_Window;
union SDL_Event;

namespace ndogs {

class OverlayLayer final : public PresenterOverlay {
public:
    // `build` makes the overlay's ImGui windows (between NewFrame and Render) with the display's content scale; `visible` says whether to draw at all.
    OverlayLayer(SDL_Window* window, std::function<void(float scale)> build, std::function<bool()> visible);
    OverlayLayer(const OverlayLayer&) = delete;
    OverlayLayer& operator=(const OverlayLayer&) = delete;

    // Main thread. Process SDL events while the event's storage is still valid. The gamepads arriving and leaving belong here even while the overlay is closed: ImGui lists them only then.
    void process_event(const SDL_Event& e);
    void prepare();
    void clear_input();
    bool visible() const { return visible_(); }

    // The presenter supplies the swap chain format and records a prepared frame.
    bool frame(VkFormat format, u32 image_count) override;
    void record(VkCommandBuffer cmd) override;
    void shutdown();   // main thread, after the presenter has stopped and the queue is idle

private:
    void init_platform();
    void apply_scale(float scale);
    void init_renderer(VkFormat format, u32 image_count);
    void flush_copy();

    SDL_Window* window_;
    std::function<void(float)> build_;
    std::function<bool()> visible_;
    std::mutex lock_;
    bool platform_ = false, ready_ = false, prepared_ = false;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    float scale_ = 0;
    std::string paste_;
    std::optional<std::string> copy_;
};

}  // namespace ndogs
