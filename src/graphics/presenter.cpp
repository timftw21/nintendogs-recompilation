// The presenter (presenter.h).

#include "graphics/presenter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>

namespace ndogs {

namespace {

const uint32_t kPresentVertSpv[] =
#include "present.vert.spv.inc"
    ;
const uint32_t kPresentFragSpv[] =
#include "present.frag.spv.inc"
    ;

using Clock = std::chrono::steady_clock;

struct Push {
    float win[2], origin[2], axis_u[2], axis_v[2];
    u32 mode, filter, base;
    float prescale;
    float extra[4];
};
static_assert(sizeof(Push) == 64);

VkShaderModule make_module(const uint32_t* code, size_t bytes, const char* name) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vk_check(vkCreateShaderModule(vk().device, &ci, nullptr, &m), name);
    return m;
}

void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = src_stage;
    b.srcAccessMask = src_access;
    b.dstStageMask = dst_stage;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &di);
}

constexpr u64 kWaitMs = 5000;

s64 steady_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }

void host_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &di);
}

// Waits for the GPU to finish what the queue holds. vkDeviceWaitIdle needs every queue externally synchronised, and the composer submits from the emulation thread while this runs on the presenter's
// (the validation layer reports it): the queue's own mutex is held, so a submit waits the few milliseconds of a swap chain's (re)creation, never in the steady state.
void wait_queue_idle() {
    VkResult result;
    {
        QueueGuard lock(QueueUser::other);
        result = vkQueueWaitIdle(vk().queue);
    }
    vk_check(result, "vkQueueWaitIdle (presenter)");
}

// The format the swap chains use: 8-bit UNORM (the screens' bytes are shown as they are), BGRA preferred.
VkSurfaceFormatKHR choose_format(VkSurfaceKHR surface) {
    u32 count = 0;
    vk_check(vkGetPhysicalDeviceSurfaceFormatsKHR(vk().physical, surface, &count, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR");
    if (!count) fail("the display has no surface formats");
    std::vector<VkSurfaceFormatKHR> formats(count);
    vk_check(vkGetPhysicalDeviceSurfaceFormatsKHR(vk().physical, surface, &count, formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR");
    for (VkFormat preferred : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM})
        for (const VkSurfaceFormatKHR& f : formats)
            if (f.format == preferred && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return f;
    fail("the display has no 8-bit BGRA or RGBA UNORM surface with sRGB colour space");
}

}  // namespace

Presenter::Presenter(PresentRing& ring) : ring_(ring) {
    try {
        init();
    } catch (...) {
        destroy();
        throw;
    }
}

void Presenter::init() {
    init_flight(transfer_, false);
    VkDevice d = vk().device;
    // Descriptor sets: each ring slot's buffer.
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &binding;
    vk_check(vkCreateDescriptorSetLayout(d, &dl, nullptr, &set_layout_), "vkCreateDescriptorSetLayout (presenter)");
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    vk_check(vkCreatePipelineLayout(d, &pl, nullptr, &layout_), "vkCreatePipelineLayout (presenter)");
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, PresentRing::kSlots};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = PresentRing::kSlots;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    vk_check(vkCreateDescriptorPool(d, &pi, nullptr, &pool_), "vkCreateDescriptorPool (presenter)");
    VkDescriptorSetLayout layouts[PresentRing::kSlots];
    for (auto& l : layouts) l = set_layout_;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = PresentRing::kSlots;
    ai.pSetLayouts = layouts;
    vk_check(vkAllocateDescriptorSets(d, &ai, sets_), "vkAllocateDescriptorSets (presenter)");
    for (u32 i = 0; i < PresentRing::kSlots; ++i) {
        VkDescriptorBufferInfo bi{ring_.buffer(i), 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = sets_[i];
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &bi;
        vkUpdateDescriptorSets(d, 1, &w, 0, nullptr);
    }
    VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    si.pNext = &ti;
    vk_check(vkCreateSemaphore(d, &si, nullptr, &done_timeline_), "vkCreateSemaphore (presenter timeline)");
    screens_readback_ = create_buffer(PresentRing::kBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferKind::readback, "presenter screens readback");
    held_.reserve(2 * PresentRing::kSlots);   // the steady state allocates nothing
    targets_.reserve(4);
}

Presenter::~Presenter() { destroy(); }

void Presenter::destroy() {
    if (!vk_ready()) return;
    VkDevice d = vk().device;
    {
        QueueGuard lock(QueueUser::presenter);
        vkQueueWaitIdle(vk().queue);
    }
    destroy_flight(transfer_);
    for (const Held& h : held_) ring_.release(h.slot);
    if (have_current_) ring_.release(current_.slot);
    for (auto& t : targets_) destroy_target(*t);
    targets_.clear();
    if (done_timeline_) vkDestroySemaphore(d, done_timeline_, nullptr);
    destroy_buffer(screens_readback_);
    if (bgra_) vkDestroyPipeline(d, bgra_, nullptr);
    if (rgba_) vkDestroyPipeline(d, rgba_, nullptr);
    if (pool_) vkDestroyDescriptorPool(d, pool_, nullptr);
    if (layout_) vkDestroyPipelineLayout(d, layout_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(d, set_layout_, nullptr);
}

VkPipeline Presenter::pipeline_for(VkFormat format) {
    VkDevice d = vk().device;
    VkPipeline& pipeline = format == VK_FORMAT_B8G8R8A8_UNORM ? bgra_ : rgba_;
    if (pipeline) return pipeline;
    const VkShaderModule vs = make_module(kPresentVertSpv, sizeof kPresentVertSpv, "present vertex shader");
    VkShaderModule fs;
    try {
        fs = make_module(kPresentFragSpv, sizeof kPresentFragSpv, "present fragment shader");
    } catch (...) {
        vkDestroyShaderModule(d, vs, nullptr);
        throw;
    }
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vs, stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = fs, stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &rendering;
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vin;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &ds;
    gp.layout = layout_;
    const VkResult result = vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gp, nullptr, &pipeline);
    vkDestroyShaderModule(d, vs, nullptr);
    vkDestroyShaderModule(d, fs, nullptr);
    vk_check(result, "vkCreateGraphicsPipelines (presenter)");
    return pipeline;
}

void Presenter::init_flight(InFlight& f, bool acquire) {
    VkDevice d = vk().device;
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp.queueFamilyIndex = vk().queue_family;
    vk_check(vkCreateCommandPool(d, &cp, nullptr, &f.pool), "vkCreateCommandPool (presenter)");
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = f.pool;
    ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ca.commandBufferCount = 1;
    vk_check(vkAllocateCommandBuffers(d, &ca, &f.cmd), "vkAllocateCommandBuffers (presenter)");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vk_check(vkCreateFence(d, &fi, nullptr, &f.fence), "vkCreateFence (presenter)");
    if (acquire) {
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vk_check(vkCreateSemaphore(d, &si, nullptr, &f.acquire), "vkCreateSemaphore (presenter)");
    }
}

void Presenter::destroy_flight(InFlight& f) {
    VkDevice d = vk().device;
    if (f.fence) vkDestroyFence(d, f.fence, nullptr);
    if (f.acquire) vkDestroySemaphore(d, f.acquire, nullptr);
    if (f.pool) vkDestroyCommandPool(d, f.pool, nullptr);
    f = {};
}

int Presenter::add_target(VkSurfaceKHR surface) {
    VkBool32 supported = VK_FALSE;
    vk_check(vkGetPhysicalDeviceSurfaceSupportKHR(vk().physical, vk().queue_family, surface, &supported), "vkGetPhysicalDeviceSurfaceSupportKHR");
    if (!supported) fail("the Vulkan queue cannot present to this window");
    auto t = std::make_unique<Target>();
    const int id = t->id = next_target_++;
    t->surface = surface;
    t->pipeline = pipeline_for(choose_format(surface).format);
    try {
        for (InFlight& f : t->flight) init_flight(f, true);
        targets_.push_back(std::move(t));
    } catch (...) {
        if (t) destroy_target(*t);
        throw;
    }
    return id;
}

void Presenter::destroy_swapchain(Target& t) {
    VkDevice d = vk().device;
    for (VkSemaphore s : t.render_done) vkDestroySemaphore(d, s, nullptr);
    t.render_done.clear();
    for (VkImageView v : t.views) vkDestroyImageView(d, v, nullptr);
    t.views.clear();
    t.images.clear();
    if (t.swapchain) vkDestroySwapchainKHR(d, t.swapchain, nullptr);
    t.swapchain = VK_NULL_HANDLE;
}

void Presenter::destroy_target(Target& t) {
    destroy_swapchain(t);
    destroy_buffer(t.window_buffer);
    for (InFlight& f : t.flight) destroy_flight(f);
}

void Presenter::remove_target(int id) {
    for (size_t i = 0; i < targets_.size(); ++i)
        if (targets_[i]->id == id) {
            wait_queue_idle();
            destroy_target(*targets_[i]);
            targets_.erase(targets_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
}

Presenter::Target* Presenter::find(int id) {
    for (auto& t : targets_)
        if (t->id == id) return t.get();
    return nullptr;
}

bool Presenter::create_swapchain(Target& t, const VkSurfaceCapabilitiesKHR& caps, VkExtent2D extent, bool vsync) {
    VkDevice d = vk().device;
    wait_queue_idle();
    const VkSurfaceFormatKHR chosen = choose_format(t.surface);
    u32 count = 0;
    vk_check(vkGetPhysicalDeviceSurfacePresentModesKHR(vk().physical, t.surface, &count, nullptr), "vkGetPhysicalDeviceSurfacePresentModesKHR");
    if (!count) fail("the display has no presentation modes");
    std::vector<VkPresentModeKHR> modes(count);
    vk_check(vkGetPhysicalDeviceSurfacePresentModesKHR(vk().physical, t.surface, &count, modes.data()), "vkGetPhysicalDeviceSurfacePresentModesKHR");
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!vsync) {
        for (VkPresentModeKHR m : modes)
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
        if (mode == VK_PRESENT_MODE_FIFO_KHR)
            for (VkPresentModeKHR m : modes)
                if (m == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = m;
    }
    u32 image_count = std::max<u32>(3, caps.minImageCount + 1);
    if (caps.maxImageCount) image_count = std::min(image_count, caps.maxImageCount);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = t.surface;
    ci.minImageCount = image_count;
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    // Prefer opaque (the low bit), otherwise use the first supported mode.
    ci.compositeAlpha = static_cast<VkCompositeAlphaFlagBitsKHR>(caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha));
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = t.swapchain;
    VkSwapchainKHR fresh = VK_NULL_HANDLE;
    const VkResult created = vkCreateSwapchainKHR(d, &ci, nullptr, &fresh);
    destroy_swapchain(t);   // the old swap chain is retired even if creation failed
    if (created == VK_ERROR_OUT_OF_DATE_KHR) {
        ++stats_.out_of_date;
        return false;
    }
    vk_check(created, "vkCreateSwapchainKHR");
    t.can_read = (ci.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    t.swapchain = fresh;
    t.format = chosen.format;
    t.extent = extent;
    t.mode = mode;
    t.vsync = vsync;
    t.pipeline = pipeline_for(t.format);
    vk_check(vkGetSwapchainImagesKHR(d, t.swapchain, &count, nullptr), "vkGetSwapchainImagesKHR");
    t.images.resize(count);
    vk_check(vkGetSwapchainImagesKHR(d, t.swapchain, &count, t.images.data()), "vkGetSwapchainImagesKHR");
    t.views.resize(count);
    t.render_done.resize(count);
    for (u32 i = 0; i < count; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = t.images[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = t.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_check(vkCreateImageView(d, &vi, nullptr, &t.views[i]), "vkCreateImageView (swap chain)");
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vk_check(vkCreateSemaphore(d, &si, nullptr, &t.render_done[i]), "vkCreateSemaphore (render done)");
    }
    t.stale = false;
    ++stats_.swapchains;
    stats_.present_mode = mode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO (vsync)" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate";
    stats_.width = static_cast<int>(extent.width);
    stats_.height = static_cast<int>(extent.height);
    return true;
}

void Presenter::release_finished() {
    if (held_.empty()) return;
    u64 counter = 0;
    vk_check(vkGetSemaphoreCounterValue(vk().device, done_timeline_, &counter), "vkGetSemaphoreCounterValue");
    for (size_t i = 0; i < held_.size();) {
        if (held_[i].last_value <= counter) {
            ring_.release(held_[i].slot);
            held_.erase(held_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

bool Presenter::draw(Target& t, const View& view, bool new_frame) {
    VkDevice d = vk().device;
    if (view.pixel_width <= 0 || view.pixel_height <= 0) return false;
    VkSurfaceCapabilitiesKHR caps;
    vk_check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk().physical, t.surface, &caps), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) {
        extent.width = std::clamp<u32>(static_cast<u32>(view.pixel_width), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp<u32>(static_cast<u32>(view.pixel_height), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!extent.width || !extent.height) return false;
    if (t.stale || view.vsync != t.vsync || !t.swapchain || extent.width != t.extent.width || extent.height != t.extent.height) {
        if (!create_swapchain(t, caps, extent, view.vsync)) return false;
    }
    InFlight& fl = t.flight[t.flight_next];
    vk_wait_fence(fl.fence, kWaitMs, "the presenter's earlier frame");   // its acquire semaphore and command buffer are free again
    u32 image = 0;
    const VkResult ar = vkAcquireNextImageKHR(d, t.swapchain, 200'000'000ull, fl.acquire, VK_NULL_HANDLE, &image);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
        t.stale = true;
        ++stats_.out_of_date;
        return false;
    }
    if (ar == VK_TIMEOUT || ar == VK_NOT_READY) return false;
    if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) vk_check(ar, "vkAcquireNextImageKHR");
    if (ar == VK_SUBOPTIMAL_KHR) t.stale = true;
    t.flight_next ^= 1;
    vk_check(vkResetFences(d, 1, &fl.fence), "vkResetFences (presenter)");
    release_finished();
    const bool overlay = view.overlay && overlay_ && overlay_->frame(t.format, static_cast<u32>(t.images.size()));

    const u64 shown = frameless_ ? stats_.passes : current_.frame;   // a frameless window counts its passes
    const bool read_window = (new_frame || frameless_) && window_wanted_ && window_done_ && window_wanted_(shown, t.id);
    Buffer& window_buffer = t.window_buffer;
    if (read_window && !t.can_read) fail("the window's swap chain does not support screen capture");
    if (read_window) window_buffer = create_buffer(static_cast<VkDeviceSize>(t.extent.width) * t.extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferKind::readback, "window readback");
    VkCommandBuffer cmd = fl.cmd;
    vk_check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer (presenter)");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer (presenter)");
    image_barrier(cmd, t.images[image], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const PresentScene& scene = view.scene;
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = t.views[image];
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.clearValue.color = {{scene.background[0], scene.background[1], scene.background[2], scene.background[3]}};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, t.extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(cmd, &ri);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, t.pipeline);
    VkViewport vp{0, 0, static_cast<float>(t.extent.width), static_cast<float>(t.extent.height), 0, 1};
    VkRect2D sc{{0, 0}, t.extent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[current_.slot], 0, nullptr);
    for (int i = 0; i < 2; ++i) {
        const ScreenPlacement& p = scene.layout.screen[i];
        if (!p.visible) continue;
        Push push{};
        push.win[0] = static_cast<float>(t.extent.width), push.win[1] = static_cast<float>(t.extent.height);
        push.origin[0] = p.origin[0], push.origin[1] = p.origin[1];
        push.axis_u[0] = p.axis_u[0], push.axis_u[1] = p.axis_u[1];
        push.axis_v[0] = p.axis_v[0], push.axis_v[1] = p.axis_v[1];
        push.mode = 0;
        push.filter = static_cast<u32>(scene.filter);
        // At an internal resolution above 1 the finer screens follow the native ones in the slot (graphics/present_ring.h).
        const u32 res = std::max<u32>(current_.scale, 1);
        push.base = res == 1 ? static_cast<u32>(i) * 256 * 192 : 2 * 256 * 192 + static_cast<u32>(i) * (256 * res) * (192 * res);
        push.prescale = std::max(1.0f, std::floor(p.scale / static_cast<float>(res)));
        push.extra[0] = static_cast<float>(res);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    }
    if (scene.cursor.visible) {
        Push push{};
        push.win[0] = static_cast<float>(t.extent.width), push.win[1] = static_cast<float>(t.extent.height);
        push.origin[0] = scene.cursor.x, push.origin[1] = scene.cursor.y;
        push.mode = 1;
        push.extra[0] = 48.0f;
        push.extra[1] = static_cast<float>(scene.cursor.style);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    }
    float indicator_x = static_cast<float>(t.extent.width) - 26.0f;
    auto draw_indicator = [&](float style) {
        Push push{};
        push.win[0] = static_cast<float>(t.extent.width), push.win[1] = static_cast<float>(t.extent.height);
        push.origin[0] = indicator_x, push.origin[1] = 26.0f;
        push.mode = 1;
        push.extra[0] = 24.0f;
        push.extra[1] = style;
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
        vkCmdDraw(cmd, 4, 1, 0, 0);
        indicator_x -= 34.0f;
    };
    if (scene.mic_indicator) draw_indicator(scene.mic_indicator == 1 ? 3.0f : 4.0f);
    if (scene.blow_indicator) draw_indicator(5.0f);
    if (overlay) overlay_->record(cmd);
    vkCmdEndRendering(cmd);
    if (read_window) {
        image_barrier(cmd, t.images[image], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {t.extent.width, t.extent.height, 1};
        vkCmdCopyImageToBuffer(cmd, t.images[image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, window_buffer.buffer, 1, &c);
        image_barrier(cmd, t.images[image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    } else {
        image_barrier(cmd, t.images[image], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);
    }
    if (read_window) host_barrier(cmd);
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer (presenter)");
    VkSemaphoreSubmitInfo waits[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
    waits[0].semaphore = fl.acquire;
    waits[0].stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    waits[1].semaphore = ring_.timeline();
    waits[1].value = current_.value;
    waits[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    ++done_value_;
    VkSemaphoreSubmitInfo signals[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
    signals[0].semaphore = t.render_done[image];
    signals[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signals[1].semaphore = done_timeline_;
    signals[1].value = done_value_;
    signals[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = 2;
    si.pWaitSemaphoreInfos = waits;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = 2;
    si.pSignalSemaphoreInfos = signals;
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &t.render_done[image];
    pi.swapchainCount = 1;
    pi.pSwapchains = &t.swapchain;
    pi.pImageIndices = &image;
    VkResult pr;
    {
        QueueGuard lock(QueueUser::presenter);
        vk_check(vkQueueSubmit2(vk().queue, 1, &si, fl.fence), "vkQueueSubmit2 (presenter)");
        const s64 present_start = steady_ns();
        pr = vkQueuePresentKHR(vk().queue, &pi);
        const double present_ms = static_cast<double>(steady_ns() - present_start) / 1e6;
        stats_.present_ms_sum += present_ms;
        stats_.present_ms_max = std::max(stats_.present_ms_max, present_ms);
    }
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
        t.stale = true;
        ++stats_.out_of_date;
    } else if (pr != VK_SUCCESS) {
        vk_check(pr, "vkQueuePresentKHR");
    }
    if (read_window) {
        vk_wait_fence(fl.fence, kWaitMs, "the presenter's readback");
        vk_check(vmaInvalidateAllocation(vk().vma, window_buffer.allocation, 0, VK_WHOLE_SIZE), "vmaInvalidateAllocation");
        WindowCapture wc;
        wc.width = static_cast<int>(t.extent.width), wc.height = static_cast<int>(t.extent.height);
        const u32* px = static_cast<const u32*>(window_buffer.mapped);
        wc.rgba.assign(px, px + static_cast<size_t>(wc.width) * wc.height);
        if (t.format == VK_FORMAT_B8G8R8A8_UNORM)
            for (u32& v : wc.rgba) v = (v & 0xFF00FF00u) | ((v & 0xFF) << 16) | ((v >> 16) & 0xFF) | 0xFF000000u;   // BGRA to RGBA (R in the low byte)
        else
            for (u32& v : wc.rgba) v |= 0xFF000000u;
        destroy_buffer(window_buffer);
        window_done_(frameless_ ? stats_.passes : current_.frame, t.id, std::move(wc));
    }
    return true;
}

// A frame belongs to the ring, independently of whether a window can currently acquire an image.
void Presenter::read_screens(bool hook) {
    VkCommandBuffer cmd = transfer_.cmd;
    vk_check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer (screens)");
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer (screens)");
    VkBufferCopy copy{0, 0, PresentRing::kBytes};
    vkCmdCopyBuffer(cmd, current_.buffer, screens_readback_.buffer, 1, &copy);
    host_barrier(cmd);
    vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer (screens)");
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = ring_.timeline();
    wait.value = current_.value;
    wait.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    command.commandBuffer = cmd;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount = submit.commandBufferInfoCount = 1;
    submit.pWaitSemaphoreInfos = &wait;
    submit.pCommandBufferInfos = &command;
    vk_check(vkResetFences(vk().device, 1, &transfer_.fence), "vkResetFences (screens)");
    {
        QueueGuard lock(QueueUser::presenter);
        vk_check(vkQueueSubmit2(vk().queue, 1, &submit, transfer_.fence), "vkQueueSubmit2 (screens)");
    }
    vk_wait_fence(transfer_.fence, kWaitMs, "screen capture");
    vk_check(vmaInvalidateAllocation(vk().vma, screens_readback_.allocation, 0, VK_WHOLE_SIZE), "vmaInvalidateAllocation");
    ScreenCapture cap;
    const u32* words = static_cast<const u32*>(screens_readback_.mapped);
    cap.screen[0].assign(words, words + 256 * 192);
    cap.screen[1].assign(words + 256 * 192, words + 2 * 256 * 192);
    cap.frame = current_.frame;
    if (hook) frame_hook_(cap);
    if (screens_request_) {
        auto done = std::move(screens_request_);
        screens_request_ = nullptr;
        done(std::move(cap));
    }
}

Presenter::Result Presenter::pass(const std::vector<View>& views, u32 timeout_ms, bool redraw) {
    const auto t0 = Clock::now();
    Result r;
    ++stats_.passes;
    release_finished();
    PresentRing::Frame frame;
    const bool got = ring_.take(frame, timeout_ms);
    if (got) {
        if (have_current_) held_.push_back({current_.slot, done_value_});   // the frame it replaces: free once the last submit that read it is done
        current_ = frame;
        have_current_ = true;
        r.new_frame = true;
        r.frame = frame.frame;
        ++stats_.new_frames;
    }
    if (have_current_ && (screens_request_ || (got && frame_hook_))) read_screens(got && frame_hook_);
    if ((!have_current_ && !frameless_) || (!got && !redraw)) {
        std::lock_guard guard(stats_lock_);
        published_stats_.passes = stats_.passes;
        return r;
    }
    for (const View& view : views) {
        Target* t = find(view.target);
        if (!t) continue;
        if (draw(*t, view, got)) {
            ++r.presented;
            ++stats_.presented;
        }
    }
    if (!got) ++stats_.redraws;
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    stats_.pass_ms_sum += ms;
    stats_.pass_ms_max = std::max(stats_.pass_ms_max, ms);
    {
        std::lock_guard guard(stats_lock_);
        published_stats_ = stats_;
    }
    return r;
}

}  // namespace ndogs
