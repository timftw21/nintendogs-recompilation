// The Vulkan instance, device and allocator (vk_device.h).

#include "graphics/vk_device.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <format>
#include <chrono>
#include <set>


namespace ndogs {

namespace {

VkContext g_context;
std::atomic<bool> g_ready{false};
thread_local void (*g_stop_hook)(const std::string&) = nullptr;
thread_local void (*g_wait_hook)() = nullptr;

constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

// ---- validation messages
std::mutex g_validation_lock;
u64 g_validation_errors = 0, g_validation_warnings = 0, g_validation_infos = 0;
std::map<std::string, u64> g_validation_ids;
std::vector<std::string> g_validation_first;   // the first text of each distinct id, up to a dozen

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    const bool error = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0, warning = !error && (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0;
    const std::string id = data && data->pMessageIdName ? data->pMessageIdName : "(no id)";
    std::lock_guard lock(g_validation_lock);
    (error ? g_validation_errors : warning ? g_validation_warnings : g_validation_infos) += 1;
    u64& count = g_validation_ids[std::format("{} {}", error ? "error" : warning ? "warning" : "info", id)];
    if (count++ == 0 && (error || warning) && g_validation_first.size() < 12) g_validation_first.push_back(std::format("[{}] {}", id, data && data->pMessage ? data->pMessage : ""));
    return VK_FALSE;
}

// ---- the last dispatches
struct Note {
    const char* pass = nullptr;
    u64 frame = 0;
    u32 x = 0, y = 0, z = 0;
};
constexpr size_t kNotes = 24;
thread_local std::array<Note, kNotes> g_notes;
thread_local u64 g_note_count = 0;

std::set<std::string> instance_layers() {
    u32 count = 0;
    vk_check(vkEnumerateInstanceLayerProperties(&count, nullptr), "vkEnumerateInstanceLayerProperties");
    std::vector<VkLayerProperties> v(count);
    if (count) vk_check(vkEnumerateInstanceLayerProperties(&count, v.data()), "vkEnumerateInstanceLayerProperties");
    std::set<std::string> names;
    for (const auto& p : v) names.insert(p.layerName);
    return names;
}
std::set<std::string> instance_extensions(const char* layer = nullptr) {
    u32 count = 0;
    vk_check(vkEnumerateInstanceExtensionProperties(layer, &count, nullptr), "vkEnumerateInstanceExtensionProperties");
    std::vector<VkExtensionProperties> v(count);
    if (count) vk_check(vkEnumerateInstanceExtensionProperties(layer, &count, v.data()), "vkEnumerateInstanceExtensionProperties");
    std::set<std::string> names;
    for (const auto& p : v) names.insert(p.extensionName);
    return names;
}
std::set<std::string> device_extensions(VkPhysicalDevice d) {
    u32 count = 0;
    vk_check(vkEnumerateDeviceExtensionProperties(d, nullptr, &count, nullptr), "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> v(count);
    if (count) vk_check(vkEnumerateDeviceExtensionProperties(d, nullptr, &count, v.data()), "vkEnumerateDeviceExtensionProperties");
    std::set<std::string> names;
    for (const auto& p : v) names.insert(p.extensionName);
    return names;
}

}  // namespace

VkContext& vk() { return g_context; }
std::mutex& vk_queue_mutex() {
    static std::mutex m;
    return m;
}

namespace {
// Lock statistics: wait (time to acquire) and hold (acquire to release) per user, as histograms of log2 microseconds, plus the maximum in nanoseconds.
struct LockSide {
    std::atomic<u64> count{0}, contended{0}, bucket[24]{}, max_ns{0}, sum_ns{0};
    void add(s64 ns) {
        count.fetch_add(1, std::memory_order_relaxed);
        sum_ns.fetch_add(static_cast<u64>(ns), std::memory_order_relaxed);
        u64 us = static_cast<u64>(ns) / 1000;
        u32 b = 0;
        while (us > 0 && b < 23) us >>= 1, ++b;
        bucket[b].fetch_add(1, std::memory_order_relaxed);
        u64 prev = max_ns.load(std::memory_order_relaxed);
        while (static_cast<u64>(ns) > prev && !max_ns.compare_exchange_weak(prev, static_cast<u64>(ns), std::memory_order_relaxed)) {
        }
    }
    double quantile_us(double q) const {   // the upper edge of the bucket the quantile falls in
        const u64 n = count.load();
        if (!n) return 0;
        u64 target = static_cast<u64>(static_cast<double>(n) * q), seen = 0;
        for (u32 b = 0; b < 24; ++b) {
            seen += bucket[b].load();
            if (seen > target) return b == 0 ? 1.0 : static_cast<double>(1ull << b);
        }
        return static_cast<double>(1ull << 23);
    }
};
LockSide g_wait[3], g_hold[3];
s64 steady_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

QueueGuard::QueueGuard(QueueUser who) : who_(who) {
    const s64 t0 = steady_ns();
    std::mutex& m = vk_queue_mutex();
    if (!m.try_lock()) {
        m.lock();
        g_wait[static_cast<u8>(who_)].contended.fetch_add(1, std::memory_order_relaxed);
    }
    acquired_ns_ = steady_ns();
    g_wait[static_cast<u8>(who_)].add(acquired_ns_ - t0);
}

QueueGuard::~QueueGuard() {
    g_hold[static_cast<u8>(who_)].add(steady_ns() - acquired_ns_);
    vk_queue_mutex().unlock();
}

void vk_queue_lock_report(JsonWriter& json) {
    static const char* const names[3] = {"composer (emulation thread)", "presenter", "other"};
    json.key("queue_lock").begin_object();
    for (int i = 0; i < 3; ++i) {
        const LockSide& w = g_wait[i];
        const LockSide& h = g_hold[i];
        json.key(names[i]).begin_object();
        json.key("acquisitions").value(w.count.load());
        json.field("contended", w.contended.load());
        json.field("wait_p99_us_upper_bound", w.quantile_us(0.99)).field("wait_max_us", static_cast<double>(w.max_ns.load()) / 1e3);
        json.field("wait_total_ms", static_cast<double>(w.sum_ns.load()) / 1e6);
        json.field("hold_p99_us_upper_bound", h.quantile_us(0.99)).field("hold_max_us", static_cast<double>(h.max_ns.load()) / 1e3);
        json.end_object();
    }
    json.end_object();
}
void vk_set_stop_hook(void (*hook)(const std::string& text)) { g_stop_hook = hook; }
void vk_set_wait_hook(void (*hook)()) { g_wait_hook = hook; }
bool vk_ready() { return g_ready.load(std::memory_order_acquire); }

void vk_note_dispatch(const char* pass, u64 frame, u32 x, u32 y, u32 z) {
    const u64 n = g_note_count++;
    g_notes[n % kNotes] = {pass, frame, x, y, z};
}

std::string vk_last_dispatches() {
    const u64 n = g_note_count;
    std::string out;
    for (u64 i = n > kNotes ? n - kNotes : 0; i < n; ++i) {
        const Note& note = g_notes[i % kNotes];
        out += std::format("{}#{} frame {} {} ({}x{}x{} groups)", out.empty() ? "" : "; ", i, note.frame, note.pass ? note.pass : "?", note.x, note.y, note.z);
    }
    return out.empty() ? "none" : out;
}

void vk_set_checkpoint(VkCommandBuffer cmd, u32 id) {
    if (g_context.checkpoints) vkCmdSetCheckpointNV(cmd, reinterpret_cast<void*>(static_cast<uintptr_t>(id)));
}

[[noreturn]] void vk_stop(const char* what, const std::string& detail) {
    std::string text = std::format("{}: {}; last dispatches: {}", what, detail, vk_last_dispatches());
    if (g_context.checkpoints && g_context.queue) {
        u32 count = 0;
        vkGetQueueCheckpointDataNV(g_context.queue, &count, nullptr);
        std::vector<VkCheckpointDataNV> data(count, VkCheckpointDataNV{VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV});
        if (count) vkGetQueueCheckpointDataNV(g_context.queue, &count, data.data());
        for (const auto& d : data) text += std::format("; the GPU reached checkpoint {} at stage 0x{:x}", reinterpret_cast<uintptr_t>(d.pCheckpointMarker), static_cast<u32>(d.stage));
    }
    if (g_stop_hook) g_stop_hook(text);
    throw Failure(text);
}

void vk_check(VkResult result, const char* call) {
    if (result == VK_SUCCESS) return;
    vk_stop("Vulkan", std::format("{} returned {}{}", call, static_cast<int>(result), result == VK_ERROR_DEVICE_LOST ? " (VK_ERROR_DEVICE_LOST: the device was lost)" : ""));
}

void vk_wait_fence(VkFence fence, u64 milliseconds, const char* what) {
    constexpr u64 kSliceMs = 500;
    VkResult r = VK_TIMEOUT;
    for (u64 waited = 0; r == VK_TIMEOUT && waited < milliseconds; waited += kSliceMs) {
        if (waited && g_wait_hook) g_wait_hook();
        r = vkWaitForFences(g_context.device, 1, &fence, VK_TRUE, std::min(kSliceMs, milliseconds - waited) * 1'000'000ull);
    }
    if (r == VK_SUCCESS) return;
    if (r == VK_TIMEOUT) vk_stop(what, std::format("the GPU did not finish within {} ms", milliseconds));
    vk_stop(what, std::format("vkWaitForFences returned {}{}", static_cast<int>(r), r == VK_ERROR_DEVICE_LOST ? " (the device was lost)" : ""));
}

VkVramUse vk_vram_use() {
    VkVramUse use;
    if (!g_context.vma) return use;
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(g_context.vma, budgets.data());
    for (u32 i = 0; i < g_context.memory.memoryHeapCount; ++i) {
        if (!(g_context.memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        use.allocated += budgets[i].statistics.blockBytes;
        use.budget = std::max<u64>(use.budget, budgets[i].budget);
    }
    return use;
}

void vk_check_vram_limit() {
    if (vk_vram_use().allocated > (2ull << 30)) vk_stop("VRAM", "the allocator holds more than 2 GiB of device-local memory (the run's limit)");
}

void vk_init(const VkOptions& options) try {
    if (vk_ready()) {
        if (options.validation && !g_context.validation) fail("Vulkan was already initialised without validation");
        if (options.create_surface && !g_context.present) fail("Vulkan was already initialised for headless use");
        return;
    }
    g_note_count = 0;
    g_validation_errors = g_validation_warnings = g_validation_infos = 0;
    g_validation_ids.clear();
    g_validation_first.clear();
    VkContext& v = g_context;
    if (volkInitialize() != VK_SUCCESS) fail("Vulkan is not available: the loader (vulkan-1.dll) could not be loaded");
    v.validation = options.validation;

    // Instance.
    std::vector<const char*> layers, extensions;
    const auto available_layers = instance_layers();
    auto available_extensions = instance_extensions();
    for (const std::string& e : options.instance_extensions) {
        if (!available_extensions.contains(e)) fail("the window system needs the Vulkan instance extension {}, which this Vulkan loader does not offer", e);
        extensions.push_back(e.c_str());
    }
    if (options.validation) {
        if (!available_layers.contains(kValidationLayer)) fail("--vk-validation: the Khronos validation layer ({}) is not installed (it is part of the Vulkan SDK)", kValidationLayer);
        layers.push_back(kValidationLayer);
        available_extensions.merge(instance_extensions(kValidationLayer));
        if (!available_extensions.contains(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) fail("Vulkan validation needs VK_EXT_debug_utils");
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (available_extensions.contains(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME)) extensions.push_back(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME);
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "nintendogs";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = static_cast<u32>(layers.size());
    ici.ppEnabledLayerNames = layers.data();
    ici.enabledExtensionCount = static_cast<u32>(extensions.size());
    ici.ppEnabledExtensionNames = extensions.data();
    // The validation layer's settings, given here and not through a file or the environment: every message reaches the callback and only the callback (stdout carries the run's JSON).
    VkBool32 no_limit = VK_FALSE;
    const char* callback_action = "VK_DBG_LAYER_ACTION_CALLBACK";
    const char* report_flags[] = {"error", "warn", "info"};
    std::vector<VkLayerSettingEXT> settings;
    VkLayerSettingsCreateInfoEXT layer_settings{VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT};
    if (options.validation && available_extensions.contains(VK_EXT_LAYER_SETTINGS_EXTENSION_NAME)) {
        settings.push_back({kValidationLayer, "enable_message_limit", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &no_limit});
        settings.push_back({kValidationLayer, "debug_action", VK_LAYER_SETTING_TYPE_STRING_EXT, 1, &callback_action});
        settings.push_back({kValidationLayer, "report_flags", VK_LAYER_SETTING_TYPE_STRING_EXT, 3, report_flags});
        layer_settings.settingCount = static_cast<u32>(settings.size());
        layer_settings.pSettings = settings.data();
        ici.pNext = &layer_settings;
    }
    VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    if (options.validation) {
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mi.pfnUserCallback = debug_callback;
        mi.pNext = ici.pNext;
        ici.pNext = &mi;
    }
    vk_check(vkCreateInstance(&ici, nullptr, &v.instance), "vkCreateInstance");
    volkLoadInstance(v.instance);
    if (options.validation) {
        if (!vkCreateDebugUtilsMessengerEXT) fail("the Vulkan validation callback is unavailable");
        mi.pNext = nullptr;
        vk_check(vkCreateDebugUtilsMessengerEXT(v.instance, &mi, nullptr, &v.messenger), "vkCreateDebugUtilsMessengerEXT");
    }

    v.present = options.create_surface != nullptr;
    if (v.present) {
        v.surface = options.create_surface(v.instance, options.surface_user);
        if (!v.surface) fail("the window's Vulkan surface could not be created");
    }
    // Physical device: Vulkan 1.3 with synchronization2 and timeline semaphores, a discrete GPU first (with a window: one that can present to it).
    u32 count = 0;
    vk_check(vkEnumeratePhysicalDevices(v.instance, &count, nullptr), "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> devices(count);
    if (count) vk_check(vkEnumeratePhysicalDevices(v.instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
    std::string why_not;
    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    int best = -1;
    u32 chosen_family = 0;
    for (VkPhysicalDevice d : devices) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(d, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) { why_not += std::format("{}: Vulkan {}.{} only; ", props.deviceName, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion)); continue; }
        const auto& limits = props.limits;
        if (limits.maxPerStageDescriptorStorageBuffers < kComposerStorageBuffers || limits.maxDescriptorSetStorageBuffers < kComposerStorageBuffers ||
            limits.maxComputeWorkGroupInvocations < kComposerWorkgroup || limits.maxComputeWorkGroupSize[0] < kComposerWorkgroup || limits.maxComputeWorkGroupSize[1] < 16) {
            why_not += std::format("{}: insufficient storage buffer or compute workgroup limits; ", props.deviceName);
            continue;
        }
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        f2.pNext = &f13;
        VkPhysicalDeviceVulkan12Features f12q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        f13.pNext = &f12q;
        vkGetPhysicalDeviceFeatures2(d, &f2);
        if (!f13.synchronization2) { why_not += std::format("{}: no synchronization2; ", props.deviceName); continue; }
        if (!f13.dynamicRendering) { why_not += std::format("{}: no dynamic rendering; ", props.deviceName); continue; }
        if (!f12q.timelineSemaphore) { why_not += std::format("{}: no timeline semaphores; ", props.deviceName); continue; }
        if (v.present && !device_extensions(d).contains(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) { why_not += std::format("{}: no swap chain; ", props.deviceName); continue; }
        if (!f2.features.shaderInt64) { why_not += std::format("{}: no shaderInt64; ", props.deviceName); continue; }
        u32 families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
        std::vector<VkQueueFamilyProperties> fp(families);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, fp.data());
        int family = -1;
        for (u32 i = 0; i < families; ++i) {
            if (!(fp[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) continue;
            if (v.present) {
                VkBool32 can = VK_FALSE;
                vk_check(vkGetPhysicalDeviceSurfaceSupportKHR(d, i, v.surface, &can), "vkGetPhysicalDeviceSurfaceSupportKHR");
                if (!can || !(fp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            }
            family = static_cast<int>(i);
            break;
        }
        if (family < 0) { why_not += std::format("{}: no compute queue; ", props.deviceName); continue; }
        const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > best) {
            best = score;
            chosen = d;
            chosen_family = static_cast<u32>(family);
        }
    }
    if (!chosen) fail("no Vulkan 1.3 device with synchronization2 and a compute queue was found ({})", why_not.empty() ? "no devices" : why_not);
    v.physical = chosen;
    v.queue_family = chosen_family;
    vkGetPhysicalDeviceProperties(chosen, &v.properties);
    vkGetPhysicalDeviceMemoryProperties(chosen, &v.memory);
    v.device_name = v.properties.deviceName;
    v.api_version = v.properties.apiVersion;
    {
        VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &p12;
        vkGetPhysicalDeviceProperties2(chosen, &p2);
        v.driver_text = std::format("{} {}", p12.driverName, p12.driverInfo);
    }
    u32 families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(chosen, &families, nullptr);
    std::vector<VkQueueFamilyProperties> fp(families);
    vkGetPhysicalDeviceQueueFamilyProperties(chosen, &families, fp.data());
    v.timestamp_bits = fp[chosen_family].timestampValidBits;
    v.timestamp_period = v.properties.limits.timestampPeriod;

    // Device.
    const auto available = device_extensions(chosen);
    std::vector<const char*> device_exts;
    const bool memory_budget = available.contains(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (memory_budget) device_exts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    if (available.contains(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME)) {
        device_exts.push_back(VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME);
        v.checkpoints = true;
    }
    if (v.present) device_exts.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    for (const char* e : device_exts) v.extensions.push_back(e);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = chosen_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &priority;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.synchronization2 = VK_TRUE;
    f13.dynamicRendering = VK_TRUE;   // the presenter draws without render pass objects
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.timelineSemaphore = VK_TRUE;   // the presenter waits for the composer's frames on the GPU (graphics/present_ring.h)
    f13.pNext = &f12;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &f13;
    f2.features.shaderInt64 = VK_TRUE;   // the 3D rasteriser's slope arithmetic is 64 bits wide in places (graphics/shaders/r3d_common.glsl)
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = &f2;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = static_cast<u32>(device_exts.size());
    dci.ppEnabledExtensionNames = device_exts.data();
    vk_check(vkCreateDevice(chosen, &dci, nullptr, &v.device), "vkCreateDevice");
    volkLoadDevice(v.device);
    vkGetDeviceQueue(v.device, chosen_family, 0, &v.queue);

    VmaVulkanFunctions functions{};
    functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo allocator_info{};
    allocator_info.flags = memory_budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0;
    allocator_info.physicalDevice = chosen;
    allocator_info.device = v.device;
    allocator_info.instance = v.instance;
    allocator_info.vulkanApiVersion = VK_API_VERSION_1_3;
    allocator_info.pVulkanFunctions = &functions;
    vk_check(vmaCreateAllocator(&allocator_info, &v.vma), "vmaCreateAllocator");
    g_ready.store(true, std::memory_order_release);
} catch (...) {
    if (!vk_ready()) vk_shutdown();
    throw;
}

void vk_shutdown() {
    VkContext& v = g_context;
    g_ready.store(false);
    if (v.device) {
        QueueGuard lock(QueueUser::other);
        vkDeviceWaitIdle(v.device);
    }
    if (v.vma) vmaDestroyAllocator(v.vma);
    if (v.device) vkDestroyDevice(v.device, nullptr);
    if (v.surface) vkDestroySurfaceKHR(v.instance, v.surface, nullptr);
    if (v.messenger) vkDestroyDebugUtilsMessengerEXT(v.instance, v.messenger, nullptr);
    if (v.instance) vkDestroyInstance(v.instance, nullptr);
    v = {};
}

void vk_report(JsonWriter& json) {
    const VkContext& v = g_context;
    json.key("vulkan").begin_object();
    json.field("device", v.device_name).field("driver", v.driver_text).field("api", std::format("{}.{}.{}", VK_VERSION_MAJOR(v.api_version), VK_VERSION_MINOR(v.api_version), VK_VERSION_PATCH(v.api_version)));
    json.field("validation", v.validation).field("nv_checkpoints", v.checkpoints).field("timestamp_bits", v.timestamp_bits).field("timestamp_period_ns", static_cast<double>(v.timestamp_period));
    json.key("extensions").begin_array();
    for (const std::string& e : v.extensions) json.value(e);
    json.end_array();
    const VkVramUse use = vk_vram_use();
    json.field("device_local_bytes_allocated", use.allocated).field("device_local_budget_bytes", use.budget);
    if (v.validation) {
        std::lock_guard lock(g_validation_lock);
        json.key("validation_messages").begin_object().field("errors", g_validation_errors).field("warnings", g_validation_warnings).field("infos", g_validation_infos);
        json.key("by_id").begin_object();
        for (const auto& [id, n] : g_validation_ids) json.field(id, n);
        json.end_object();
        json.key("first_errors_and_warnings").begin_array();
        for (const std::string& t : g_validation_first) json.value(t);
        json.end_array().end_object();
    }
    json.end_object();
}

Buffer create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, BufferKind kind, const char* name) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    if (kind == BufferKind::upload) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    else if (kind == BufferKind::readback) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    Buffer b;
    b.size = size;
    VmaAllocationInfo info{};
    vk_check(vmaCreateBuffer(g_context.vma, &bi, &ai, &b.buffer, &b.allocation, &info), name);
    b.mapped = info.pMappedData;
    try {
        vk_check_vram_limit();
    } catch (...) {
        destroy_buffer(b);
        throw;
    }
    return b;
}

void destroy_buffer(Buffer& b) {
    if (b.buffer) vmaDestroyBuffer(g_context.vma, b.buffer, b.allocation);
    b = {};
}

}  // namespace ndogs
