#pragma once

#include <GLFW/glfw3.h>

#include <cstdint>
#include <string>
#include <vector>

struct VkContextOptions
{
    int width = 1280;
    int height = 800;
    const char *title = "linear";

    // Index into the list vkEnumeratePhysicalDevices returns. -1 picks automatically;
    // every candidate is logged at startup so the number is easy to find.
    int gpuIndex = -1;

    // Requested multisample count, clamped down to whatever the device actually
    // supports. 1 disables it.
    //
    // This is not decoration. Every pixel of the picture is a line edge, and a
    // one-sample rasteriser gives each of them binary coverage -- a hard staircase --
    // while the CPU rasteriser splats every sample bilinearly across four pixels. The
    // window was rendering the cloud visibly worse than savePNG does. Resolving N
    // samples restores coverage weighting, which is the same thing the splat
    // approximates; see the note in DensityTarget on why that is exact rather than
    // merely close for the density path.
    int msaa = 8;
};

// Window, instance, device, swapchain and per-frame synchronisation.
//
// Deliberately knows nothing about lines, optimisers or pipelines -- it hands out a
// command buffer inside a cleared render pass and takes it back. Everything specific
// to what is being drawn lives in Viewer.
class VkContext
{
public:
    static constexpr int kFramesInFlight = 2;

    ~VkContext();

    VkContext() = default;
    VkContext(const VkContext &) = delete;
    VkContext &operator=(const VkContext &) = delete;

    bool init(const VkContextOptions &opt);
    void shutdown();

    bool shouldClose() const;

    // Acquires a swapchain image and begins recording. Returns VK_NULL_HANDLE when
    // the frame should be skipped entirely, which happens while the swapchain is
    // being rebuilt or the window is minimised -- the caller just tries again.
    //
    // Deliberately does NOT begin a render pass: the caller may want to render into
    // an offscreen target first and only then draw to the screen.
    VkCommandBuffer beginFrame();

    // The swapchain pass, cleared to white. Sets a full-extent viewport and scissor.
    // Clears to the paper colour, white unless the caller tints it. See palette.h.
    void beginSwapchainPass(VkCommandBuffer cmd, float pr = 1.0f, float pg = 1.0f,
                            float pb = 1.0f);
    void endSwapchainPass(VkCommandBuffer cmd);

    void endFrame();

    // Called from the GLFW resize callback; also set when a present reports the
    // swapchain is out of date.
    void markResized() { resized_ = true; }

    // True once after each swapchain rebuild. Anything sized to match the window --
    // an offscreen attachment, say -- has to be rebuilt when this reports true, and
    // it is safe to do so immediately: recreateSwapchain waits for the device to go
    // idle first, so nothing is still reading the old resources.
    bool consumeSwapchainRecreated()
    {
        const bool v = swapchainRecreated_;
        swapchainRecreated_ = false;
        return v;
    }

    GLFWwindow *window() const { return window_; }
    VkDevice device() const { return device_; }
    VkPhysicalDevice physicalDevice() const { return physical_; }
    VkRenderPass renderPass() const { return renderPass_; }
    VkExtent2D extent() const { return extent_; }

    // For a UI toolkit that wants to record into the swapchain pass and needs the
    // handles to build its own pipeline and upload its own textures.
    VkInstance instance() const { return instance_; }
    VkQueue graphicsQueue() const { return graphicsQueue_; }
    uint32_t graphicsFamily() const { return graphicsFamily_; }
    uint32_t imageCount() const { return (uint32_t)images_.size(); }

    // Every pipeline recorded into the swapchain pass must be built with this, and
    // that includes the ones this class knows nothing about -- the tonemap resolve
    // and ImGui's.
    VkSampleCountFlagBits sampleCount() const { return samples_; }
    uint32_t frameIndex() const { return frame_; }
    const char *deviceName() const { return deviceName_.c_str(); }

    float aspect() const
    {
        return extent_.height > 0 ? (float)extent_.width / (float)extent_.height : 1.0f;
    }

private:
    bool createInstance();
    bool pickPhysicalDevice(int requested);
    bool createDevice();
    bool pickSampleCount(int requested);
    bool createSwapchain();
    bool createRenderPass();
    bool createColorTarget();
    void destroyColorTarget();
    bool createFramebuffers();
    bool createCommandBuffers();
    bool createSyncObjects();

    void destroySwapchain();
    bool recreateSwapchain();

    GLFWwindow *window_ = nullptr;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;

    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    std::string deviceName_;
    uint32_t graphicsFamily_ = UINT32_MAX;
    uint32_t presentFamily_ = UINT32_MAX;

    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue graphicsQueue_ = VK_NULL_HANDLE;
    VkQueue presentQueue_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;

    // The multisampled attachment everything is drawn into, resolved to the swapchain
    // image as the pass ends. Left null when samples_ is 1, in which case the pass has
    // a single attachment and the swapchain image is drawn to directly.
    VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;
    VkImage colorImage_ = VK_NULL_HANDLE;
    VkDeviceMemory colorMemory_ = VK_NULL_HANDLE;
    VkImageView colorView_ = VK_NULL_HANDLE;

    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> commandBuffers_; // one per frame in flight

    std::vector<VkSemaphore> imageAvailable_; // per frame in flight
    std::vector<VkFence> inFlight_;           // per frame in flight

    // Per SWAPCHAIN IMAGE, not per frame in flight. Indexing this by frame is the
    // canonical tutorial bug: the semaphore is waited on by vkQueuePresentKHR for a
    // particular image, so tying it to the frame slot lets a present wait on a
    // semaphore a later submit is already reusing. Synchronisation validation flags
    // it; the symptom otherwise is intermittent corruption.
    std::vector<VkSemaphore> renderFinished_;

    uint32_t frame_ = 0;
    uint32_t imageIndex_ = 0;
    bool resized_ = false;
    bool swapchainRecreated_ = false;
    bool frameActive_ = false;
    bool initialised_ = false;
};
