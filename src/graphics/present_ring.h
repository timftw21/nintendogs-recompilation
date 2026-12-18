#pragma once
// The hand-off of finished frames from the composer (emulation thread) to the presenter (its own thread), by GPU buffers and a timeline semaphore, with no CPU wait on either side's GPU
// work: after the composer's passes, its command buffer copies the two screens (top, bottom: 2 x 256 x 192 RGBA8 words, then, at an internal resolution above 1, the same two screens at
// 256*scale x 192*scale) into a free slot of this ring and the same submit signals
// the timeline with the frame's value; the presenter's submit waits for that value on the GPU, draws from the slot's buffer and, when its own submit has completed, releases the slot.
//
// Slots: a slot is free, being composed, published (the newest frame not yet taken) or busy (taken by the presenter). Normally an unseen published frame is replaced by the next one (the
// presenter shows the newest; a frame the monitor never showed is dropped, counted). In lossless mode (scripted runs that record what is presented) the composer waits for the presenter
// to take each frame instead. Not for use outside src/graphics (Vulkan types).

#include <volk.h>

#include <atomic>
#include <condition_variable>
#include <mutex>

#include "graphics/vk_device.h"

namespace ndogs {

class PresentRing {
public:
    static constexpr u32 kSlots = 4;
    static constexpr VkDeviceSize kBytes = 2ull * 256 * 192 * 4;   // the native screens at the start of every slot
    static constexpr u32 kMaxScale = 4;
    static constexpr VkDeviceSize scaled_bytes(u32 scale) { return 2ull * (256 * scale) * (192 * scale) * 4; }

    // `max_scale`: the largest internal resolution a slot holds (1 to kMaxScale).
    explicit PresentRing(bool lossless, u32 max_scale = 1);
    ~PresentRing();
    PresentRing(const PresentRing&) = delete;
    PresentRing& operator=(const PresentRing&) = delete;

    // ---- the composer's side (one thread)
    // A slot to copy into and the timeline value the frame's submit signals. In lossless mode waits (at most `wait_ms`, then the run stops) for the presenter to take the last frame.
    struct Claim {
        u32 slot = 0;
        u64 value = 0;
        VkBuffer buffer = VK_NULL_HANDLE;
    };
    Claim claim(u64 wait_ms);
    // After the frame's submit: it is the newest frame. `scale`: its internal resolution (above 1 the finer screens follow the native ones).
    void publish(const Claim& claim, u64 frame, u32 scale = 1);
    // The internal resolution the player asked for (the main thread sets it, the composer reads it each frame), within 1 and max_scale().
    void set_render_scale(u32 scale) { requested_scale_.store(scale < 1 ? 1 : scale > max_scale_ ? max_scale_ : scale, std::memory_order_relaxed); }
    u32 render_scale() const { return requested_scale_.load(std::memory_order_relaxed); }
    u32 max_scale() const { return max_scale_; }

    // ---- the presenter's side (one thread)
    struct Frame {
        u32 slot = 0;
        u64 value = 0, frame = 0;
        u32 scale = 1;
        VkBuffer buffer = VK_NULL_HANDLE;
    };
    // The newest published frame not yet taken, waiting up to `timeout_ms` for one; false when none came. The slot is busy until release().
    bool take(Frame& out, u32 timeout_ms);
    void release(u32 slot);
    VkSemaphore timeline() const { return timeline_; }
    VkBuffer buffer(u32 slot) const { return buffers_[slot].buffer; }
    void wake();   // ends a take() wait early (something other than a frame needs the presenter)

    struct Stats {
        u64 published = 0, dropped = 0, taken = 0;
    };
    Stats stats() const;

private:
    enum class State : u8 { free, composing, published, busy };
    bool lossless_;
    u32 max_scale_ = 1;
    std::atomic<u32> requested_scale_{1};
    VkSemaphore timeline_ = VK_NULL_HANDLE;
    Buffer buffers_[kSlots];
    State state_[kSlots] = {};
    u64 frame_of_[kSlots] = {}, value_of_[kSlots] = {};
    u32 scale_of_[kSlots] = {};
    u64 next_value_ = 1;
    int latest_ = -1;
    bool woken_ = false;
    mutable std::mutex lock_;
    std::condition_variable cv_;
    Stats stats_;
};

}  // namespace ndogs
