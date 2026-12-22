#pragma once
// The Vulkan device behind the 2D composer (DESIGN.txt section 4, step 4): headless, no surface. One Vulkan 1.3 instance, one logical device on the best GPU, one queue,
// the allocator (VMA), the diagnostics a long run needs (the validation layer on request, a ring of the last dispatches, NVIDIA's checkpoints when the device has them) and
// every wait with a time limit. The patterns follow D:\switchTTYD-recompilation's src/graphics/vk_device.* (the same Vulkan SDK pin), cut down to what a compute composer needs.
//
// Not for use outside src/graphics: it includes the Vulkan headers (through volk, so no Vulkan prototype is linked) and VMA.

#include <volk.h>

#include <vk_mem_alloc.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "common/json.h"

namespace ndogs {

// What the composer's shaders need of a device beyond Vulkan 1.3's guarantees: the storage buffers of its one descriptor set (graphics/ppu_gpu.cpp) and the invocations of its largest workgroup, all
// in one dimension (graphics/shaders/r3d_lines.comp).
inline constexpr u32 kComposerStorageBuffers = 18, kComposerWorkgroup = 256;

struct VkOptions {
    bool validation = false;   // --vk-validation: the Khronos validation layer with its messages counted by id
    // Presentation (nintendogs, not nintendogs-tool): the instance extensions the window system needs, and a function that makes the window's surface once the instance exists. The device
    // is then one whose queue can present to that surface, and the swap chain extension is on.
    std::vector<std::string> instance_extensions;
    VkSurfaceKHR (*create_surface)(VkInstance instance, void* user) = nullptr;
    void* surface_user = nullptr;
};

struct VkContext {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    u32 queue_family = 0;
    VkSurfaceKHR surface = VK_NULL_HANDLE;   // with VkOptions::create_surface
    bool present = false;
    VmaAllocator vma = nullptr;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memory{};
    bool validation = false;
    bool checkpoints = false;        // VK_NV_device_diagnostic_checkpoints: the last command the GPU reached after a device loss
    u32 timestamp_bits = 0;
    float timestamp_period = 1.0f;   // nanoseconds a timestamp tick
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    std::vector<std::string> extensions;
    std::string device_name, driver_text;
    u32 api_version = 0;
};

VkContext& vk();   // valid after vk_init
// The one queue is used by the emulation thread (the composer) and the presenter's thread: every vkQueueSubmit and vkQueuePresentKHR holds this.
std::mutex& vk_queue_mutex();
// The same lock, measured: who waited for it and for how long, who held it and for how long (a histogram by powers of two of microseconds, and the maximum), reported in the play report as `queue_lock`.
enum class QueueUser : u8 { composer, presenter, other, Count };
class QueueGuard {
public:
    explicit QueueGuard(QueueUser who);
    ~QueueGuard();
    QueueGuard(const QueueGuard&) = delete;
    QueueGuard& operator=(const QueueGuard&) = delete;

private:
    QueueUser who_;
    s64 acquired_ns_ = 0;
};
void vk_queue_lock_report(JsonWriter& json);
bool vk_ready();
// Loads Vulkan and creates the device. Throws Failure naming what the machine lacks.
void vk_init(const VkOptions& options);
void vk_shutdown();
void vk_report(JsonWriter& json);

// A Vulkan result that must be success: stops the run naming the call and the code, and the last dispatches.
void vk_check(VkResult result, const char* call);
[[noreturn]] void vk_stop(const char* what, const std::string& detail);
// Where a stop goes: a machine installs a hook that ends the run with a guest stop report; without one (tools replaying a snapshot) the stop throws Failure.
void vk_set_stop_hook(void (*hook)(const std::string& text));

// ---- the last dispatches
// Every pass of the composer notes itself before it is recorded; after a device loss or a wait that timed out the report lists them, newest last.
void vk_note_dispatch(const char* pass, u64 frame, u32 x, u32 y, u32 z);
std::string vk_last_dispatches();
// Checkpoint ids for the NVIDIA diagnostic: set before a pass (when the device has them), read after a loss.
void vk_set_checkpoint(VkCommandBuffer cmd, u32 id);

// Waits for a fence for at most `milliseconds` (never forever): a timeout or a lost device stops the run naming `what` and the last dispatches. A longer wait calls
// the hook its thread set every half second, so that the hang watchdog, whose limit is shorter in play, leaves a slow GPU to this limit and its better report.
void vk_wait_fence(VkFence fence, u64 milliseconds, const char* what);
void vk_set_wait_hook(void (*hook)());

// ---- device memory
struct VkVramUse {
    u64 allocated = 0;   // bytes the allocator holds in device-local heaps
    u64 budget = 0;      // the driver's budget for the largest device-local heap
};
VkVramUse vk_vram_use();
// Stops the run when the allocator's device-local bytes pass 2 GiB (DESIGN.txt section 8).
void vk_check_vram_limit();

// ---- buffers
struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;   // host-visible buffers are mapped for good
    VkDeviceSize size = 0;
};
// `host`: host-visible and mapped (written sequentially by the CPU), or `readback`: host-cached for reading; else device-local.
enum class BufferKind { device, upload, readback };
Buffer create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, BufferKind kind, const char* name);
void destroy_buffer(Buffer& b);

}  // namespace ndogs
