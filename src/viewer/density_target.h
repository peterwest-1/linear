#pragma once

#include "vk_context.h"

// Offscreen float attachment that accumulates optical density, plus the fullscreen
// pass that converts it to a displayable image with exp(-density).
//
// Why this exists, stated honestly. The alpha-blend path is already exactly
// Beer-Lambert in the continuum at alpha = 1 - exp(-ink) (see
// LineRenderer::inkToAlpha), and measured against it this path is worth about ONE
// grey level: at ink 0.10 the darkest pixel reached 0/255 here versus 1/255 there,
// with identical percentiles. The theoretical 8-bit stall -- each blend subtracts
// alpha*dst and rounds, so below roughly 1/(510*alpha) the pixel stops darkening --
// lands under a single level at any ink this project actually uses, and did not
// reproduce in testing.
//
// What it does buy is not pixels but guarantees:
//
//   - The attachment IS Optimizer::ink_, computed by the GPU the same way
//     depositLine computes it, and the resolve IS shade(). The front view reproduces
//     the CPU render by construction rather than by coincidence -- measured at 1.0%
//     mean absolute difference against a headless run of the same seed.
//   - Addition commutes, so order independence is structural. The alpha path only
//     gets it because depth writes happen to be off.
//   - No quantisation floor at all, whatever ink or line count someone chooses later.
//
// The B key keeps both paths live so the comparison stays checkable rather than
// being a claim in a comment.
class DensityTarget
{
public:
    // Picks a float format the device can both blend into and sample from. Returns
    // VK_FORMAT_UNDEFINED if there is none, in which case the viewer stays on the
    // alpha-blend path.
    static VkFormat pickFormat(VkPhysicalDevice physical);

    bool init(VkContext &ctx, VkFormat format);
    void shutdown(VkDevice device);

    // Recreated alongside the swapchain, since it matches the window size.
    bool resize(VkContext &ctx);

    VkRenderPass renderPass() const { return renderPass_; }

    // Accumulation pass, cleared to zero density.
    void beginPass(VkCommandBuffer cmd, VkExtent2D extent);
    void endPass(VkCommandBuffer cmd);

    // Draws the fullscreen triangle that applies exp(-density). Must be called
    // inside the swapchain render pass.
    void drawTonemap(VkCommandBuffer cmd);

    bool valid() const { return image_ != VK_NULL_HANDLE; }

private:
    bool createAttachment(VkContext &ctx);
    bool createRenderPass(VkDevice device);
    bool createDescriptors(VkDevice device);
    bool createPipeline(VkContext &ctx);
    void destroyAttachment(VkDevice device);

    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};

    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkFramebuffer framebuffer_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;

    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;

    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};
