#include "graphics/present_ring.h"

#include <chrono>
#include <format>

namespace ndogs {

PresentRing::PresentRing(bool lossless, u32 max_scale) : lossless_(lossless), max_scale_(max_scale < 1 ? 1 : max_scale > kMaxScale ? kMaxScale : max_scale) {
    VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    ti.initialValue = 0;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    si.pNext = &ti;
    vk_check(vkCreateSemaphore(vk().device, &si, nullptr, &timeline_), "vkCreateSemaphore (timeline)");
    try {
        const VkDeviceSize bytes = kBytes + (max_scale_ > 1 ? scaled_bytes(max_scale_) : 0);
        for (Buffer& b : buffers_) b = create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, BufferKind::device, "present slot");
    } catch (...) {
        for (Buffer& b : buffers_) destroy_buffer(b);
        vkDestroySemaphore(vk().device, timeline_, nullptr);
        throw;
    }
}

PresentRing::~PresentRing() {
    if (!vk_ready()) return;
    {
        QueueGuard lock(QueueUser::presenter);
        vkDeviceWaitIdle(vk().device);
    }
    for (Buffer& b : buffers_) destroy_buffer(b);
    if (timeline_) vkDestroySemaphore(vk().device, timeline_, nullptr);
}

PresentRing::Claim PresentRing::claim(u64 wait_ms) {
    std::unique_lock lock(lock_);
    auto free_slot = [&]() -> int {
        for (u32 i = 0; i < kSlots; ++i)
            if (state_[i] == State::free) return static_cast<int>(i);
        return -1;
    };
    int s = -1;
    if (lossless_) {
        // Every frame is shown: a published frame the presenter has not taken yet holds the composer back (and one slot is always free besides).
        if (!cv_.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] { return latest_ < 0 && free_slot() >= 0; })) {
            lock.unlock();
            vk_stop("the presenter", std::format("did not take the previous frame within {} ms (a scripted run records every frame)", wait_ms));
        }
        s = free_slot();
    } else {
        s = free_slot();
        if (s < 0 && latest_ >= 0) {
            // The newest frame was never taken: the next one replaces it.
            s = latest_;
            state_[s] = State::free;
            latest_ = -1;
            ++stats_.dropped;
        }
        if (s < 0) {
            // Every slot is busy or composing: wait for the presenter's release (never indefinitely).
            if (!cv_.wait_for(lock, std::chrono::milliseconds(wait_ms), [&] { return free_slot() >= 0; })) {
                lock.unlock();
                vk_stop("the presenter", std::format("held every slot of the ring for {} ms", wait_ms));
            }
            s = free_slot();
        }
    }
    state_[s] = State::composing;
    Claim c;
    c.slot = static_cast<u32>(s);
    c.value = next_value_++;
    c.buffer = buffers_[s].buffer;
    value_of_[s] = c.value;
    return c;
}

void PresentRing::publish(const Claim& claim, u64 frame, u32 scale) {
    {
        std::lock_guard lock(lock_);
        if (latest_ >= 0 && latest_ != static_cast<int>(claim.slot)) {
            state_[latest_] = State::free;   // replaced unseen
            ++stats_.dropped;
        }
        state_[claim.slot] = State::published;
        frame_of_[claim.slot] = frame;
        scale_of_[claim.slot] = scale;
        latest_ = static_cast<int>(claim.slot);
        ++stats_.published;
    }
    cv_.notify_all();
}

bool PresentRing::take(Frame& out, u32 timeout_ms) {
    std::unique_lock lock(lock_);
    cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return latest_ >= 0 || woken_; });
    woken_ = false;
    if (latest_ < 0) return false;
    const u32 s = static_cast<u32>(latest_);
    latest_ = -1;
    state_[s] = State::busy;
    out.slot = s;
    out.value = value_of_[s];
    out.frame = frame_of_[s];
    out.scale = scale_of_[s];
    out.buffer = buffers_[s].buffer;
    ++stats_.taken;
    cv_.notify_all();
    return true;
}

void PresentRing::release(u32 slot) {
    {
        std::lock_guard lock(lock_);
        state_[slot] = State::free;
    }
    cv_.notify_all();
}

void PresentRing::wake() {
    {
        std::lock_guard lock(lock_);
        woken_ = true;
    }
    cv_.notify_all();
}

PresentRing::Stats PresentRing::stats() const {
    std::lock_guard lock(lock_);
    return stats_;
}

}  // namespace ndogs
