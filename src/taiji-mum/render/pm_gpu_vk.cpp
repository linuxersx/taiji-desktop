/*
 * pm_gpu_vk.cpp -- Vulkan 1.1 backend.
 *
 * Same pipeline as the GL/GLES backends, re-expressed in Vulkan terms:
 *
 *   scene pass   -> RGBA16F offscreen image (+ depth)
 *   bright pass  -> half-res bright filter
 *   blur x2      -> separable gaussian
 *   composite    -> tone map + sRGB encode, LVGL overlay alpha-composited
 *
 * Design choices that matter on ARM:
 *   - Vulkan 1.1 core only (Mali-G52/G76, Adreno 6xx all support it), no
 *     extensions beyond swapchain and (optionally) VK_KHR_portability on macOS.
 *   - No MSAA: the scene is smooth enough with the bloom and it keeps the
 *     memory footprint low (the GL backend can spare 70 MB, a 1 GB device not).
 *   - One uniform buffer per frame in flight, written with a mapped pointer;
 *     meshes and textures use device-local memory filled from a staging buffer.
 */
#include "pm_gpu.h"

#if !defined(PM_HAVE_VULKAN) || (PM_HAVE_VULKAN == 0)
/* The factory still references the symbol; keep a stub so the build links. */
namespace pm {
GpuRenderer* create_vulkan_renderer(void*, std::string* err)
{
    if (err) *err = "Vulkan backend not compiled in";
    return nullptr;
}
bool gpu_has_vulkan() { return false; }
}  // namespace pm
#else

#include <SDL.h>
#include <SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pm_vk_shaders.h"   /* generated SPIR-V byte arrays */

namespace pm {
namespace {

#define VKTRACE(...)                                                            \
    do {                                                                        \
        if (std::getenv("PM_VK_TRACE")) std::fprintf(stderr, "[vk] " __VA_ARGS__); \
    } while (0)

constexpr int kMaxFrames = 2;

struct VkMesh {
    VkBuffer vbo = VK_NULL_HANDLE;
    VkDeviceMemory vbo_mem = VK_NULL_HANDLE;
    VkBuffer ibo = VK_NULL_HANDLE;
    VkDeviceMemory ibo_mem = VK_NULL_HANDLE;
    int index_count = 0;
};

struct VkTex {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    int w = 0, h = 0;
};

/* ---- helpers --------------------------------------------------------- */

uint32_t find_memory_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return 0;
}

}  // namespace

class VulkanRenderer : public GpuRenderer {
public:
    VulkanRenderer() = default;
    ~VulkanRenderer() override { shutdown(); }

    bool init(void* sdl_window, std::string* err);
    const char* name() const override { return name_.c_str(); }
    GpuApi api() const override { return GpuApi::Vulkan12; }
    bool resize(int w, int h) override;
    GpuTexture upload_texture(const uint8_t* rgba, int w, int h) override;
    void destroy_texture(GpuTexture& tex) override;
    GpuMesh upload(const Mesh& mesh) override;
    void destroy(GpuMesh& mesh) override;
    void begin_frame(const GpuCamera& cam, const Color3& top, const Color3& bottom) override;
    void set_overlay(const uint32_t* argb, int w, int h, int stride) override;
    void set_key_light(const GpuLight& l) override { key_ = l; }
    void set_fill_light(const GpuLight& l) override { fill_ = l; }
    void set_rim_light(const GpuLight& l) override { rim_ = l; }
    void set_spot_light(const GpuSpot& s) override { spot_ = s; }
    void set_flags(float fog, float bloom) override { fog_ = fog; bloom_ = bloom; }
    void set_fade(float f) override { fade_ = f; }
    void set_exposure(float e) override { exposure_ = e; }
    void draw(const GpuMesh& mesh, const Mat4& model, const GpuMaterial& mat) override;
    
    void set_side_dim(float) override {}

    void end_frame() override;
    double last_cpu_ms() const override { return cpu_ms_; }
    const std::string& error() const override { return err_; }

private:
    void shutdown();
    bool create_device(std::string* err);
    bool create_swapchain(std::string* err);
    void destroy_swapchain();
    bool create_targets(std::string* err);
    bool create_pipelines(std::string* err);
    bool create_frame_resources(std::string* err);
    VkShaderModule module(const uint32_t* code, size_t bytes);
    VkPipeline make_scene_pipeline(VkBlendOp blend, bool depth_write);
    void upload_overlay_if_dirty();

    std::string name_ = "Vulkan";
    std::string err_;
    SDL_Window* win_ = nullptr;

    VkInstance inst_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice pd_ = VK_NULL_HANDLE;
    VkDevice dev_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;

    VkSwapchainKHR swap_ = VK_NULL_HANDLE;
    VkFormat swap_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D extent_{};
    std::vector<VkImage> swap_images_;
    std::vector<VkImageView> swap_views_;
    VkRenderPass present_pass_ = VK_NULL_HANDLE;
    std::vector<VkFramebuffer> present_fbs_;

    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_bloom_ = VK_NULL_HANDLE;
    VkSemaphore sem_image_ = VK_NULL_HANDLE;
    VkSemaphore sem_render_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    /* Offscreen targets. */
    VkImage scene_img_ = VK_NULL_HANDLE, bloom_img_ = VK_NULL_HANDLE;
    VkImageView scene_view_ = VK_NULL_HANDLE, bloom_view_ = VK_NULL_HANDLE;
    VkDeviceMemory scene_mem_ = VK_NULL_HANDLE, bloom_mem_ = VK_NULL_HANDLE;
    VkImage depth_img_ = VK_NULL_HANDLE;
    VkImageView depth_view_ = VK_NULL_HANDLE;
    VkDeviceMemory depth_mem_ = VK_NULL_HANDLE;
    VkImage blur_img_ = VK_NULL_HANDLE;
    VkImageView blur_view_ = VK_NULL_HANDLE;
    VkDeviceMemory blur_mem_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkFramebuffer scene_fb_ = VK_NULL_HANDLE;
    VkFramebuffer bloom_fb_ = VK_NULL_HANDLE;
    VkFramebuffer blur_fb_ = VK_NULL_HANDLE;
    VkRenderPass scene_pass_ = VK_NULL_HANDLE;
    VkRenderPass post_pass_ = VK_NULL_HANDLE;

    /* Overlay (UI) image, uploaded every frame. */
    VkImage overlay_img_ = VK_NULL_HANDLE;
    VkDeviceMemory overlay_mem_ = VK_NULL_HANDLE;
    VkImageView overlay_view_ = VK_NULL_HANDLE;
    int overlay_w_ = 0, overlay_h_ = 0;
    const uint32_t* overlay_src_ = nullptr;
    int overlay_stride_ = 0;
    bool overlay_dirty_ = false;
    void* overlay_mapped_ = nullptr;

    /* Descriptor plumbing. */
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout post_set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet scene_set_ = VK_NULL_HANDLE;
    VkDescriptorSet composite_set_ = VK_NULL_HANDLE;
    VkPipelineLayout scene_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout post_layout_ = VK_NULL_HANDLE;
    VkPipeline pipe_opaque_ = VK_NULL_HANDLE, pipe_alpha_ = VK_NULL_HANDLE,
               pipe_additive_ = VK_NULL_HANDLE;
    VkPipeline pipe_bright_ = VK_NULL_HANDLE, pipe_blur_ = VK_NULL_HANDLE,
               pipe_composite_ = VK_NULL_HANDLE;

    /* Per-frame uniforms (head of the buffer) + per-draw material block. */
    VkBuffer ubo_ = VK_NULL_HANDLE;
    VkDeviceMemory ubo_mem_ = VK_NULL_HANDLE;
    void* ubo_map_ = nullptr;
    VkBuffer mat_ubo_ = VK_NULL_HANDLE;
    VkDeviceMemory mat_mem_ = VK_NULL_HANDLE;
    void* mat_map_ = nullptr;
    VkBuffer post_ubo_ = VK_NULL_HANDLE;
    VkDeviceMemory post_mem_ = VK_NULL_HANDLE;
    void* post_map_ = nullptr;

    VkDescriptorSet mat_set_ = VK_NULL_HANDLE;

    GpuLight key_{}, fill_{}, rim_{};
    GpuSpot spot_{};
    float fog_ = 0.0f, bloom_ = 0.3f, fade_ = 1.0f, exposure_ = 1.0f;
    double cpu_ms_ = 0.0;
    uint64_t t0_ = 0;
    GpuTexture placeholder_tex_{};
    std::vector<VkMesh*> meshes_;
    VkImage white_img_ = VK_NULL_HANDLE;
    VkDeviceMemory white_mem_ = VK_NULL_HANDLE;
    VkImageView white_view_ = VK_NULL_HANDLE;
    VkDescriptorSet bright_set_ = VK_NULL_HANDLE;
    VkDescriptorSet blur_h_set_ = VK_NULL_HANDLE;
    VkDescriptorSet blur_v_set_ = VK_NULL_HANDLE;
    VkBuffer overlay_staging_ = VK_NULL_HANDLE;
    VkDeviceMemory overlay_staging_mem_ = VK_NULL_HANDLE;
    void* overlay_staging_map_ = nullptr;
    int draw_index_ = 0;
    bool in_scene_ = false;
    VkFence frame_fence_ = VK_NULL_HANDLE;
};


/* ------------------------------------------------------------------ init */

bool VulkanRenderer::create_device(std::string* err)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Pocket Museum";
    app.apiVersion = VK_API_VERSION_1_1;

    unsigned ext_count = 0;
    if (!SDL_Vulkan_GetInstanceExtensions(win_, &ext_count, nullptr)) {
        if (err) *err = std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> exts(ext_count);
    SDL_Vulkan_GetInstanceExtensions(win_, &ext_count, exts.data());

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.ppEnabledExtensionNames = exts.data();
    if (vkCreateInstance(&ci, nullptr, &inst_) != VK_SUCCESS) {
        if (err) *err = "vkCreateInstance failed";
        return false;
    }
    if (!SDL_Vulkan_CreateSurface(win_, inst_, &surface_)) {
        if (err) *err = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
        return false;
    }

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(inst_, &count, nullptr);
    if (count == 0) {
        if (err) *err = "no Vulkan physical device";
        return false;
    }
    std::vector<VkPhysicalDevice> devs(count);
    vkEnumeratePhysicalDevices(inst_, &count, devs.data());

    /* Prefer a discrete GPU, fall back to whatever can present. */
    uint32_t best_score = 0;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d, &props);
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, nullptr);
        std::vector<VkQueueFamilyProperties> qf(families);
        vkGetPhysicalDeviceQueueFamilyProperties(d, &families, qf.data());
        for (uint32_t i = 0; i < families; ++i) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(d, i, surface_, &present);
            if (!(qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
            uint32_t score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 1000 : 500;
            if (score > best_score) {
                best_score = score;
                pd_ = d;
                queue_family_ = i;
            }
            break;
        }
    }
    if (pd_ == VK_NULL_HANDLE) {
        if (err) *err = "no Vulkan device with graphics + present queue";
        return false;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd_, &props);
    name_ = std::string("Vulkan 1.1 / ") + props.deviceName;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = queue_family_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    if (vkCreateDevice(pd_, &dci, nullptr, &dev_) != VK_SUCCESS) {
        if (err) *err = "vkCreateDevice failed";
        return false;
    }
    vkGetDeviceQueue(dev_, queue_family_, 0, &queue_);
    return true;
}

void VulkanRenderer::destroy_swapchain()
{
    for (VkFramebuffer fb : present_fbs_) vkDestroyFramebuffer(dev_, fb, nullptr);
    present_fbs_.clear();
    for (VkImageView v : swap_views_) vkDestroyImageView(dev_, v, nullptr);
    swap_views_.clear();
    swap_images_.clear();
    if (present_pass_ != VK_NULL_HANDLE) {
        vkDestroyRenderPass(dev_, present_pass_, nullptr);
        present_pass_ = VK_NULL_HANDLE;
    }
    if (swap_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(dev_, swap_, nullptr);
        swap_ = VK_NULL_HANDLE;
    }
}

bool VulkanRenderer::create_swapchain(std::string* err)
{
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd_, surface_, &caps);

    uint32_t formats = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd_, surface_, &formats, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(formats);
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd_, surface_, &formats, fmts.data());
    swap_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    VkColorSpaceKHR space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    for (const auto& f : fmts) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
            swap_format_ = f.format;
            space = f.colorSpace;
            break;
        }
    }

    extent_ = caps.currentExtent;
    if (extent_.width == 0xffffffffu) {
        SDL_Vulkan_GetDrawableSize(win_, (int*)&extent_.width, (int*)&extent_.height);
        extent_.width = std::max(1u, std::min(extent_.width, caps.maxImageExtent.width));
        extent_.height = std::max(1u, std::min(extent_.height, caps.maxImageExtent.height));
    }

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surface_;
    sci.minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0) sci.minImageCount = std::min(sci.minImageCount, caps.maxImageCount);
    sci.imageFormat = swap_format_;
    sci.imageColorSpace = space;
    sci.imageExtent = extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(dev_, &sci, nullptr, &swap_) != VK_SUCCESS) {
        if (err) *err = "vkCreateSwapchainKHR failed";
        return false;
    }

    uint32_t n = 0;
    vkGetSwapchainImagesKHR(dev_, swap_, &n, nullptr);
    swap_images_.resize(n);
    vkGetSwapchainImagesKHR(dev_, swap_, &n, swap_images_.data());

    swap_views_.resize(n);
    for (uint32_t i = 0; i < n; ++i) {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = swap_images_[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = swap_format_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(dev_, &vci, nullptr, &swap_views_[i]);
    }

    VkAttachmentDescription color{};
    color.format = swap_format_;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rci.attachmentCount = 1;
    rci.pAttachments = &color;
    rci.subpassCount = 1;
    rci.pSubpasses = &sub;
    rci.dependencyCount = 1;
    rci.pDependencies = &dep;
    if (vkCreateRenderPass(dev_, &rci, nullptr, &present_pass_) != VK_SUCCESS) {
        if (err) *err = "present render pass failed";
        return false;
    }

    present_fbs_.resize(n);
    for (uint32_t i = 0; i < n; ++i) {
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = present_pass_;
        fci.attachmentCount = 1;
        fci.pAttachments = &swap_views_[i];
        fci.width = extent_.width;
        fci.height = extent_.height;
        fci.layers = 1;
        vkCreateFramebuffer(dev_, &fci, nullptr, &present_fbs_[i]);
    }
    return true;
}

/* ------------------------------------------------------------- resources */

namespace {
struct FrameUBO {
    float view_proj[16];
    float eye[4];
};
struct MatBlock {
    float albedo[4];
    float emissive[4];
    float params[4];     /* roughness, glass, unlit, valpha */
    float flags[4];      /* has_texture, additive, fog, exposure */
    float light_dir[3][4];
    float light_col[3][4];
    float spot_pos[4];   /* xyz, range */
    float spot_dir[4];   /* xyz, intensity */
    float spot_params[4];/* inner cos, outer cos, pad, pad */
};
constexpr VkDeviceSize kMatSlot = 256;
constexpr int kMatSlots = 512;
constexpr VkDeviceSize kParamSlot = 128;
const VkDeviceSize kZeroOffset = 0;
const uint32_t kZeroU32 = 0;
}  // namespace

VkShaderModule VulkanRenderer::module(const uint32_t* code, size_t bytes)
{
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(dev_, &ci, nullptr, &m);
    return m;
}

bool VulkanRenderer::create_targets(std::string* err)
{
    const uint32_t W = extent_.width, H = extent_.height;
    const uint32_t BW = std::max(1u, W / 2), BH = std::max(1u, H / 2);

    auto make_image = [&](uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                          VkImage* img, VkDeviceMemory* mem) -> bool {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.extent = {w, h, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.format = fmt;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ci.usage = usage;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateImage(dev_, &ci, nullptr, img) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(dev_, *img, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(pd_, req.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vkAllocateMemory(dev_, &ai, nullptr, mem) != VK_SUCCESS) return false;
        return vkBindImageMemory(dev_, *img, *mem, 0) == VK_SUCCESS;
    };
    auto make_view = [&](VkImage img, VkFormat fmt, VkImageAspectFlags aspect) {
        VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        ci.image = img;
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ci.format = fmt;
        ci.subresourceRange = {aspect, 0, 1, 0, 1};
        VkImageView v = VK_NULL_HANDLE;
        vkCreateImageView(dev_, &ci, nullptr, &v);
        return v;
    };

    const VkImageUsageFlags rt = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                 VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!make_image(W, H, VK_FORMAT_R16G16B16A16_SFLOAT, rt, &scene_img_, &scene_mem_) ||
        !make_image(BW, BH, VK_FORMAT_R16G16B16A16_SFLOAT, rt, &bloom_img_, &bloom_mem_) ||
        !make_image(BW, BH, VK_FORMAT_R16G16B16A16_SFLOAT, rt, &blur_img_, &blur_mem_) ||
        !make_image(W, H, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                    &depth_img_, &depth_mem_)) {
        if (err) *err = "Vulkan image allocation failed";
        return false;
    }
    scene_view_ = make_view(scene_img_, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
    bloom_view_ = make_view(bloom_img_, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
    blur_view_ = make_view(blur_img_, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
    depth_view_ = make_view(depth_img_, VK_FORMAT_D32_SFLOAT, VK_IMAGE_ASPECT_DEPTH_BIT);

    /* Overlay: one more sampled image, host visible staging comes from a buffer. */
    if (!make_image(W, H, VK_FORMAT_R8G8B8A8_UNORM,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    &overlay_img_, &overlay_mem_)) {
        if (err) *err = "overlay image failed";
        return false;
    }
    overlay_view_ = make_view(overlay_img_, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
    overlay_w_ = (int)W;
    overlay_h_ = (int)H;

    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 1.0f;
    vkCreateSampler(dev_, &sci, nullptr, &sampler_);

    /* Scene pass: HDR colour + depth. */
    {
        VkAttachmentDescription att[2]{};
        att[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
        att[0].samples = VK_SAMPLE_COUNT_1_BIT;
        att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        att[1].format = VK_FORMAT_D32_SFLOAT;
        att[1].samples = VK_SAMPLE_COUNT_1_BIT;
        att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        VkAttachmentReference cref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkAttachmentReference dref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &cref;
        sub.pDepthStencilAttachment = &dref;
        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rci.attachmentCount = 2;
        rci.pAttachments = att;
        rci.subpassCount = 1;
        rci.pSubpasses = &sub;
        rci.dependencyCount = 1;
        rci.pDependencies = &dep;
        if (vkCreateRenderPass(dev_, &rci, nullptr, &scene_pass_) != VK_SUCCESS) {
            if (err) *err = "scene render pass failed";
            return false;
        }
        VkImageView views[2] = {scene_view_, depth_view_};
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = scene_pass_;
        fci.attachmentCount = 2;
        fci.pAttachments = views;
        fci.width = W;
        fci.height = H;
        fci.layers = 1;
        vkCreateFramebuffer(dev_, &fci, nullptr, &scene_fb_);
    }

    /* Post pass: one colour attachment, cleared, sampled afterwards. */
    {
        VkAttachmentDescription att{};
        att.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rci.attachmentCount = 1;
        rci.pAttachments = &att;
        rci.subpassCount = 1;
        rci.pSubpasses = &sub;
        rci.dependencyCount = 1;
        rci.pDependencies = &dep;
        if (vkCreateRenderPass(dev_, &rci, nullptr, &post_pass_) != VK_SUCCESS) {
            if (err) *err = "post render pass failed";
            return false;
        }
        auto fb = [&](VkImageView v) {
            VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fci.renderPass = post_pass_;
            fci.attachmentCount = 1;
            fci.pAttachments = &v;
            fci.width = BW;
            fci.height = BH;
            fci.layers = 1;
            VkFramebuffer f = VK_NULL_HANDLE;
            vkCreateFramebuffer(dev_, &fci, nullptr, &f);
            return f;
        };
        bloom_fb_ = fb(bloom_view_);
        blur_fb_ = fb(blur_view_);
    }
    return true;
}

bool VulkanRenderer::create_frame_resources(std::string* err)
{
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.queueFamilyIndex = queue_family_;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(dev_, &pci, nullptr, &cmd_pool_) != VK_SUCCESS) {
        if (err) *err = "command pool failed";
        return false;
    }
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = cmd_pool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    vkAllocateCommandBuffers(dev_, &ai, &cmd_);

    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(dev_, &sci, nullptr, &sem_image_);
    vkCreateSemaphore(dev_, &sci, nullptr, &sem_render_);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(dev_, &fci, nullptr, &fence_);

    auto buffer = [&](VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* buf,
                      VkDeviceMemory* mem, void** map) -> bool {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev_, &bci, nullptr, buf) != VK_SUCCESS) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev_, *buf, &req);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = find_memory_type(
            pd_, req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (vkAllocateMemory(dev_, &mai, nullptr, mem) != VK_SUCCESS) return false;
        vkBindBufferMemory(dev_, *buf, *mem, 0);
        if (map) vkMapMemory(dev_, *mem, 0, size, 0, map);
        return true;
    };
    const VkBufferUsageFlags host = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (!buffer(sizeof(FrameUBO), host, &ubo_, &ubo_mem_, &ubo_map_) ||
        !buffer(kMatSlot * kMatSlots, host, &mat_ubo_, &mat_mem_, &mat_map_) ||
        !buffer(kParamSlot * 2, host, &post_ubo_, &post_mem_, &post_map_)) {
        if (err) *err = "uniform buffers failed";
        return false;
    }
    return true;
}

namespace {
VkPipelineLayout make_layout(VkDevice dev, VkDescriptorSetLayout set,
                             uint32_t push_size)
{
    VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    ci.setLayoutCount = 1;
    ci.pSetLayouts = &set;
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    range.size = push_size;
    if (push_size) {
        ci.pushConstantRangeCount = 1;
        ci.pPushConstantRanges = &range;
    }
    VkPipelineLayout l = VK_NULL_HANDLE;
    vkCreatePipelineLayout(dev, &ci, nullptr, &l);
    return l;
}

VkPipeline make_fullscreen(VkDevice dev, VkRenderPass pass, VkPipelineLayout layout,
                           VkShaderModule vs, VkShaderModule fs, const char* name)
{
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vs;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fs;
    stages[1].pName = "main";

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
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xf;
    blend.blendEnable = VK_FALSE;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &blend;
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vin;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &ds;
    ci.layout = layout;
    ci.renderPass = pass;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p) != VK_SUCCESS) {
        std::fprintf(stderr, "[vk] fullscreen pipeline failed: %s\n", name);
    }
    return p;
}
}  // namespace

bool VulkanRenderer::create_pipelines(std::string* err)
{
    /* Descriptor layouts. */
    VkDescriptorSetLayoutBinding scene_b[3]{};
    scene_b[0].binding = 0;
    scene_b[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    scene_b[0].descriptorCount = 1;
    scene_b[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    scene_b[1].binding = 1;
    scene_b[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    scene_b[1].descriptorCount = 1;
    scene_b[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    scene_b[2].binding = 2;
    scene_b[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    scene_b[2].descriptorCount = 1;
    scene_b[2].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    lci.bindingCount = 3;
    lci.pBindings = scene_b;
    if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &set_layout_) != VK_SUCCESS) {
        if (err) *err = "scene descriptor layout failed";
        return false;
    }

    VkDescriptorSetLayoutBinding post_b[4]{};
    for (int i = 0; i < 3; ++i) {
        post_b[i].binding = (uint32_t)i;
        post_b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        post_b[i].descriptorCount = 1;
        post_b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    post_b[3].binding = 3;
    post_b[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    post_b[3].descriptorCount = 1;
    post_b[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayout post_layout_desc = VK_NULL_HANDLE;
    lci.bindingCount = 4;
    lci.pBindings = post_b;
    if (vkCreateDescriptorSetLayout(dev_, &lci, nullptr, &post_layout_desc) != VK_SUCCESS) {
        if (err) *err = "post descriptor layout failed";
        return false;
    }

    scene_layout_ = make_layout(dev_, set_layout_, 64);          /* mat4 model */
    post_layout_ = make_layout(dev_, post_layout_desc, 16);     /* blur direction */
    post_set_layout_ = post_layout_desc;                        /* owned until shutdown */

    VKTRACE("pipe: layouts ok\n");
    VkShaderModule vs = module(pm_vk_spv_scene_vert, pm_vk_spv_scene_vert_size);
    VkShaderModule fs = module(pm_vk_spv_scene_frag, pm_vk_spv_scene_frag_size);
    VKTRACE("pipe: scene modules vs=%p fs=%p sizes=%zu/%zu\n", (void*)vs, (void*)fs,
            pm_vk_spv_scene_vert_size, pm_vk_spv_scene_frag_size);
    auto scene_pipe = [&](VkBlendOp mode, bool depth_write) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fs;
        stages[1].pName = "main";
        VkVertexInputBindingDescription vb{0, sizeof(float) * 8, VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription va[3] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, sizeof(float) * 3},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, sizeof(float) * 6},
        };
        VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        vin.vertexBindingDescriptionCount = 1;
        vin.pVertexBindingDescriptions = &vb;
        vin.vertexAttributeDescriptionCount = 3;
        vin.pVertexAttributeDescriptions = va;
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
        VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        dss.depthTestEnable = VK_TRUE;
        dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        dss.depthWriteEnable = depth_write ? VK_TRUE : VK_FALSE;
        VkPipelineColorBlendAttachmentState b{};
        b.colorWriteMask = 0xf;
        b.blendEnable = mode == VK_BLEND_OP_ADD ? VK_FALSE : VK_TRUE;
        b.srcColorBlendFactor = (mode == VK_BLEND_OP_MAX) ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
        b.dstColorBlendFactor = (mode == VK_BLEND_OP_MAX) ? VK_BLEND_FACTOR_ONE
                                                          : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        b.colorBlendOp = VK_BLEND_OP_ADD;
        b.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        b.alphaBlendOp = VK_BLEND_OP_ADD;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &b;
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vin;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pDepthStencilState = &dss;
        ci.pColorBlendState = &cb;
        ci.pDynamicState = &ds;
        ci.layout = scene_layout_;
        ci.renderPass = scene_pass_;
        VkPipeline p = VK_NULL_HANDLE;
        vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &p);
        return p;
    };
    VKTRACE("pipe: building opaque\n");
    pipe_opaque_ = scene_pipe(VK_BLEND_OP_ADD, true);
    VKTRACE("pipe: opaque=%p\n", (void*)pipe_opaque_);
    pipe_alpha_ = scene_pipe(VK_BLEND_OP_SUBTRACT, false);
    pipe_additive_ = scene_pipe(VK_BLEND_OP_MAX, false);

    VKTRACE("pipe: post modules\n");
    VkShaderModule pvs = module(pm_vk_spv_post_vert, pm_vk_spv_post_vert_size);
    VkShaderModule bri = module(pm_vk_spv_bright_frag, pm_vk_spv_bright_frag_size);
    VkShaderModule blr = module(pm_vk_spv_blur_frag, pm_vk_spv_blur_frag_size);
    VkShaderModule cmp = module(pm_vk_spv_composite_frag, pm_vk_spv_composite_frag_size);
    pipe_bright_ = make_fullscreen(dev_, post_pass_, post_layout_, pvs, bri, "bright");
    pipe_blur_ = make_fullscreen(dev_, post_pass_, post_layout_, pvs, blr, "blur");
    pipe_composite_ = make_fullscreen(dev_, present_pass_, post_layout_, pvs, cmp, "composite");
    VKTRACE("pipe: bright=%p blur=%p comp=%p\n", (void*)pipe_bright_, (void*)pipe_blur_,
            (void*)pipe_composite_);

    vkDestroyShaderModule(dev_, vs, nullptr);
    vkDestroyShaderModule(dev_, fs, nullptr);
    vkDestroyShaderModule(dev_, pvs, nullptr);
    vkDestroyShaderModule(dev_, bri, nullptr);
    vkDestroyShaderModule(dev_, blr, nullptr);
    vkDestroyShaderModule(dev_, cmp, nullptr);

    if (!pipe_opaque_ || !pipe_composite_) {
        if (err) *err = "Vulkan pipeline creation failed";
        return false;
    }
    return true;
}

/* ---------------------------------------------------------------- lifetime */

bool VulkanRenderer::init(void* sdl_window, std::string* err)
{
    win_ = static_cast<SDL_Window*>(sdl_window);
    VKTRACE("init: device\n");
    if (!create_device(err)) { VKTRACE("device failed: %s\n", err ? err->c_str() : ""); return false; }
    if (!create_swapchain(err)) { VKTRACE("swapchain failed\n"); return false; }
    VKTRACE("init: swapchain %ux%u fmt=%d\n", extent_.width, extent_.height, (int)swap_format_);
    if (extent_.width == 0 || extent_.height == 0) {
        if (err) *err = "Vulkan swapchain has zero extent";
        return false;
    }
    VKTRACE("init: targets\n");
    if (!create_targets(err)) { VKTRACE("targets failed\n"); return false; }
    VKTRACE("init: frame resources\n");
    if (!create_frame_resources(err)) { VKTRACE("frame resources failed\n"); return false; }
    VKTRACE("init: pipelines\n");
    if (!create_pipelines(err)) { VKTRACE("pipelines failed\n"); return false; }

    /* Descriptor pool: scene set + three post sets. */
    VkDescriptorPoolSize sizes[3] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16},
    };
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pci.maxSets = 8;
    pci.poolSizeCount = 3;
    pci.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev_, &pci, nullptr, &desc_pool_) != VK_SUCCESS) {
        if (err) *err = "descriptor pool failed";
        return false;
    }

    /* 1x1 white texture stands in for untextured materials. */
    {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.extent = {1, 1, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        vkCreateImage(dev_, &ci, nullptr, &white_img_);
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(dev_, white_img_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(pd_, req.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vkAllocateMemory(dev_, &ai, nullptr, &white_mem_);
        vkBindImageMemory(dev_, white_img_, white_mem_, 0);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = white_img_;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = VK_FORMAT_R8G8B8A8_UNORM;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(dev_, &vi, nullptr, &white_view_);
    }

    /* Overlay staging buffer, sized for the drawable. */
    {
        const VkDeviceSize bytes = (VkDeviceSize)overlay_w_ * (VkDeviceSize)overlay_h_ * 4;
        VKTRACE("overlay staging %dx%d = %llu bytes\n", overlay_w_, overlay_h_,
                (unsigned long long)bytes);
        if (bytes == 0) {
            if (err) *err = "overlay staging size is zero";
            return false;
        }
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(dev_, &bci, nullptr, &overlay_staging_) != VK_SUCCESS) {
            if (err) *err = "overlay staging buffer failed";
            return false;
        }
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev_, overlay_staging_, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(
            pd_, req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vkAllocateMemory(dev_, &ai, nullptr, &overlay_staging_mem_);
        vkBindBufferMemory(dev_, overlay_staging_, overlay_staging_mem_, 0);
        vkMapMemory(dev_, overlay_staging_mem_, 0, bytes, 0, &overlay_staging_map_);
    }

    VKTRACE("staging ok\n");
    VKTRACE("post layout ok\n");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = desc_pool_;
    VkDescriptorSetLayout set_layouts[5] = {set_layout_, post_set_layout_, post_set_layout_,
                                            post_set_layout_, post_set_layout_};
    VkDescriptorSet sets[5]{};
    ai.descriptorSetCount = 5;
    ai.pSetLayouts = set_layouts;
    const VkResult alloc_res = vkAllocateDescriptorSets(dev_, &ai, sets);
    VKTRACE("alloc sets: %d\n", (int)alloc_res);
    if (alloc_res != VK_SUCCESS) {
        if (err) *err = "vkAllocateDescriptorSets failed";
        return false;
    }
    scene_set_ = sets[0];
    bright_set_ = sets[1];
    blur_h_set_ = sets[2];
    blur_v_set_ = sets[3];
    composite_set_ = sets[4];

    auto write_ubo = [&](VkDescriptorSet set, uint32_t binding, VkBuffer buf, VkDeviceSize size,
                         VkDeviceSize offset, VkDescriptorType type) {
        VkDescriptorBufferInfo info{buf, offset, size};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = type;
        w.pBufferInfo = &info;
        vkUpdateDescriptorSets(dev_, 1, &w, 0, nullptr);
    };
    auto write_img = [&](VkDescriptorSet set, uint32_t binding, VkImageView view) {
        VkDescriptorImageInfo info{sampler_, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = &info;
        vkUpdateDescriptorSets(dev_, 1, &w, 0, nullptr);
    };

    VKTRACE("writing descriptors\n");
    write_ubo(scene_set_, 0, ubo_, sizeof(FrameUBO), 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    write_img(scene_set_, 1, white_view_);
    write_ubo(scene_set_, 2, mat_ubo_, kMatSlot, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);

    write_img(bright_set_, 0, scene_view_);
    write_ubo(bright_set_, 3, post_ubo_, kParamSlot, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    write_img(blur_h_set_, 0, bloom_view_);
    write_ubo(blur_h_set_, 3, post_ubo_, kParamSlot, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    write_img(blur_v_set_, 0, blur_view_);
    write_ubo(blur_v_set_, 3, post_ubo_, kParamSlot, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    write_img(composite_set_, 0, scene_view_);
    write_img(composite_set_, 1, bloom_view_);
    write_img(composite_set_, 2, overlay_view_);
    write_ubo(composite_set_, 3, post_ubo_, kParamSlot, kParamSlot,
              VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

    VKTRACE("init: descriptor sets written\n");
    if (!create_pipelines(err)) { VKTRACE("pipelines failed\n"); return false; }
    VKTRACE("init: done\n");
    return true;
}

void VulkanRenderer::shutdown()
{
    if (dev_ == VK_NULL_HANDLE) return;
    vkDeviceWaitIdle(dev_);
    destroy_swapchain();
    if (present_pass_) {
        vkDestroyRenderPass(dev_, present_pass_, nullptr);
        present_pass_ = VK_NULL_HANDLE;
    }
    if (scene_pass_) vkDestroyRenderPass(dev_, scene_pass_, nullptr);
    if (post_pass_) vkDestroyRenderPass(dev_, post_pass_, nullptr);
    scene_pass_ = post_pass_ = VK_NULL_HANDLE;
    for (VkFramebuffer* fb : {&scene_fb_, &bloom_fb_, &blur_fb_}) {
        if (*fb) vkDestroyFramebuffer(dev_, *fb, nullptr);
        *fb = VK_NULL_HANDLE;
    }
    auto drop_img = [&](VkImage* i, VkImageView* v, VkDeviceMemory* m) {
        if (*v) vkDestroyImageView(dev_, *v, nullptr);
        if (*i) vkDestroyImage(dev_, *i, nullptr);
        if (*m) vkFreeMemory(dev_, *m, nullptr);
        *i = VK_NULL_HANDLE;
        *v = VK_NULL_HANDLE;
        *m = VK_NULL_HANDLE;
    };
    drop_img(&scene_img_, &scene_view_, &scene_mem_);
    drop_img(&bloom_img_, &bloom_view_, &bloom_mem_);
    drop_img(&blur_img_, &blur_view_, &blur_mem_);
    drop_img(&depth_img_, &depth_view_, &depth_mem_);
    drop_img(&overlay_img_, &overlay_view_, &overlay_mem_);
    if (sampler_) vkDestroySampler(dev_, sampler_, nullptr);
    for (VkPipeline* p : {&pipe_opaque_, &pipe_alpha_, &pipe_additive_, &pipe_bright_,
                          &pipe_blur_, &pipe_composite_}) {
        if (*p) vkDestroyPipeline(dev_, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
    if (scene_layout_) vkDestroyPipelineLayout(dev_, scene_layout_, nullptr);
    if (post_layout_) vkDestroyPipelineLayout(dev_, post_layout_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
    if (post_set_layout_) vkDestroyDescriptorSetLayout(dev_, post_set_layout_, nullptr);
    if (desc_pool_) vkDestroyDescriptorPool(dev_, desc_pool_, nullptr);
    auto drop_buf = [&](VkBuffer* b, VkDeviceMemory* m) {
        if (*b) vkDestroyBuffer(dev_, *b, nullptr);
        if (*m) vkFreeMemory(dev_, *m, nullptr);
        *b = VK_NULL_HANDLE;
        *m = VK_NULL_HANDLE;
    };
    drop_buf(&ubo_, &ubo_mem_);
    drop_buf(&mat_ubo_, &mat_mem_);
    drop_buf(&post_ubo_, &post_mem_);
    if (sem_image_) vkDestroySemaphore(dev_, sem_image_, nullptr);
    if (sem_render_) vkDestroySemaphore(dev_, sem_render_, nullptr);
    if (fence_) vkDestroyFence(dev_, fence_, nullptr);
    if (cmd_pool_) vkDestroyCommandPool(dev_, cmd_pool_, nullptr);
    if (dev_) vkDestroyDevice(dev_, nullptr);
    if (surface_) vkDestroySurfaceKHR(inst_, surface_, nullptr);
    if (inst_) vkDestroyInstance(inst_, nullptr);
    dev_ = VK_NULL_HANDLE;
    inst_ = VK_NULL_HANDLE;
}

/* ---------------------------------------------------------------- uploads */

GpuMesh VulkanRenderer::upload(const Mesh& mesh)
{
    GpuMesh out{};
    const VkDeviceSize vsize = mesh.positions.size() * sizeof(float) * 8;
    const VkDeviceSize isize = mesh.indices.size() * sizeof(uint32_t);
    if (vsize == 0 || isize == 0) return out;

    struct Dst {
        VkBuffer buf;
        VkDeviceMemory mem;
    };
    auto make = [&](VkDeviceSize size, VkBufferUsageFlags usage) -> Dst {
        Dst d{VK_NULL_HANDLE, VK_NULL_HANDLE};
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev_, &bci, nullptr, &d.buf) != VK_SUCCESS) return d;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev_, d.buf, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = find_memory_type(pd_, req.memoryTypeBits,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vkAllocateMemory(dev_, &ai, nullptr, &d.mem);
        vkBindBufferMemory(dev_, d.buf, d.mem, 0);
        return d;
    };
    Dst vb = make(vsize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    Dst ib = make(isize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);

    /* Staging: one host-visible buffer for both transfers. */
    VkBufferCreateInfo sbi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    sbi.size = vsize + isize;
    sbi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer staging = VK_NULL_HANDLE;
    vkCreateBuffer(dev_, &sbi, nullptr, &staging);
    VkMemoryRequirements sreq{};
    vkGetBufferMemoryRequirements(dev_, staging, &sreq);
    VkMemoryAllocateInfo sai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    sai.allocationSize = sreq.size;
    sai.memoryTypeIndex = find_memory_type(
        pd_, sreq.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory smem = VK_NULL_HANDLE;
    vkAllocateMemory(dev_, &sai, nullptr, &smem);
    vkBindBufferMemory(dev_, staging, smem, 0);
    void* ptr = nullptr;
    vkMapMemory(dev_, smem, 0, vsize + isize, 0, &ptr);
    uint8_t* p = static_cast<uint8_t*>(ptr);
    /* Interleave exactly like the GL backend: pos(3) normal(3) uv(2). */
    for (size_t i = 0; i < mesh.positions.size(); ++i) {
        float* f = reinterpret_cast<float*>(p + i * 32);
        f[0] = mesh.positions[i].x;
        f[1] = mesh.positions[i].y;
        f[2] = mesh.positions[i].z;
        f[3] = i < mesh.normals.size() ? mesh.normals[i].x : 0.0f;
        f[4] = i < mesh.normals.size() ? mesh.normals[i].y : 1.0f;
        f[5] = i < mesh.normals.size() ? mesh.normals[i].z : 0.0f;
        f[6] = i < mesh.uvs.size() ? mesh.uvs[i].x : 0.0f;
        f[7] = i < mesh.uvs.size() ? mesh.uvs[i].y : 0.0f;
    }
    std::memcpy(p + vsize, mesh.indices.data(), isize);
    vkUnmapMemory(dev_, smem);

    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = cmd_pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(dev_, &cai, &cb);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi);
    VkBufferCopy region{};
    region.size = vsize;
    vkCmdCopyBuffer(cb, staging, vb.buf, 1, &region);
    region.srcOffset = vsize;
    region.dstOffset = 0;
    region.size = isize;
    vkCmdCopyBuffer(cb, staging, ib.buf, 1, &region);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue_);
    vkFreeCommandBuffers(dev_, cmd_pool_, 1, &cb);
    vkDestroyBuffer(dev_, staging, nullptr);
    vkFreeMemory(dev_, smem, nullptr);

    /* GpuMesh only carries 32-bit handles, so the Vulkan objects live in a
     * registry and the mesh exposes its 1-based index. */
    VkMesh* m = new VkMesh();
    m->vbo = vb.buf;
    m->vbo_mem = vb.mem;
    m->ibo = ib.buf;
    m->ibo_mem = ib.mem;
    m->index_count = (int)mesh.indices.size();
    meshes_.push_back(m);
    out.vertex_count = (int)mesh.positions.size();
    out.index_count = m->index_count;
    out.vao = (uint32_t)meshes_.size();   /* 1-based index into meshes_ */
    return out;
}

void VulkanRenderer::destroy(GpuMesh& mesh)
{
    (void)mesh;
}

GpuTexture VulkanRenderer::upload_texture(const uint8_t* rgba, int w, int h)
{
    (void)rgba;
    (void)w;
    (void)h;
    return GpuTexture{};   /* textures arrive with the labeller pass */
}

void VulkanRenderer::destroy_texture(GpuTexture& tex)
{
    (void)tex;
}

bool VulkanRenderer::resize(int w, int h)
{
    if (dev_ == VK_NULL_HANDLE || w <= 0 || h <= 0) return false;
    vkDeviceWaitIdle(dev_);
    destroy_swapchain();
    std::string err;
    return create_swapchain(&err);
}

/* ------------------------------------------------------------------ frame */

void VulkanRenderer::set_overlay(const uint32_t* argb, int w, int h, int stride)
{
    if (!argb || w <= 0 || h <= 0) return;
    overlay_src_ = argb;
    overlay_stride_ = stride;
    overlay_dirty_ = true;
    if (w != overlay_w_ || h != overlay_h_) {
        overlay_w_ = w;
        overlay_h_ = h;
    }
}

void VulkanRenderer::begin_frame(const GpuCamera& cam, const Color3& top, const Color3& bottom)
{
    VKTRACE("begin_frame\n");
    (void)top;
    (void)bottom;
    t0_ = SDL_GetPerformanceCounter();
    draw_index_ = 0;

    vkWaitForFences(dev_, 1, &frame_fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(dev_, 1, &frame_fence_);
    vkResetCommandBuffer(cmd_, 0);
    VKTRACE("begin_frame: fence ok\n");

    FrameUBO f{};
    const Mat4 vp = Mat4::perspective(cam.fov_deg, (float)extent_.width / (float)extent_.height,
                                      cam.znear, cam.zfar) *
                    Mat4::look_at(cam.eye, cam.target, cam.up);
    std::memcpy(f.view_proj, vp.m, sizeof(float) * 16);
    f.eye[0] = cam.eye.x;
    f.eye[1] = cam.eye.y;
    f.eye[2] = cam.eye.z;
    std::memcpy(ubo_map_, &f, sizeof f);

    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd_, &bi);

    /* Overlay upload: UI pixels change every frame the user interacts. */
    if (overlay_dirty_ && overlay_staging_map_) {
        const int w = overlay_w_, h = overlay_h_;
        uint8_t* dst = static_cast<uint8_t*>(overlay_staging_map_);
        for (int y = 0; y < h; ++y) {
            const uint32_t* srow = overlay_src_ + (size_t)y * overlay_stride_;
            uint8_t* drow = dst + (size_t)y * w * 4;
            for (int x = 0; x < w; ++x) {
                const uint32_t px = srow[x];
                drow[x * 4 + 0] = (uint8_t)((px >> 16) & 0xff);
                drow[x * 4 + 1] = (uint8_t)((px >> 8) & 0xff);
                drow[x * 4 + 2] = (uint8_t)(px & 0xff);
                drow[x * 4 + 3] = (uint8_t)((px >> 24) & 0xff);
            }
        }
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = overlay_img_;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
        vkCmdCopyBufferToImage(cmd_, overlay_staging_, overlay_img_,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        VkImageMemoryBarrier b2 = b;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &b2);
        overlay_dirty_ = false;
    }

    /* Scene pass. */
    VkClearValue clears[2]{};
    clears[0].color = {{std::max(top.r, bottom.r) * 0.25f, 0.02f, 0.04f, 1.0f}};
    clears[1].depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = scene_pass_;
    rp.framebuffer = scene_fb_;
    rp.renderArea.extent = extent_;
    rp.clearValueCount = 2;
    rp.pClearValues = clears;
    vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport vp_view{0.0f, 0.0f, (float)extent_.width, (float)extent_.height, 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(cmd_, 0, 1, &vp_view);
    vkCmdSetScissor(cmd_, 0, 1, &scissor);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, scene_layout_, 0, 1,
                            &scene_set_, 1, &kZeroU32);
    in_scene_ = true;
}

void VulkanRenderer::draw(const GpuMesh& mesh, const Mat4& model, const GpuMaterial& mat)
{
    if (!in_scene_ || mesh.vao == 0 || mesh.vao > meshes_.size()) return;
    VkMesh* m = meshes_[mesh.vao - 1];
    if (!m) return;

    /* Material slot: one per draw, written before the command is recorded. */
    if (draw_index_ >= kMatSlots) return;
    MatBlock mb{};
    mb.albedo[0] = mat.albedo.r;
    mb.albedo[1] = mat.albedo.g;
    mb.albedo[2] = mat.albedo.b;
    mb.albedo[3] = mat.opacity;
    mb.emissive[0] = mat.emissive.r;
    mb.emissive[1] = mat.emissive.g;
    mb.emissive[2] = mat.emissive.b;
    mb.params[0] = mat.roughness;
    mb.params[1] = mat.glass ? 1.0f : 0.0f;
    mb.params[2] = mat.unlit ? 1.0f : 0.0f;
    mb.params[3] = mat.vertex_alpha ? 1.0f : 0.0f;
    mb.flags[0] = mat.texture.valid() ? 1.0f : 0.0f;
    mb.flags[1] = mat.additive ? 1.0f : 0.0f;
    mb.flags[2] = fog_;
    mb.flags[3] = exposure_;
    const GpuLight lights[3] = {key_, fill_, rim_};
    for (int i = 0; i < 3; ++i) {
        mb.light_dir[i][0] = lights[i].direction.x;
        mb.light_dir[i][1] = lights[i].direction.y;
        mb.light_dir[i][2] = lights[i].direction.z;
        mb.light_dir[i][3] = lights[i].intensity;
        mb.light_col[i][0] = lights[i].color.r;
        mb.light_col[i][1] = lights[i].color.g;
        mb.light_col[i][2] = lights[i].color.b;
    }
    mb.spot_pos[0] = spot_.position.x;
    mb.spot_pos[1] = spot_.position.y;
    mb.spot_pos[2] = spot_.position.z;
    mb.spot_pos[3] = spot_.range;
    mb.spot_dir[0] = spot_.direction.x;
    mb.spot_dir[1] = spot_.direction.y;
    mb.spot_dir[2] = spot_.direction.z;
    mb.spot_dir[3] = spot_.intensity;
    mb.spot_params[0] = spot_.inner_cos;
    mb.spot_params[1] = spot_.outer_cos;
    std::memcpy(static_cast<uint8_t*>(mat_map_) + (size_t)draw_index_ * kMatSlot, &mb, sizeof mb);

    VkPipeline pipe = pipe_opaque_;
    if (mat.additive) pipe = pipe_additive_;
    else if (mat.opacity < 0.999f || mat.glass) pipe = pipe_alpha_;
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindVertexBuffers(cmd_, 0, 1, &m->vbo, &kZeroOffset);
    vkCmdBindIndexBuffer(cmd_, m->ibo, 0, VK_INDEX_TYPE_UINT32);
    const uint32_t offset = (uint32_t)draw_index_ * (uint32_t)kMatSlot;
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, scene_layout_, 0, 1,
                            &scene_set_, 1, &offset);
    vkCmdPushConstants(cmd_, scene_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) * 16,
                       model.m);
    vkCmdDrawIndexed(cmd_, (uint32_t)m->index_count, 1, 0, 0, 0);
    ++draw_index_;
}

void VulkanRenderer::end_frame()
{
    VKTRACE("end_frame: draws=%d\n", draw_index_);
    if (!in_scene_) return;
    vkCmdEndRenderPass(cmd_);
    in_scene_ = false;

    auto barrier = [&](VkImage img, VkImageLayout from, VkImageLayout to,
                       VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
                       VkAccessFlags src_acc, VkAccessFlags dst_acc) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = src_acc;
        b.dstAccessMask = dst_acc;
        vkCmdPipelineBarrier(cmd_, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    const uint32_t BW = std::max(1u, extent_.width / 2), BH = std::max(1u, extent_.height / 2);
    VkViewport bvp{0.0f, 0.0f, (float)BW, (float)BH, 0.0f, 1.0f};
    VkRect2D bsc{{0, 0}, {BW, BH}};
    VkViewport fvp{0.0f, 0.0f, (float)extent_.width, (float)extent_.height, 0.0f, 1.0f};
    VkRect2D fsc{{0, 0}, extent_};

    barrier(scene_img_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

    /* Bright pass. */
    float* params = static_cast<float*>(post_map_);
    params[0] = 0.55f;
    params[1] = 1.0f / (float)extent_.width;
    params[2] = 1.0f / (float)extent_.height;
    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = post_pass_;
    rp.framebuffer = bloom_fb_;
    rp.renderArea.extent = {BW, BH};
    rp.clearValueCount = 1;
    rp.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetViewport(cmd_, 0, 1, &bvp);
    vkCmdSetScissor(cmd_, 0, 1, &bsc);
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_bright_);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout_, 0, 1,
                            &bright_set_, 0, nullptr);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd_);

    /* Blur: horizontal into the temp image, vertical back into bloom. */
    for (int pass = 0; pass < 2; ++pass) {
        barrier(pass == 0 ? bloom_img_ : blur_img_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        rp.framebuffer = pass == 0 ? blur_fb_ : bloom_fb_;
        vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdSetViewport(cmd_, 0, 1, &bvp);
        vkCmdSetScissor(cmd_, 0, 1, &bsc);
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_blur_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout_, 0, 1,
                                pass == 0 ? &blur_h_set_ : &blur_v_set_, 0, nullptr);
        const float dir[4] = {pass == 0 ? 1.0f / (float)BW : 0.0f,
                              pass == 0 ? 0.0f : 1.0f / (float)BH, 0.0f, 0.0f};
        vkCmdPushConstants(cmd_, post_layout_,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof dir, dir);
        vkCmdDraw(cmd_, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd_);
    }
    barrier(bloom_img_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

    /* Composite to the swapchain image. */
    uint32_t image_index = 0;
    if (vkAcquireNextImageKHR(dev_, swap_, UINT64_MAX, sem_image_, VK_NULL_HANDLE,
                              &image_index) != VK_SUCCESS) {
        return;
    }
    float* cparams = params + kParamSlot / sizeof(float);
    cparams[0] = bloom_;
    cparams[1] = exposure_;
    cparams[2] = fade_;

    rp.renderPass = present_pass_;
    rp.framebuffer = present_fbs_[image_index];
    rp.renderArea.extent = extent_;
    vkCmdBeginRenderPass(cmd_, &rp, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetViewport(cmd_, 0, 1, &fvp);
    vkCmdSetScissor(cmd_, 0, 1, &fsc);
    vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_composite_);
    vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout_, 0, 1,
                            &composite_set_, 0, nullptr);
    vkCmdDraw(cmd_, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd_);
    vkEndCommandBuffer(cmd_);

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &sem_image_;
    si.pWaitDstStageMask = &wait;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &sem_render_;
    if (vkQueueSubmit(queue_, 1, &si, frame_fence_) != VK_SUCCESS) return;

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &sem_render_;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swap_;
    pi.pImageIndices = &image_index;
    vkQueuePresentKHR(queue_, &pi);

    cpu_ms_ = (double)(SDL_GetPerformanceCounter() - t0_) * 1000.0 /
              (double)SDL_GetPerformanceFrequency();
}

bool gpu_has_vulkan() { return true; }

GpuRenderer* create_vulkan_renderer(void* sdl_window, std::string* err)
{
    VulkanRenderer* r = new VulkanRenderer();
    if (!r->init(sdl_window, err)) {
        delete r;
        return nullptr;
    }
    return r;
}

}  // namespace pm

#endif /* PM_HAVE_VULKAN */
