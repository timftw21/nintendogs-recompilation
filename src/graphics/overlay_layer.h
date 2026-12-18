#pragma once
// The overlay's Dear ImGui context (DESIGN.txt section 11), on the presenter's thread: the SDL3 platform backend, fed with the events the main thread queues while the overlay is open,
// and the Vulkan renderer backend, which draws into the game window's swap chain image after the screens (dynamic rendering, the presenter's own pass). The pages themselves are
// ui/overlay.h (pure ImGui). ImGui's texture uploads submit to the shared queue: they run under the queue lock, before the presenter's own submit.
//
// For src/graphics and src/ui/play_app.cpp only: Vulkan and SDL.

#include <volk.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "graphics/presenter.h"

struct SDL_Window;
union SDL_Event;

namespace ndogs {

class OverlayLayer final : public PresenterOverlay {
public:
    // `build` makes the overlay's ImGui windows (between NewFrame and Render) with the display's content scale; `visible` says whether to draw at all.
    OverlayLayer(SDL_Window* window, std::function<void(float scale)> build, std::function<bool()> visible);
    ~OverlayLayer() override;
    OverlayLayer(const OverlayLayer&) = delete;
    OverlayLayer& operator=(const OverlayLayer&) = delete;

    // The main thread: an input event for the overlay (a text event's text is copied).
    void queue_event(const SDL_Event& e);
    bool visible() const { return visible_(); }

    // The presenter's thread. frame: when visible, the ImGui frame for a swap chain of this format (made at the first use), and its texture uploads; true when there is
    // something to draw. record: inside the presenter's rendering pass. shutdown: before the device goes, with the GPU idle.
    bool frame(VkFormat format, u32 image_count) override;
    void record(VkCommandBuffer cmd) override;
    void shutdown();

private:
    struct Queued;
    void init(VkFormat format, u32 image_count);

    SDL_Window* window_;
    std::function<void(float)> build_;
    std::function<bool()> visible_;
    std::mutex lock_;
    std::vector<Queued>* events_;   // under lock_ (the type is SDL's: defined in the .cpp)
    bool ready_ = false, drawn_ = false;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
};

}  // namespace ndogs
