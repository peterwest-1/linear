#pragma once

#include <glm/glm.hpp>

#include <cmath>
#include <vector>

#include "line.h"
#include "transform.h"
#include "vk_context.h"

// Draws the segment set as GL_LINES-equivalent geometry.
//
// One pipeline, one vertex buffer per frame in flight, no index buffer and no depth
// attachment. The line count is fixed for a run, so every buffer is allocated once at
// startup and never resized.
class LineRenderer
{
public:
    enum class Mode
    {
        // Composites black at alpha onto the white swapchain image. The spec's
        // original instruction; correct in the continuum, floored by 8-bit rounding.
        AlphaBlend,
        // Adds raw density into a float attachment, for the exp(-density) pass to
        // resolve. Order-independent and unaffected by 8-bit quantisation.
        Density,
    };

    // densityPass may be VK_NULL_HANDLE, in which case only the alpha-blend pipeline
    // is built and Mode::Density is unavailable.
    //
    // Each pipeline's sample count has to match the pass it will be recorded into,
    // and the two passes choose independently -- the swapchain's colour format and
    // the density target's float format need not support the same counts.
    bool init(VkContext &ctx, int maxLines, VkRenderPass densityPass,
              VkSampleCountFlagBits densitySamples);
    void shutdown(VkDevice device);

    bool hasDensityPipeline() const { return densityPipeline_ != VK_NULL_HANDLE; }

    // Transforms `lines` into the current frame's mapped buffer and records the draw.
    void draw(VkCommandBuffer cmd, uint32_t frameIndex, const std::vector<Line> &lines,
              const NormalizeTransform &norm, const glm::mat4 &viewProj, float ink, float tint,
              Mode mode);

    // Blending a black source over white n times gives (1-alpha)^n; the CPU
    // rasteriser gives exp(-n*ink) via shade(). Those are the same curve exactly when
    // alpha = 1 - exp(-ink), so this is Beer-Lambert rather than an approximation of
    // it -- at least until 8-bit destination rounding stalls the darks.
    static float inkToAlpha(float ink) { return 1.0f - std::exp(-ink); }

private:
    struct FrameBuffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void *mapped = nullptr;
    };

    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline alphaPipeline_ = VK_NULL_HANDLE;
    VkPipeline densityPipeline_ = VK_NULL_HANDLE;
    std::vector<FrameBuffer> buffers_;
    int maxLines_ = 0;

    // Vertices are built here, in ordinary memory, then memcpy'd across in one go.
    // Mapped host-visible memory is very likely write-combined, where reads are
    // catastrophically slow -- so it is only ever written, never read or accumulated
    // into.
    std::vector<glm::vec3> scratch_;
};
