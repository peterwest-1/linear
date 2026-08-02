#include "vk_context.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace
{
    bool check(VkResult r, const char *what)
    {
        if (r == VK_SUCCESS)
            return true;
        std::fprintf(stderr, "vulkan: %s failed (%d)\n", what, (int)r);
        return false;
    }

    uint32_t findMemoryType(VkPhysicalDevice pd, uint32_t typeBits, VkMemoryPropertyFlags want)
    {
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(pd, &props);
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return UINT32_MAX;
    }

    // The largest supported count not exceeding what was asked for. Requesting more
    // than the device offers quietly gets less rather than failing to start -- an
    // unantialiased window is worth having; no window is not.
    VkSampleCountFlagBits clampSamples(VkSampleCountFlags supported, int requested)
    {
        const VkSampleCountFlagBits ladder[] = {VK_SAMPLE_COUNT_16_BIT, VK_SAMPLE_COUNT_8_BIT,
                                                VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT};
        for (VkSampleCountFlagBits bit : ladder)
            if ((int)bit <= requested && (supported & bit))
                return bit;
        return VK_SAMPLE_COUNT_1_BIT;
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT,
        const VkDebugUtilsMessengerCallbackDataEXT *data,
        void *)
    {
        std::fprintf(stderr, "[vk] %s\n", data->pMessage);
        // Loud on purpose. Anything the layers call an error is a bug in this code,
        // not something to triage later, and a stack trace at the point of the
        // mistake is worth far more than a log line after the fact.
        if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
            std::abort();
        return VK_FALSE;
    }

    void fillMessengerInfo(VkDebugUtilsMessengerCreateInfoEXT &info)
    {
        info = {};
        info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        if (std::getenv("LINEAR_VK_VERBOSE"))
            info.messageSeverity |= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
        info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        info.pfnUserCallback = debugCallback;
    }

    bool haveValidationLayer()
    {
        uint32_t n = 0;
        vkEnumerateInstanceLayerProperties(&n, nullptr);
        std::vector<VkLayerProperties> layers(n);
        vkEnumerateInstanceLayerProperties(&n, layers.data());
        for (const VkLayerProperties &l : layers)
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0)
                return true;
        return false;
    }

    const char *deviceTypeName(VkPhysicalDeviceType t)
    {
        switch (t)
        {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "cpu";
        default:                                     return "other";
        }
    }

    // Deliberately NOT "prefer discrete", which is the usual rule. On a hybrid laptop
    // the discrete part is often the one with the less mature driver -- this machine
    // pairs Intel's ANV with NVK on a GP108, and ANV is the safer bet by a wide
    // margin. Integrated wins ties; --gpu N overrides the whole question.
    int scoreDevice(VkPhysicalDeviceType t)
    {
        switch (t)
        {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 400;
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 300;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 200;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:            return 100; // lavapipe: works, slowly
        default:                                     return 50;
        }
    }

    const char *const kDeviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    // Note: VkContext deliberately does NOT install a framebuffer-size callback or
    // claim the window's user pointer. GLFW gives exactly one user pointer per
    // window, and the owner needs it for its own state; having both grab it means
    // one silently casts the other's pointer to the wrong type. The owner installs
    // the callback and calls markResized().

    bool supportsSwapchain(VkPhysicalDevice dev)
    {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> ext(n);
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &n, ext.data());
        for (const VkExtensionProperties &e : ext)
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
                return true;
        return false;
    }

}

VkContext::~VkContext() { shutdown(); }

bool VkContext::init(const VkContextOptions &opt)
{
    if (!glfwInit())
    {
        std::fprintf(stderr, "glfw: init failed\n");
        return false;
    }
    if (!glfwVulkanSupported())
    {
        std::fprintf(stderr, "glfw: no Vulkan loader/ICD visible\n");
        return false;
    }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API); // we are not creating a GL context
    window_ = glfwCreateWindow(opt.width, opt.height, opt.title, nullptr, nullptr);
    if (!window_)
    {
        std::fprintf(stderr, "glfw: window creation failed\n");
        return false;
    }
    initialised_ = true; // from here on shutdown() has work to do

    return createInstance() &&
           check(glfwCreateWindowSurface(instance_, window_, nullptr, &surface_), "create surface") &&
           pickPhysicalDevice(opt.gpuIndex) &&
           createDevice() &&
           pickSampleCount(opt.msaa) &&
           createSwapchain() &&
           createRenderPass() &&
           createColorTarget() &&
           createFramebuffers() &&
           createCommandBuffers() &&
           createSyncObjects();
}

bool VkContext::createInstance()
{
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "linear";
    app.apiVersion = VK_API_VERSION_1_0;

    uint32_t glfwCount = 0;
    const char **glfwExt = glfwGetRequiredInstanceExtensions(&glfwCount);
    if (!glfwExt)
    {
        std::fprintf(stderr, "glfw: no required instance extensions reported\n");
        return false;
    }
    std::vector<const char *> extensions(glfwExt, glfwExt + glfwCount);

    std::vector<const char *> layers;
#ifndef NDEBUG
    const bool validation = haveValidationLayer();
    if (validation)
    {
        layers.push_back("VK_LAYER_KHRONOS_validation");
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    else
    {
        std::fprintf(stderr,
                     "vulkan: validation layer not installed -- "
                     "`apt install vulkan-validationlayers`\n");
    }
#else
    const bool validation = false;
#endif

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = (uint32_t)extensions.size();
    info.ppEnabledExtensionNames = extensions.data();
    info.enabledLayerCount = (uint32_t)layers.size();
    info.ppEnabledLayerNames = layers.empty() ? nullptr : layers.data();

    // Synchronisation validation is off by default and is precisely what catches
    // frames-in-flight mistakes -- the class of bug this code is most likely to have.
    const VkValidationFeatureEnableEXT enables[] = {
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT features{};
    features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = enables;

    // Chained into the create info as well as created standalone below: this one
    // reports problems raised by vkCreateInstance and vkDestroyInstance themselves,
    // which the standalone messenger cannot see because it does not exist yet.
    VkDebugUtilsMessengerCreateInfoEXT messengerInfo{};
    if (validation)
    {
        fillMessengerInfo(messengerInfo);
        messengerInfo.pNext = &features;
        info.pNext = &messengerInfo;
    }

    if (!check(vkCreateInstance(&info, nullptr, &instance_), "vkCreateInstance"))
        return false;

    if (validation)
    {
        auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(
            instance_, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT standalone{};
        fillMessengerInfo(standalone);
        if (create)
            create(instance_, &standalone, nullptr, &messenger_);
    }
    return true;
}

bool VkContext::pickPhysicalDevice(int requested)
{
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    if (count == 0)
    {
        std::fprintf(stderr, "vulkan: no physical devices\n");
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());

    int bestScore = -1;
    int bestIndex = -1;
    bool requestedUsable = false;

    for (uint32_t i = 0; i < count; ++i)
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(devices[i], &props);

        uint32_t qCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &qCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(qCount);
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &qCount, families.data());

        uint32_t gfx = UINT32_MAX, present = UINT32_MAX;
        for (uint32_t q = 0; q < qCount; ++q)
        {
            if (families[q].queueFlags & VK_QUEUE_GRAPHICS_BIT)
                gfx = std::min(gfx, q);
            VkBool32 canPresent = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], q, surface_, &canPresent);
            if (canPresent)
                present = std::min(present, q);
        }

        const bool usable = gfx != UINT32_MAX && present != UINT32_MAX &&
                            supportsSwapchain(devices[i]);

        // Every candidate is logged so that --gpu N is easy to aim, and so a machine
        // that picks a surprising device explains itself without a rebuild.
        std::printf("  gpu %u: %-40s %-10s %s\n", i, props.deviceName,
                    deviceTypeName(props.deviceType), usable ? "" : "(unusable)");

        if (!usable)
            continue;

        if (requested == (int)i)
            requestedUsable = true;

        const int score = scoreDevice(props.deviceType);
        if (score > bestScore)
        {
            bestScore = score;
            bestIndex = (int)i;
        }
    }

    if (requested >= 0)
    {
        if (!requestedUsable)
        {
            std::fprintf(stderr, "vulkan: --gpu %d is not a usable device\n", requested);
            return false;
        }
        bestIndex = requested; // an explicit choice overrides the scoring entirely
    }
    else if (bestIndex < 0)
    {
        std::fprintf(stderr, "vulkan: no device can present to the window surface\n");
        return false;
    }

    physical_ = devices[(size_t)bestIndex];

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical_, &props);
    deviceName_ = props.deviceName;

    uint32_t qCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(qCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physical_, &qCount, families.data());
    for (uint32_t q = 0; q < qCount; ++q)
    {
        if ((families[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && graphicsFamily_ == UINT32_MAX)
            graphicsFamily_ = q;
        VkBool32 canPresent = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(physical_, q, surface_, &canPresent);
        if (canPresent && presentFamily_ == UINT32_MAX)
            presentFamily_ = q;
    }

    std::printf("  using gpu %d: %s\n", bestIndex, deviceName_.c_str());
    return true;
}

bool VkContext::createDevice()
{
    const float priority = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> queues;

    VkDeviceQueueCreateInfo q{};
    q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;

    q.queueFamilyIndex = graphicsFamily_;
    queues.push_back(q);
    if (presentFamily_ != graphicsFamily_)
    {
        q.queueFamilyIndex = presentFamily_;
        queues.push_back(q);
    }

    VkPhysicalDeviceFeatures features{}; // wideLines deliberately not requested

    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = (uint32_t)queues.size();
    info.pQueueCreateInfos = queues.data();
    info.pEnabledFeatures = &features;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = kDeviceExtensions;

    if (!check(vkCreateDevice(physical_, &info, nullptr, &device_), "vkCreateDevice"))
        return false;

    vkGetDeviceQueue(device_, graphicsFamily_, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, presentFamily_, 0, &presentQueue_);
    return true;
}

bool VkContext::createSwapchain()
{
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);

    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &formatCount, formats.data());
    if (formats.empty())
        return false;

    // UNORM, never _SRGB. loadImage divides by 255 with no sRGB decode and savePNG
    // multiplies by 255 with no encode, so the optimiser works in gamma-encoded
    // values treated as linear. An _SRGB swapchain would apply a conversion the CPU
    // path does not, and the window would come out visibly lighter than result.png.
    VkSurfaceFormatKHR chosen = formats[0];
    for (const VkSurfaceFormatKHR &f : formats)
    {
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            chosen = f;
            break;
        }
    }
    format_ = chosen.format;

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(window_, &fbw, &fbh);
    if (caps.currentExtent.width != UINT32_MAX)
    {
        extent_ = caps.currentExtent;
    }
    else
    {
        extent_.width = std::clamp((uint32_t)fbw, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent_.height = std::clamp((uint32_t)fbh, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && imageCount > caps.maxImageCount)
        imageCount = caps.maxImageCount;

    VkSwapchainCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = surface_;
    info.minImageCount = imageCount;
    info.imageFormat = format_;
    info.imageColorSpace = chosen.colorSpace;
    info.imageExtent = extent_;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    info.preTransform = caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    // FIFO is guaranteed present and is vsync -- which is what we want. The viewer
    // should sit pinned at the refresh rate, leaving the rest of the machine to the
    // optimiser rather than rendering frames nobody sees.
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.clipped = VK_TRUE;

    const uint32_t families[] = {graphicsFamily_, presentFamily_};
    if (graphicsFamily_ != presentFamily_)
    {
        info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        info.queueFamilyIndexCount = 2;
        info.pQueueFamilyIndices = families;
    }
    else
    {
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    if (!check(vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_), "vkCreateSwapchainKHR"))
        return false;

    uint32_t n = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    images_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, images_.data());

    views_.resize(n);
    for (uint32_t i = 0; i < n; ++i)
    {
        VkImageViewCreateInfo v{};
        v.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        v.image = images_[i];
        v.viewType = VK_IMAGE_VIEW_TYPE_2D;
        v.format = format_;
        v.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        v.subresourceRange.levelCount = 1;
        v.subresourceRange.layerCount = 1;
        if (!check(vkCreateImageView(device_, &v, nullptr, &views_[i]), "vkCreateImageView"))
            return false;
    }
    return true;
}

bool VkContext::pickSampleCount(int requested)
{
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physical_, &props);

    // Colour only -- there is no depth attachment anywhere in this viewer, so
    // framebufferDepthSampleCounts has no say.
    samples_ = clampSamples(props.limits.framebufferColorSampleCounts, requested < 1 ? 1 : requested);

    if (samples_ == VK_SAMPLE_COUNT_1_BIT)
        std::fprintf(stderr, "note: no multisampling -- lines will be hard-edged\n");
    else
        std::printf("  %dx multisampling\n", (int)samples_);
    return true;
}

bool VkContext::createColorTarget()
{
    if (samples_ == VK_SAMPLE_COUNT_1_BIT)
        return true; // drawn straight into the swapchain image
    if (extent_.width == 0 || extent_.height == 0)
        return true; // minimised

    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format_;
    image.extent = {extent_.width, extent_.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = samples_;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    // TRANSIENT: the samples exist only between the pass beginning and the resolve at
    // the end of it, never outside. A tiler can keep the whole thing in tile memory
    // and never allocate it at all.
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check(vkCreateImage(device_, &image, nullptr, &colorImage_), "vkCreateImage (msaa)"))
        return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, colorImage_, &req);

    // Lazily allocated where it exists -- the point of a transient attachment -- and
    // ordinary device memory where it does not.
    uint32_t type = findMemoryType(physical_, req.memoryTypeBits,
                                   VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
    if (type == UINT32_MAX)
        type = findMemoryType(physical_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX)
    {
        std::fprintf(stderr, "vulkan: no memory type for the multisample target\n");
        return false;
    }

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    if (!check(vkAllocateMemory(device_, &alloc, nullptr, &colorMemory_), "vkAllocateMemory (msaa)"))
        return false;
    vkBindImageMemory(device_, colorImage_, colorMemory_, 0);

    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = colorImage_;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format_;
    view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view.subresourceRange.levelCount = 1;
    view.subresourceRange.layerCount = 1;
    return check(vkCreateImageView(device_, &view, nullptr, &colorView_), "vkCreateImageView (msaa)");
}

void VkContext::destroyColorTarget()
{
    if (colorView_ != VK_NULL_HANDLE)
        vkDestroyImageView(device_, colorView_, nullptr);
    if (colorImage_ != VK_NULL_HANDLE)
        vkDestroyImage(device_, colorImage_, nullptr);
    if (colorMemory_ != VK_NULL_HANDLE)
        vkFreeMemory(device_, colorMemory_, nullptr);
    colorView_ = VK_NULL_HANDLE;
    colorImage_ = VK_NULL_HANDLE;
    colorMemory_ = VK_NULL_HANDLE;
}

bool VkContext::createRenderPass()
{
    // One colour attachment and nothing else. No depth buffer is created at all:
    // blending here is order-independent by construction, so depth would only cost
    // memory and bandwidth to achieve nothing.
    const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;

    // Attachment 0 is what is drawn into; attachment 1, when multisampling, is the
    // swapchain image the samples resolve down to at the end of the subpass.
    VkAttachmentDescription attachments[2]{};

    VkAttachmentDescription &colour = attachments[0];
    colour.format = format_;
    colour.samples = samples_;
    colour.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    // Nothing reads the individual samples once they are resolved, so there is no
    // reason to write them back out to memory.
    colour.storeOp = multisampled ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                  : VK_ATTACHMENT_STORE_OP_STORE;
    colour.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colour.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colour.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colour.finalLayout = multisampled ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                      : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription &resolve = attachments[1];
    resolve.format = format_;
    resolve.samples = VK_SAMPLE_COUNT_1_BIT;
    // Every pixel of it is written by the resolve, so there is nothing to preserve.
    resolve.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    resolve.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    resolve.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    resolve.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    resolve.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    resolve.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference ref{};
    ref.attachment = 0;
    ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference resolveRef{};
    resolveRef.attachment = 1;
    resolveRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    subpass.pResolveAttachments = multisampled ? &resolveRef : nullptr;

    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = 0;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = multisampled ? 2u : 1u;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dep;

    return check(vkCreateRenderPass(device_, &info, nullptr, &renderPass_), "vkCreateRenderPass");
}

bool VkContext::createFramebuffers()
{
    framebuffers_.resize(views_.size());
    for (size_t i = 0; i < views_.size(); ++i)
    {
        // Order must match the render pass: draw target first, resolve target second.
        const VkImageView attachments[2] = {
            colorView_ != VK_NULL_HANDLE ? colorView_ : views_[i], views_[i]};

        VkFramebufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        info.renderPass = renderPass_;
        info.attachmentCount = colorView_ != VK_NULL_HANDLE ? 2u : 1u;
        info.pAttachments = attachments;
        info.width = extent_.width;
        info.height = extent_.height;
        info.layers = 1;
        if (!check(vkCreateFramebuffer(device_, &info, nullptr, &framebuffers_[i]),
                   "vkCreateFramebuffer"))
            return false;
    }
    return true;
}

bool VkContext::createCommandBuffers()
{
    VkCommandPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = graphicsFamily_;
    if (!check(vkCreateCommandPool(device_, &pool, nullptr, &commandPool_), "vkCreateCommandPool"))
        return false;

    commandBuffers_.resize(kFramesInFlight);
    VkCommandBufferAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = commandPool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = (uint32_t)commandBuffers_.size();
    return check(vkAllocateCommandBuffers(device_, &alloc, commandBuffers_.data()),
                 "vkAllocateCommandBuffers");
}

bool VkContext::createSyncObjects()
{
    VkSemaphoreCreateInfo sem{};
    sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT; // so the first frame does not hang

    imageAvailable_.resize(kFramesInFlight);
    inFlight_.resize(kFramesInFlight);
    for (int i = 0; i < kFramesInFlight; ++i)
    {
        if (!check(vkCreateSemaphore(device_, &sem, nullptr, &imageAvailable_[(size_t)i]), "semaphore") ||
            !check(vkCreateFence(device_, &fence, nullptr, &inFlight_[(size_t)i]), "fence"))
            return false;
    }

    renderFinished_.resize(images_.size());
    for (size_t i = 0; i < images_.size(); ++i)
        if (!check(vkCreateSemaphore(device_, &sem, nullptr, &renderFinished_[i]), "semaphore"))
            return false;

    return true;
}

void VkContext::destroySwapchain()
{
    // Sized to the window, so it goes with the swapchain rather than outliving it.
    destroyColorTarget();

    for (VkFramebuffer fb : framebuffers_)
        vkDestroyFramebuffer(device_, fb, nullptr);
    framebuffers_.clear();

    for (VkImageView v : views_)
        vkDestroyImageView(device_, v, nullptr);
    views_.clear();

    for (VkSemaphore s : renderFinished_)
        vkDestroySemaphore(device_, s, nullptr);
    renderFinished_.clear();

    if (swapchain_ != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    images_.clear();
}

bool VkContext::recreateSwapchain()
{
    // Minimised: the framebuffer is 0x0 and a swapchain cannot be created. Block
    // until it comes back rather than spinning on failed creates.
    int w = 0, h = 0;
    glfwGetFramebufferSize(window_, &w, &h);
    while ((w == 0 || h == 0) && !glfwWindowShouldClose(window_))
    {
        glfwWaitEvents();
        glfwGetFramebufferSize(window_, &w, &h);
    }

    vkDeviceWaitIdle(device_);
    destroySwapchain();

    if (!createSwapchain() || !createColorTarget() || !createFramebuffers())
        return false;

    // renderFinished_ is sized by swapchain image count, which can change.
    VkSemaphoreCreateInfo sem{};
    sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    renderFinished_.resize(images_.size());
    for (size_t i = 0; i < images_.size(); ++i)
        if (!check(vkCreateSemaphore(device_, &sem, nullptr, &renderFinished_[i]), "semaphore"))
            return false;

    resized_ = false;
    swapchainRecreated_ = true;
    return true;
}

bool VkContext::shouldClose() const { return glfwWindowShouldClose(window_); }

VkCommandBuffer VkContext::beginFrame()
{
    vkWaitForFences(device_, 1, &inFlight_[frame_], VK_TRUE, UINT64_MAX);

    if (resized_)
    {
        if (!recreateSwapchain())
            return VK_NULL_HANDLE;
    }

    const VkResult acquired = vkAcquireNextImageKHR(
        device_, swapchain_, UINT64_MAX, imageAvailable_[frame_], VK_NULL_HANDLE, &imageIndex_);

    if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
    {
        recreateSwapchain();
        return VK_NULL_HANDLE; // skip this frame; the caller simply tries again
    }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
    {
        std::fprintf(stderr, "vulkan: vkAcquireNextImageKHR failed (%d)\n", (int)acquired);
        return VK_NULL_HANDLE;
    }

    // Reset only once we know we are going to submit, or a skipped frame would leave
    // the fence unsignalled and the next wait would hang.
    vkResetFences(device_, 1, &inFlight_[frame_]);

    VkCommandBuffer cmd = commandBuffers_[frame_];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return VK_NULL_HANDLE;

    frameActive_ = true;
    return cmd;
}

void VkContext::beginSwapchainPass(VkCommandBuffer cmd, float pr, float pg, float pb)
{
    // The paper the alpha path draws onto, white by default. The density path covers
    // every pixel with the tonemap triangle, so this only shows through there if that
    // pass is skipped.
    // Indexed by attachment, so the resolve target needs an entry even though its
    // load op discards it.
    VkClearValue clear[2]{};
    clear[0].color = {{pr, pg, pb, 1.0f}};
    clear[1].color = {{pr, pg, pb, 1.0f}};

    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = renderPass_;
    pass.framebuffer = framebuffers_[imageIndex_];
    pass.renderArea.extent = extent_;
    pass.clearValueCount = colorView_ != VK_NULL_HANDLE ? 2u : 1u;
    pass.pClearValues = clear;
    vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);

    // Dynamic, so a resize does not mean rebuilding every pipeline.
    VkViewport viewport{};
    viewport.width = (float)extent_.width;
    viewport.height = (float)extent_.height;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.extent = extent_;
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void VkContext::endSwapchainPass(VkCommandBuffer cmd) { vkCmdEndRenderPass(cmd); }

void VkContext::endFrame()
{
    if (!frameActive_)
        return;
    frameActive_ = false;

    VkCommandBuffer cmd = commandBuffers_[frame_];
    if (!check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer"))
        return;

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &imageAvailable_[frame_];
    submit.pWaitDstStageMask = &waitStage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &renderFinished_[imageIndex_]; // per image, not per frame
    vkQueueSubmit(graphicsQueue_, 1, &submit, inFlight_[frame_]);

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &renderFinished_[imageIndex_];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &imageIndex_;

    const VkResult r = vkQueuePresentKHR(presentQueue_, &present);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR || resized_)
        resized_ = true; // handled at the top of the next beginFrame
    else if (r != VK_SUCCESS)
        std::fprintf(stderr, "vulkan: vkQueuePresentKHR failed (%d)\n", (int)r);

    frame_ = (frame_ + 1) % kFramesInFlight;
}

void VkContext::shutdown()
{
    if (!initialised_)
        return;
    initialised_ = false;

    if (device_ != VK_NULL_HANDLE)
    {
        vkDeviceWaitIdle(device_);
        destroySwapchain();

        for (VkSemaphore s : imageAvailable_)
            vkDestroySemaphore(device_, s, nullptr);
        imageAvailable_.clear();
        for (VkFence f : inFlight_)
            vkDestroyFence(device_, f, nullptr);
        inFlight_.clear();

        if (commandPool_ != VK_NULL_HANDLE)
            vkDestroyCommandPool(device_, commandPool_, nullptr);
        if (renderPass_ != VK_NULL_HANDLE)
            vkDestroyRenderPass(device_, renderPass_, nullptr);
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
    }

    if (surface_ != VK_NULL_HANDLE)
        vkDestroySurfaceKHR(instance_, surface_, nullptr);

    if (messenger_ != VK_NULL_HANDLE)
    {
        auto destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(
            instance_, "vkDestroyDebugUtilsMessengerEXT");
        if (destroy)
            destroy(instance_, messenger_, nullptr);
    }

    if (instance_ != VK_NULL_HANDLE)
        vkDestroyInstance(instance_, nullptr);
    instance_ = VK_NULL_HANDLE;

    if (window_)
        glfwDestroyWindow(window_);
    window_ = nullptr;
    glfwTerminate();
}
