#include "line_renderer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace
{
    // Compiled from src/viewer/shaders/* by glslc at build time and embedded, so the
    // binary does not care what directory it is run from.
    const uint32_t kLineVertSpv[] =
#include "shaders/line.vert.inc"
        ;
    const uint32_t kLineFragSpv[] =
#include "shaders/line.frag.inc"
        ;
    const uint32_t kDensityFragSpv[] =
#include "shaders/density.frag.inc"
        ;

    struct PushConstants
    {
        glm::mat4 viewProj;
        float alpha; // used by the alpha-blend pipeline
        float ink;   // used by the density pipeline
        float tint;  // paper/ink palette strength, used by the alpha-blend pipeline
    };

    VkShaderModule createModule(VkDevice device, const uint32_t *code, size_t bytes)
    {
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = bytes;
        info.pCode = code;

        VkShaderModule module = VK_NULL_HANDLE;
        if (vkCreateShaderModule(device, &info, nullptr, &module) != VK_SUCCESS)
            std::fprintf(stderr, "vulkan: vkCreateShaderModule failed\n");
        return module;
    }

    // Preference order matters: on an integrated GPU, DEVICE_LOCAL and HOST_VISIBLE
    // are the same memory, so asking for both gets writes that land straight where
    // the GPU reads them with no staging copy at all.
    uint32_t findMemoryType(VkPhysicalDevice pd, uint32_t typeBits, VkMemoryPropertyFlags want)
    {
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(pd, &props);
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return UINT32_MAX;
    }

    // The two line pipelines differ only in fragment shader, blend state and target
    // render pass, so everything else is shared here.
    bool buildPipeline(VkDevice device, VkPipelineLayout layout, VkRenderPass renderPass,
                       VkSampleCountFlagBits samples, const uint32_t *fragSpv, size_t fragBytes,
                       bool additive, VkPipeline *out)
    {
        VkShaderModule vert = createModule(device, kLineVertSpv, sizeof(kLineVertSpv));
        VkShaderModule frag = createModule(device, fragSpv, fragBytes);
        if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE)
            return false;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";

        VkVertexInputBindingDescription binding{};
        binding.binding = 0;
        binding.stride = sizeof(glm::vec3);
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

        VkVertexInputAttributeDescription attribute{};
        attribute.location = 0;
        attribute.binding = 0;
        attribute.format = VK_FORMAT_R32G32B32_SFLOAT;
        attribute.offset = 0;

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = 1;
        vertexInput.pVertexAttributeDescriptions = &attribute;

        VkPipelineInputAssemblyStateCreateInfo assembly{};
        assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;

        VkPipelineViewportStateCreateInfo viewport{};
        viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo raster{};
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE; // lines have no facing
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        // Exactly 1.0. Anything else needs the wideLines feature, and beyond
        // portability a wider line spreads its density over more pixels, which breaks
        // the correspondence with the CPU rasteriser's one-pixel splat.
        raster.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        // Must match the pass this pipeline is recorded into. With more than one
        // sample the rasteriser gives each line fractional coverage of the pixels it
        // straddles instead of all-or-nothing, which is what removes the staircase --
        // and, on the density path, what makes the deposit coverage-weighted.
        multisample.rasterizationSamples = samples;

        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        if (additive)
        {
            // Pure accumulation into a float attachment. This IS depositLine().
            blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        }
        else
        {
            // The spec's original: GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA.
            blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                   VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        }

        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.attachmentCount = 1;
        colorBlend.pAttachments = &blend;

        const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{};
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamics;

        VkGraphicsPipelineCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pDepthStencilState = nullptr; // neither render pass has a depth attachment
        info.pColorBlendState = &colorBlend;
        info.pDynamicState = &dynamic;
        info.layout = layout;
        info.renderPass = renderPass;
        info.subpass = 0;

        const VkResult r =
            vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, out);

        vkDestroyShaderModule(device, vert, nullptr);
        vkDestroyShaderModule(device, frag, nullptr);

        if (r != VK_SUCCESS)
        {
            std::fprintf(stderr, "vulkan: vkCreateGraphicsPipelines failed (%d)\n", (int)r);
            return false;
        }
        return true;
    }
}

bool LineRenderer::init(VkContext &ctx, int maxLines, VkRenderPass densityPass,
                        VkSampleCountFlagBits densitySamples)
{
    maxLines_ = maxLines > 0 ? maxLines : 1;
    scratch_.resize((size_t)maxLines_ * 2);

    VkDevice device = ctx.device();

    // ---- pipeline layout: everything travels as push constants ----
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(PushConstants); // 76 bytes, inside the 128 every device guarantees

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
    {
        std::fprintf(stderr, "vulkan: vkCreatePipelineLayout failed\n");
        return false;
    }

    // Both pipelines are built up front, so the B key switches with no hitch.
    if (!buildPipeline(device, layout_, ctx.renderPass(), ctx.sampleCount(), kLineFragSpv,
                       sizeof(kLineFragSpv),
                       false, &alphaPipeline_))
        return false;

    if (densityPass != VK_NULL_HANDLE &&
        !buildPipeline(device, layout_, densityPass, densitySamples, kDensityFragSpv,
                       sizeof(kDensityFragSpv),
                       true, &densityPipeline_))
        return false;

    // ---- one vertex buffer per frame in flight ----
    //
    // Sized once: the line count cannot change during a run, so there is no growth
    // path to get wrong. Two buffers plus two frames in flight means the CPU never
    // writes a buffer the GPU is still reading -- the in-flight fence guarantees it.
    const VkDeviceSize size = sizeof(glm::vec3) * (VkDeviceSize)maxLines_ * 2;
    buffers_.resize(VkContext::kFramesInFlight);

    for (FrameBuffer &fb : buffers_)
    {
        VkBufferCreateInfo bufferInfo{};
        bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufferInfo.size = size;
        bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bufferInfo, nullptr, &fb.buffer) != VK_SUCCESS)
        {
            std::fprintf(stderr, "vulkan: vkCreateBuffer failed\n");
            return false;
        }

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, fb.buffer, &req);

        const VkMemoryPropertyFlags hostVisible =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

        uint32_t type = findMemoryType(ctx.physicalDevice(), req.memoryTypeBits,
                                       hostVisible | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
            type = findMemoryType(ctx.physicalDevice(), req.memoryTypeBits, hostVisible);
        if (type == UINT32_MAX)
        {
            std::fprintf(stderr, "vulkan: no host-visible memory type for the vertex buffer\n");
            return false;
        }

        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = type;
        if (vkAllocateMemory(device, &alloc, nullptr, &fb.memory) != VK_SUCCESS)
        {
            std::fprintf(stderr, "vulkan: vkAllocateMemory failed\n");
            return false;
        }

        vkBindBufferMemory(device, fb.buffer, fb.memory, 0);

        // Mapped once and left mapped for the lifetime of the program. Repeatedly
        // mapping and unmapping would cost more than the copy itself.
        if (vkMapMemory(device, fb.memory, 0, size, 0, &fb.mapped) != VK_SUCCESS)
        {
            std::fprintf(stderr, "vulkan: vkMapMemory failed\n");
            return false;
        }
    }

    return true;
}

void LineRenderer::draw(VkCommandBuffer cmd, uint32_t frameIndex, const std::vector<Line> &lines,
                        const NormalizeTransform &norm, const glm::mat4 &viewProj, float ink,
                        float tint, Mode mode)
{
    if (lines.empty() || buffers_.empty())
        return;

    VkPipeline pipeline = mode == Mode::Density ? densityPipeline_ : alphaPipeline_;
    if (pipeline == VK_NULL_HANDLE)
        return;

    const size_t count = std::min(lines.size(), (size_t)maxLines_);

    // Retired segments are compacted out rather than collapsed to a degenerate point:
    // a zero-length line still rasterises a pixel, and a few hundred of those would be
    // a scattering of stray dots exactly where the retirement was supposed to have
    // cleared them. `drawn` is what reaches the buffer, so the vertex count follows it
    // and not the array size.
    size_t drawn = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const Line &l = lines[i];
        if (!l.active)
            continue;
        scratch_[drawn * 2 + 0] = glm::vec3(norm.x(l.x0), norm.y(l.y0), norm.z(l.z0));
        scratch_[drawn * 2 + 1] = glm::vec3(norm.x(l.x1), norm.y(l.y1), norm.z(l.z1));
        ++drawn;
    }

    if (drawn == 0)
        return;

    FrameBuffer &fb = buffers_[frameIndex % buffers_.size()];
    std::memcpy(fb.mapped, scratch_.data(), drawn * 2 * sizeof(glm::vec3));

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &fb.buffer, &offset);

    PushConstants push{};
    push.viewProj = viewProj;
    push.alpha = inkToAlpha(ink);
    push.tint = tint;
    push.ink = ink;
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(push), &push);

    vkCmdDraw(cmd, (uint32_t)(drawn * 2), 1, 0, 0);
}

void LineRenderer::shutdown(VkDevice device)
{
    for (FrameBuffer &fb : buffers_)
    {
        if (fb.memory != VK_NULL_HANDLE)
        {
            vkUnmapMemory(device, fb.memory);
            vkFreeMemory(device, fb.memory, nullptr);
        }
        if (fb.buffer != VK_NULL_HANDLE)
            vkDestroyBuffer(device, fb.buffer, nullptr);
    }
    buffers_.clear();

    if (alphaPipeline_ != VK_NULL_HANDLE)
        vkDestroyPipeline(device, alphaPipeline_, nullptr);
    if (densityPipeline_ != VK_NULL_HANDLE)
        vkDestroyPipeline(device, densityPipeline_, nullptr);
    if (layout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, layout_, nullptr);
    alphaPipeline_ = VK_NULL_HANDLE;
    densityPipeline_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
}
