/*
 * presenter_vk.cpp -- minimal Vulkan 1.1 presenter for the 2D UI.
 *
 * Only the LVGL overlay texture is uploaded and drawn full-screen, with the
 * flowing rainbow focus frame on top. No 3D scene, lights, bloom or post
 * chain: swapchain + one graphics pipeline + one sampler + one UBO.
 */
#include "present.h"

#if !defined(PRESENT_HAVE_VULKAN) || (PRESENT_HAVE_VULKAN == 0)
namespace gpu {
bool gpu_has_vulkan() { return false; }
Presenter* gpu_create_presenter_vk(void*, std::string*) { return nullptr; }
}  // namespace gpu
#else

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "present_vk_shaders.h"

namespace gpu {
namespace {

constexpr int kMaxFrames = 2;

struct UiParams {
    float p[4];      /* x = fade */
    float focus[4];  /* x, y, w, h */
    float focus2[4]; /* on, phase, radius, unused */
    float view[4];   /* width, height */
};

class VulkanPresenter final : public Presenter {
public:
    explicit VulkanPresenter(SDL_Window* win) : win_(win) {}
    ~VulkanPresenter() override { shutdown(); }

    bool init(std::string* err);

    const char* name() const override { return name_.c_str(); }
    BackendApi api() const override { return BackendApi::Vulkan12; }
    bool resize(int w, int h) override;

    void begin_frame() override {}
    void set_overlay(const uint32_t* argb, int w, int h, int stride) override
    {
        set_overlay_region(argb, w, h, stride, 0, 0, w, h);
    }
    void set_overlay_region(const uint32_t* argb, int w, int h, int stride,
                            int x, int y, int rw, int rh) override;
    void set_fade(float f) override { fade_ = std::max(0.0f, std::min(1.0f, f)); }
    void set_reduce_motion(bool on) override { reduce_motion_ = on; }
    void set_focus_rect(int x, int y, int w, int h, int radius, bool on) override
    {
        focus_[0] = (float)x; focus_[1] = (float)y;
        focus_[2] = (float)w; focus_[3] = (float)h;
        focus_r_ = (float)radius;
        focus_on_ = on && w > 4 && h > 4;
    }

    void end_frame() override;
    double last_cpu_ms() const override { return last_ms_; }
    const std::string& error() const override { return err_; }

private:
    bool create_instance(std::string* err);
    bool pick_device(std::string* err);
    bool create_device(std::string* err);
    bool create_swapchain(std::string* err);
    bool create_framebuffers(std::string* err);
    void destroy_swapchain();
    bool create_render_pass(std::string* err);
    bool create_descriptor_layout(std::string* err);
    bool create_pipeline(std::string* err);
    bool create_commands(std::string* err);
    bool create_sync(std::string* err);
    bool ensure_overlay(int w, int h, std::string* err);
    void write_descriptor();
    void recreate_swapchain();
    void shutdown();

    VkShaderModule make_module(const uint32_t* code, size_t bytes)
    {
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = bytes;
        ci.pCode = code;
        VkShaderModule m = VK_NULL_HANDLE;
        if (vkCreateShaderModule(dev_, &ci, nullptr, &m) != VK_SUCCESS) return VK_NULL_HANDLE;
        return m;
    }

    SDL_Window* win_ = nullptr;
    VkInstance inst_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice dev_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t qfam_ = 0;

    VkSwapchainKHR swap_ = VK_NULL_HANDLE;
    VkFormat swap_fmt_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    VkRenderPass pass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> fbs_;

    VkDescriptorSetLayout dsl_ = VK_NULL_HANDLE;
    VkPipelineLayout pl_ = VK_NULL_HANDLE;
    VkPipeline pipe_ = VK_NULL_HANDLE;
    VkShaderModule vs_ = VK_NULL_HANDLE;
    VkShaderModule fs_ = VK_NULL_HANDLE;

    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkSemaphore sem_avail_ = VK_NULL_HANDLE;
    VkSemaphore sem_done_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkImage overlay_img_ = VK_NULL_HANDLE;
    VkDeviceMemory overlay_mem_ = VK_NULL_HANDLE;
    VkImageView overlay_view_ = VK_NULL_HANDLE;
    VkBuffer staging_ = VK_NULL_HANDLE;
    VkDeviceMemory staging_mem_ = VK_NULL_HANDLE;
    void* staging_map_ = nullptr;
    VkDeviceSize staging_size_ = 0;
    int ow_ = 0, oh_ = 0;
    bool overlay_dirty_ = false;
    bool overlay_ready_ = false;
    int dirty_x_ = 0, dirty_y_ = 0, dirty_w_ = 0, dirty_h_ = 0;

    VkBuffer ubo_ = VK_NULL_HANDLE;
    VkDeviceMemory ubo_mem_ = VK_NULL_HANDLE;
    void* ubo_map_ = nullptr;
    VkDescriptorPool dpool_ = VK_NULL_HANDLE;
    VkDescriptorSet dset_ = VK_NULL_HANDLE;

    int win_w_ = 0, win_h_ = 0;
    float fade_ = 1.0f;
    float focus_[4] = {0, 0, 0, 0};
    float focus_r_ = 8.0f;
    bool focus_on_ = false;
    bool reduce_motion_ = false;
    bool swap_dirty_ = false;
    double last_ms_ = 0.0;
    std::string name_;
    std::string err_;
};

bool VulkanPresenter::init(std::string* err)
{
    if (!create_instance(err)) return false;
    /* SDL3's CreateSurface takes an allocator and an out-parameter. */
    if (!SDL_Vulkan_CreateSurface(win_, inst_, nullptr, &surface_)) {
        *err = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
        return false;
    }
    if (!pick_device(err) || !create_device(err)) return false;
    if (!create_swapchain(err)) return false;
    if (!create_render_pass(err) || !create_framebuffers(err) ||
        !create_descriptor_layout(err) || !create_pipeline(err) ||
        !create_commands(err) || !create_sync(err))
        return false;

    /* Uniform buffer. */
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = sizeof(UiParams);
    bci.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (vkCreateBuffer(dev_, &bci, nullptr, &ubo_) != VK_SUCCESS) {
        *err = "uniform buffer failed";
        return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev_, ubo_, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys_, &mp);
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((req.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags &
             (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            type = i;
            break;
        }
    }
    if (type == ~0u) {
        *err = "no host-visible memory for uniforms";
        return false;
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (vkAllocateMemory(dev_, &ai, nullptr, &ubo_mem_) != VK_SUCCESS ||
        vkBindBufferMemory(dev_, ubo_, ubo_mem_, 0) != VK_SUCCESS) {
        *err = "uniform memory failed";
        return false;
    }
    vkMapMemory(dev_, ubo_mem_, 0, sizeof(UiParams), 0, &ubo_map_);

    /* Descriptor pool/set. */
    VkDescriptorPoolSize sizes[2] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
    };
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 1;
    pci.poolSizeCount = 2;
    pci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev_, &pci, nullptr, &dpool_) != VK_SUCCESS) {
        *err = "descriptor pool failed";
        return false;
    }
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = dpool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &dsl_;
    if (vkAllocateDescriptorSets(dev_, &dai, &dset_) != VK_SUCCESS) {
        *err = "descriptor set failed";
        return false;
    }

    /* Sampler. */
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev_, &sci, nullptr, &sampler_) != VK_SUCCESS) {
        *err = "sampler failed";
        return false;
    }

    return true;
}

bool VulkanPresenter::create_instance(std::string* err)
{
    unsigned count = 0;
    const char *const *names = SDL_Vulkan_GetInstanceExtensions(&count);
    if (!names || count == 0) {
        *err = std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> exts(names, names + count);

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Taiji";
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.ppEnabledExtensionNames = exts.data();
    if (vkCreateInstance(&ci, nullptr, &inst_) != VK_SUCCESS) {
        *err = "vkCreateInstance failed";
        return false;
    }
    return true;
}

bool VulkanPresenter::pick_device(std::string* err)
{
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst_, &n, nullptr);
    if (n == 0) {
        *err = "no Vulkan physical device";
        return false;
    }
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst_, &n, devs.data());
    for (VkPhysicalDevice d : devs) {
        uint32_t qn = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qs(qn);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, qs.data());
        for (uint32_t i = 0; i < qn; i++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, surface_, &present);
            if ((qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                phys_ = d;
                qfam_ = i;
                return true;
            }
        }
    }
    *err = "no Vulkan device with graphics + present queue";
    return false;
}

bool VulkanPresenter::create_device(std::string* err)
{
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = qfam_;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    const char* exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &qi;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = exts;
    if (vkCreateDevice(phys_, &ci, nullptr, &dev_) != VK_SUCCESS) {
        *err = "vkCreateDevice failed";
        return false;
    }
    vkGetDeviceQueue(dev_, qfam_, 0, &queue_);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(phys_, &props);
    name_ = std::string("Vulkan 1.1 / ") + props.deviceName;
    return true;
}

bool VulkanPresenter::create_swapchain(std::string* err)
{
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys_, surface_, &caps);
    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
    if (fmt_count) vkGetPhysicalDeviceSurfaceFormatsKHR(phys_, surface_, &fmt_count, fmts.data());
    VkSurfaceFormatKHR chosen = fmts.empty()
        ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}
        : fmts[0];
    for (auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM ||
            f.format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = f;
            break;
        }
    }
    swap_fmt_ = chosen.format;

    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX) {
        int w = win_w_ > 0 ? win_w_ : 1280;
        int h = win_h_ > 0 ? win_h_ : 720;
        ext.width = (uint32_t)std::max(1, std::min(w, (int)caps.maxImageExtent.width));
        ext.height = (uint32_t)std::max(1, std::min(h, (int)caps.maxImageExtent.height));
    }
    extent_ = ext;

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface_;
    ci.minImageCount = std::max(2u, caps.minImageCount);
    if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount)
        ci.minImageCount = caps.maxImageCount;
    ci.imageFormat = swap_fmt_;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = extent_;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(dev_, &ci, nullptr, &swap_) != VK_SUCCESS) {
        *err = "vkCreateSwapchainKHR failed";
        return false;
    }
    uint32_t img_count = 0;
    vkGetSwapchainImagesKHR(dev_, swap_, &img_count, nullptr);
    images_.resize(img_count);
    vkGetSwapchainImagesKHR(dev_, swap_, &img_count, images_.data());
    views_.resize(img_count);
    fbs_.resize(img_count);
    for (uint32_t i = 0; i < img_count; i++) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images_[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = swap_fmt_;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        if (vkCreateImageView(dev_, &vi, nullptr, &views_[i]) != VK_SUCCESS) {
            *err = "swapchain image view failed";
            return false;
        }
    }
    if (pass_) return create_framebuffers(err);
    return true;
}

bool VulkanPresenter::create_framebuffers(std::string* err)
{
    fbs_.assign(views_.size(), VK_NULL_HANDLE);
    for (size_t i = 0; i < views_.size(); i++) {
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = pass_;
        fi.attachmentCount = 1;
        fi.pAttachments = &views_[i];
        fi.width = extent_.width;
        fi.height = extent_.height;
        fi.layers = 1;
        if (vkCreateFramebuffer(dev_, &fi, nullptr, &fbs_[i]) != VK_SUCCESS) {
            *err = "framebuffer failed";
            return false;
        }
    }
    return true;
}

void VulkanPresenter::destroy_swapchain()
{
    for (auto fb : fbs_) if (fb) vkDestroyFramebuffer(dev_, fb, nullptr);
    for (auto v : views_) if (v) vkDestroyImageView(dev_, v, nullptr);
    fbs_.clear();
    views_.clear();
    images_.clear();
    if (swap_) { vkDestroySwapchainKHR(dev_, swap_, nullptr); swap_ = VK_NULL_HANDLE; }
}

bool VulkanPresenter::create_render_pass(std::string* err)
{
    VkAttachmentDescription att{};
    att.format = swap_fmt_;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 1;
    ci.pAttachments = &att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    if (vkCreateRenderPass(dev_, &ci, nullptr, &pass_) != VK_SUCCESS) {
        *err = "render pass failed";
        return false;
    }
    return true;
}

bool VulkanPresenter::create_descriptor_layout(std::string* err)
{
    VkDescriptorSetLayoutBinding b[2]{};
    b[0].binding = 0;
    b[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b[0].descriptorCount = 1;
    b[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b[1].binding = 1;
    b[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b[1].descriptorCount = 1;
    b[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    ci.bindingCount = 2;
    ci.pBindings = b;
    if (vkCreateDescriptorSetLayout(dev_, &ci, nullptr, &dsl_) != VK_SUCCESS) {
        *err = "descriptor layout failed";
        return false;
    }
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &dsl_;
    if (vkCreatePipelineLayout(dev_, &li, nullptr, &pl_) != VK_SUCCESS) {
        *err = "pipeline layout failed";
        return false;
    }
    return true;
}

bool VulkanPresenter::create_pipeline(std::string* err)
{
    vs_ = make_module(present_vk_spv_ui_vert, present_vk_spv_ui_vert_size);
    fs_ = make_module(present_vk_spv_ui_frag, present_vk_spv_ui_frag_size);
    if (!vs_ || !fs_) {
        *err = "shader module failed";
        return false;
    }
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    st[0].module = vs_;
    st[0].pName = "main";
    st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    st[1].module = fs_;
    st[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    ba.blendEnable = VK_FALSE;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &ba;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = st;
    ci.pVertexInputState = &vin;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &ds;
    ci.layout = pl_;
    ci.renderPass = pass_;
    if (vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe_) != VK_SUCCESS) {
        *err = "graphics pipeline failed";
        return false;
    }
    return true;
}

bool VulkanPresenter::create_commands(std::string* err)
{
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = qfam_;
    if (vkCreateCommandPool(dev_, &ci, nullptr, &pool_) != VK_SUCCESS) {
        *err = "command pool failed";
        return false;
    }
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(dev_, &ai, &cmd_) != VK_SUCCESS) {
        *err = "command buffer failed";
        return false;
    }
    return true;
}

bool VulkanPresenter::create_sync(std::string* err)
{
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateSemaphore(dev_, &si, nullptr, &sem_avail_) != VK_SUCCESS ||
        vkCreateSemaphore(dev_, &si, nullptr, &sem_done_) != VK_SUCCESS ||
        vkCreateFence(dev_, &fi, nullptr, &fence_) != VK_SUCCESS) {
        *err = "sync objects failed";
        return false;
    }
    return true;
}

static bool make_image(VkDevice dev, VkPhysicalDevice phys, int w, int h,
                       VkImage& img, VkDeviceMemory& mem, VkImageView& view)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_B8G8R8A8_UNORM;
    ci.extent = {(uint32_t)w, (uint32_t)h, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(dev, &ci, nullptr, &img) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(dev, img, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((req.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            type = i;
            break;
        }
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (vkAllocateMemory(dev, &ai, nullptr, &mem) != VK_SUCCESS) return false;
    vkBindImageMemory(dev, img, mem, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_B8G8R8A8_UNORM;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    return vkCreateImageView(dev, &vi, nullptr, &view) == VK_SUCCESS;
}

bool VulkanPresenter::ensure_overlay(int w, int h, std::string* err)
{
    if (w <= 0 || h <= 0) return false;
    if (overlay_img_ && ow_ == w && oh_ == h) return true;
    vkDeviceWaitIdle(dev_);
    if (overlay_view_) { vkDestroyImageView(dev_, overlay_view_, nullptr); overlay_view_ = VK_NULL_HANDLE; }
    if (overlay_img_) { vkDestroyImage(dev_, overlay_img_, nullptr); overlay_img_ = VK_NULL_HANDLE; }
    if (overlay_mem_) { vkFreeMemory(dev_, overlay_mem_, nullptr); overlay_mem_ = VK_NULL_HANDLE; }
    if (staging_) { vkDestroyBuffer(dev_, staging_, nullptr); staging_ = VK_NULL_HANDLE; }
    if (staging_mem_) { vkFreeMemory(dev_, staging_mem_, nullptr); staging_mem_ = VK_NULL_HANDLE; staging_map_ = nullptr; }
    if (!make_image(dev_, phys_, w, h, overlay_img_, overlay_mem_, overlay_view_)) {
        *err = "overlay image failed";
        return false;
    }
    ow_ = w;
    oh_ = h;
    VkDeviceSize bytes = (VkDeviceSize)w * (VkDeviceSize)h * 4u;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(phys_, &mp);
    if (vkCreateBuffer(dev_, &bci, nullptr, &staging_) != VK_SUCCESS) {
        *err = "overlay staging failed";
        return false;
    }
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(dev_, staging_, &req);
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((req.memoryTypeBits & (1u << i)) &&
            (mp.memoryTypes[i].propertyFlags &
             (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            type = i;
            break;
        }
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (vkAllocateMemory(dev_, &ai, nullptr, &staging_mem_) != VK_SUCCESS ||
        vkBindBufferMemory(dev_, staging_, staging_mem_, 0) != VK_SUCCESS) {
        *err = "overlay staging memory failed";
        return false;
    }
    vkMapMemory(dev_, staging_mem_, 0, bytes, 0, &staging_map_);
    staging_size_ = bytes;
    overlay_ready_ = false;
    write_descriptor();
    return true;
}

void VulkanPresenter::write_descriptor()
{
    VkDescriptorImageInfo ii{sampler_, overlay_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo bi{ubo_, 0, sizeof(UiParams)};
    VkWriteDescriptorSet w[2]{};
    w[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[0].dstSet = dset_;
    w[0].dstBinding = 0;
    w[0].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[0].pImageInfo = &ii;
    w[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[1].dstSet = dset_;
    w[1].dstBinding = 1;
    w[1].descriptorCount = 1;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w[1].pBufferInfo = &bi;
    vkUpdateDescriptorSets(dev_, 2, w, 0, nullptr);
}

void VulkanPresenter::set_overlay_region(const uint32_t* argb, int w, int h,
                                         int stride, int x, int y, int rw, int rh)
{
    if (!argb || w <= 0 || h <= 0) return;
    if (stride <= 0) stride = w;
    if (!ensure_overlay(w, h, &err_)) return;
    int dx = x, dy = y, dw = rw, dh = rh;
    if (!overlay_ready_ || dw <= 0 || dh <= 0) {
        dx = 0; dy = 0; dw = w; dh = h;
    }
    if (dx < 0) { dw += dx; dx = 0; }
    if (dy < 0) { dh += dy; dy = 0; }
    if (dx + dw > w) dw = w - dx;
    if (dy + dh > h) dh = h - dy;
    if (dw <= 0 || dh <= 0) return;
    uint8_t* dst = static_cast<uint8_t*>(staging_map_);
    const uint8_t* src = reinterpret_cast<const uint8_t*>(argb);
    size_t row_bytes = (size_t)dw * 4u;
    for (int row = 0; row < dh; row++) {
        std::memcpy(dst + ((size_t)(dy + row) * (size_t)w + (size_t)dx) * 4u,
                    src + (size_t)(dy + row) * (size_t)stride * 4u + (size_t)dx * 4u,
                    row_bytes);
    }
    dirty_x_ = dx;
    dirty_y_ = dy;
    dirty_w_ = dw;
    dirty_h_ = dh;
    overlay_dirty_ = true;
}

void VulkanPresenter::recreate_swapchain()
{
    if (!dev_) return;
    vkDeviceWaitIdle(dev_);
    destroy_swapchain();
    /* A failed present may leave the semaphores in an undefined state; start
     * with fresh ones so the next submit/present pair is valid. */
    if (sem_avail_) { vkDestroySemaphore(dev_, sem_avail_, nullptr); sem_avail_ = VK_NULL_HANDLE; }
    if (sem_done_) { vkDestroySemaphore(dev_, sem_done_, nullptr); sem_done_ = VK_NULL_HANDLE; }
    std::string e;
    if (!create_swapchain(&e)) {
        err_ = e;
        swap_dirty_ = true;
    }
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(dev_, &si, nullptr, &sem_avail_);
    vkCreateSemaphore(dev_, &si, nullptr, &sem_done_);
    /* The new swapchain has new images: the overlay must be re-uploaded. */
    overlay_dirty_ = true;
}

bool VulkanPresenter::resize(int w, int h)
{
    win_w_ = w;
    win_h_ = h;
    if ((int)extent_.width != w || (int)extent_.height != h) swap_dirty_ = true;
    return true;
}

void VulkanPresenter::end_frame()
{
    Uint64 t0 = SDL_GetPerformanceCounter();
    if (swap_dirty_) {
        recreate_swapchain();
        swap_dirty_ = false;
        if (!swap_) return;
    }
    if (!overlay_ready_ && !overlay_img_) return;

    vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(dev_, 1, &fence_);

    uint32_t idx = 0;
    VkResult acq = vkAcquireNextImageKHR(dev_, swap_, UINT64_MAX, sem_avail_,
                                         VK_NULL_HANDLE, &idx);
    if (acq == VK_ERROR_OUT_OF_DATE_KHR || acq == VK_SUBOPTIMAL_KHR) {
        swap_dirty_ = true;
        return;
    }

    UiParams u{};
    u.p[0] = fade_;
    u.focus[0] = focus_[0]; u.focus[1] = focus_[1];
    u.focus[2] = focus_[2]; u.focus[3] = focus_[3];
    u.focus2[0] = focus_on_ ? 1.0f : 0.0f;
    double now = (double)SDL_GetTicks() / 1000.0;
    u.focus2[1] = reduce_motion_ ? 0.0f
                                : (float)(now * 0.35 - (long)(now * 0.35));
    u.focus2[2] = focus_r_;
    u.view[0] = (float)extent_.width;
    u.view[1] = (float)extent_.height;
    std::memcpy(ubo_map_, &u, sizeof u);

    vkResetCommandBuffer(cmd_, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd_, &bi);

    if (overlay_dirty_) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.oldLayout = overlay_ready_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = overlay_img_;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);
        int cx = dirty_x_, cy = dirty_y_, cw = dirty_w_, ch = dirty_h_;
        if (!overlay_ready_) { cx = 0; cy = 0; cw = ow_; ch = oh_; }
        VkBufferImageCopy c{};
        c.bufferOffset = ((VkDeviceSize)cy * (VkDeviceSize)ow_ + (VkDeviceSize)cx) * 4u;
        c.bufferRowLength = (uint32_t)ow_;
        c.bufferImageHeight = 0;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = 1;
        c.imageOffset = {cx, cy, 0};
        c.imageExtent = {(uint32_t)cw, (uint32_t)ch, 1};
        vkCmdCopyBufferToImage(cmd_, staging_, overlay_img_,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &b);
        overlay_dirty_ = false;
        overlay_ready_ = true;
    }

    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = pass_;
    rp.framebuffer = fbs_[idx];
    rp.renderArea.extent = extent_;
    rp.clearValueCount = 1;
    rp.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp{0.0f, 0.0f, (float)extent_.width, (float)extent_.height, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, extent_};
    vkCmdSetViewport(cmd_, 0, 1, &vp);
    vkCmdSetScissor(cmd_, 0, 1, &sc);
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pl_, 0, 1,
                            &dset_, 0, nullptr);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd_);
    vkEndCommandBuffer(cmd_);

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkSemaphore wait[] = {sem_avail_};
    VkPipelineStageFlags stage[] = {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = wait;
    si.pWaitDstStageMask = stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &sem_done_;
    if (vkQueueSubmit(queue_, 1, &si, fence_) != VK_SUCCESS) return;

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &sem_done_;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swap_;
    pi.pImageIndices = &idx;
    VkResult pr = vkQueuePresentKHR(queue_, &pi);
    if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR)
        swap_dirty_ = true;
    last_ms_ = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
               (double)SDL_GetPerformanceFrequency();
}

void VulkanPresenter::shutdown()
{
    if (dev_) vkDeviceWaitIdle(dev_);
    if (sampler_) vkDestroySampler(dev_, sampler_, nullptr);
    if (staging_) vkDestroyBuffer(dev_, staging_, nullptr);
    if (staging_mem_) vkFreeMemory(dev_, staging_mem_, nullptr);
    if (overlay_view_) vkDestroyImageView(dev_, overlay_view_, nullptr);
    if (overlay_img_) vkDestroyImage(dev_, overlay_img_, nullptr);
    if (overlay_mem_) vkFreeMemory(dev_, overlay_mem_, nullptr);
    if (ubo_) vkDestroyBuffer(dev_, ubo_, nullptr);
    if (ubo_mem_) vkFreeMemory(dev_, ubo_mem_, nullptr);
    if (dpool_) vkDestroyDescriptorPool(dev_, dpool_, nullptr);
    if (fence_) vkDestroyFence(dev_, fence_, nullptr);
    if (sem_avail_) vkDestroySemaphore(dev_, sem_avail_, nullptr);
    if (sem_done_) vkDestroySemaphore(dev_, sem_done_, nullptr);
    if (pool_) vkDestroyCommandPool(dev_, pool_, nullptr);
    if (pipe_) vkDestroyPipeline(dev_, pipe_, nullptr);
    if (vs_) vkDestroyShaderModule(dev_, vs_, nullptr);
    if (fs_) vkDestroyShaderModule(dev_, fs_, nullptr);
    if (pl_) vkDestroyPipelineLayout(dev_, pl_, nullptr);
    if (dsl_) vkDestroyDescriptorSetLayout(dev_, dsl_, nullptr);
    if (dev_) {
        destroy_swapchain();
        if (pass_) vkDestroyRenderPass(dev_, pass_, nullptr);
        vkDestroyDevice(dev_, nullptr);
    }
    if (surface_) vkDestroySurfaceKHR(inst_, surface_, nullptr);
    if (inst_) vkDestroyInstance(inst_, nullptr);
}

}  // namespace

bool gpu_has_vulkan() { return true; }

Presenter* gpu_create_presenter_vk(void* sdl_window, std::string* err)
{
    auto* r = new VulkanPresenter(static_cast<SDL_Window*>(sdl_window));
    if (!r->init(err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace gpu

#endif /* PRESENT_HAVE_VULKAN */
