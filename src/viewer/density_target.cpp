#include "density_target.h"

#include <cstdio>

namespace
{
    const uint32_t kTonemapVertSpv[] =
#include "shaders/tonemap.vert.inc"
        ;
    const uint32_t kTonemapFragSpv[] =
#include "shaders/tonemap.frag.inc"
        ;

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

    uint32_t findMemoryType(VkPhysicalDevice pd, uint32_t typeBits, VkMemoryPropertyFlags want)
    {
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(pd, &props);
        for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
            if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return UINT32_MAX;
    }
}

VkFormat DensityTarget::pickFormat(VkPhysicalDevice physical)
{
    // R16F first: densities live in roughly [0, 20], where half floats carry about
    // three decimal digits -- far more than 8-bit ever offered, at half the
    // bandwidth of R32F. Blending support for float formats is optional, hence the
    // query rather than an assumption.
    const VkFormat candidates[] = {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R32_SFLOAT,
                                   VK_FORMAT_R16G16B16A16_SFLOAT};
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                                      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

    for (VkFormat f : candidates)
    {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical, f, &props);
        if ((props.optimalTilingFeatures & need) == need)
            return f;
    }
    return VK_FORMAT_UNDEFINED;
}

VkSampleCountFlagBits DensityTarget::pickSamples(VkPhysicalDevice physical, VkFormat format,
                                                 VkSampleCountFlagBits wanted)
{
    if (format == VK_FORMAT_UNDEFINED || wanted == VK_SAMPLE_COUNT_1_BIT)
        return VK_SAMPLE_COUNT_1_BIT;

    VkImageFormatProperties props{};
    if (vkGetPhysicalDeviceImageFormatProperties(
            physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, 0,
            &props) != VK_SUCCESS)
        return VK_SAMPLE_COUNT_1_BIT;

    const VkSampleCountFlagBits ladder[] = {VK_SAMPLE_COUNT_16_BIT, VK_SAMPLE_COUNT_8_BIT,
                                            VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT};
    for (VkSampleCountFlagBits bit : ladder)
        if (bit <= wanted && (props.sampleCounts & bit))
            return bit;
    return VK_SAMPLE_COUNT_1_BIT;
}

bool DensityTarget::init(VkContext &ctx, VkFormat format, VkSampleCountFlagBits samples)
{
    format_ = format;
    samples_ = samples;
    return createRenderPass(ctx.device()) &&
           createDescriptors(ctx.device()) &&
           createPipeline(ctx) &&
           createAttachment(ctx);
}

bool DensityTarget::createRenderPass(VkDevice device)
{
    const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;

    VkAttachmentDescription attachments[2]{};

    VkAttachmentDescription &accum = attachments[0];
    accum.format = format_;
    accum.samples = samples_;
    accum.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    accum.storeOp = multisampled ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                 : VK_ATTACHMENT_STORE_OP_STORE;
    accum.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    accum.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    accum.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    // Ends up ready to sample, so the tonemap pass needs no explicit barrier. When
    // multisampled it is the RESOLVE that gets sampled, and this one is discarded.
    accum.finalLayout = multisampled ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                     : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentDescription &resolve = attachments[1];
    resolve.format = format_;
    resolve.samples = VK_SAMPLE_COUNT_1_BIT;
    resolve.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    resolve.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    resolve.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    resolve.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    resolve.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    resolve.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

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
    // Averaging the samples of a linear quantity IS coverage weighting -- see the
    // note on pickSamples in the header.
    subpass.pResolveAttachments = multisampled ? &resolveRef : nullptr;

    // Two dependencies: the first orders this pass after the previous frame's
    // sampling of the same image, the second makes the writes visible to the
    // fragment shader that samples it later this frame.
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = multisampled ? 2u : 1u;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = deps;

    if (vkCreateRenderPass(device, &info, nullptr, &renderPass_) != VK_SUCCESS)
    {
        std::fprintf(stderr, "vulkan: density render pass creation failed\n");
        return false;
    }
    return true;
}

bool DensityTarget::createDescriptors(VkDevice device)
{
    VkDescriptorSetLayoutBinding binding{};
    binding.binding = 0;
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout_) != VK_SUCCESS)
        return false;

    VkDescriptorPoolSize size{};
    size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    size.descriptorCount = 1;

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &size;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool_) != VK_SUCCESS)
        return false;

    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = pool_;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &setLayout_;
    if (vkAllocateDescriptorSets(device, &alloc, &set_) != VK_SUCCESS)
        return false;

    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    // Nearest, not linear: the tonemap samples the density texture at exactly 1:1
    // with the framebuffer, so filtering would only blur what the accumulation pass
    // carefully computed per pixel.
    sampler.magFilter = VK_FILTER_NEAREST;
    sampler.minFilter = VK_FILTER_NEAREST;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    return vkCreateSampler(device, &sampler, nullptr, &sampler_) == VK_SUCCESS;
}

bool DensityTarget::createPipeline(VkContext &ctx)
{
    VkDevice device = ctx.device();

    // One float: the paper tint. The density buffer itself carries no colour, so this
    // is the only thing the resolve needs beyond the texture it samples.
    VkPushConstantRange range{};
    range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    range.offset = 0;
    range.size = sizeof(float);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &setLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout_) != VK_SUCCESS)
        return false;

    VkShaderModule vert = createModule(device, kTonemapVertSpv, sizeof(kTonemapVertSpv));
    VkShaderModule frag = createModule(device, kTonemapFragSpv, sizeof(kTonemapFragSpv));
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

    // No vertex input at all -- the fullscreen triangle comes from gl_VertexIndex.
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{};
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    // The SWAPCHAIN pass's count, not this target's: the tonemap triangle is recorded
    // into the swapchain pass, and a pipeline whose sample count disagrees with the
    // pass it is used in is invalid. The two are set independently, so they can
    // legitimately differ.
    multisample.rasterizationSamples = ctx.sampleCount();

    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_FALSE; // this pass replaces, it does not composite
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                           VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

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
    info.pColorBlendState = &colorBlend;
    info.pDynamicState = &dynamic;
    info.layout = pipelineLayout_;
    info.renderPass = ctx.renderPass(); // draws into the swapchain
    info.subpass = 0;

    const VkResult r =
        vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_);

    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);

    if (r != VK_SUCCESS)
    {
        std::fprintf(stderr, "vulkan: tonemap pipeline creation failed (%d)\n", (int)r);
        return false;
    }
    return true;
}

bool DensityTarget::createAttachment(VkContext &ctx)
{
    VkDevice device = ctx.device();
    extent_ = ctx.extent();
    if (extent_.width == 0 || extent_.height == 0)
        return true; // minimised; nothing to build yet

    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format_;
    image.extent = {extent_.width, extent_.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &image, nullptr, &image_) != VK_SUCCESS)
        return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device, image_, &req);

    const uint32_t type = findMemoryType(ctx.physicalDevice(), req.memoryTypeBits,
                                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX)
        return false;

    VkMemoryAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    if (vkAllocateMemory(device, &alloc, nullptr, &memory_) != VK_SUCCESS)
        return false;
    vkBindImageMemory(device, image_, memory_, 0);

    VkImageViewCreateInfo viewInfo{};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.image = image_;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format_;
    viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    viewInfo.subresourceRange.levelCount = 1;
    viewInfo.subresourceRange.layerCount = 1;
    if (vkCreateImageView(device, &viewInfo, nullptr, &view_) != VK_SUCCESS)
        return false;

    // The multisampled twin the lines are drawn into. Transient: its samples never
    // leave the pass, only their average does.
    if (samples_ != VK_SAMPLE_COUNT_1_BIT)
    {
        VkImageCreateInfo msaa = image;
        msaa.samples = samples_;
        msaa.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        if (vkCreateImage(device, &msaa, nullptr, &msaaImage_) != VK_SUCCESS)
            return false;

        VkMemoryRequirements msaaReq{};
        vkGetImageMemoryRequirements(device, msaaImage_, &msaaReq);

        uint32_t msaaType = findMemoryType(ctx.physicalDevice(), msaaReq.memoryTypeBits,
                                           VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
        if (msaaType == UINT32_MAX)
            msaaType = findMemoryType(ctx.physicalDevice(), msaaReq.memoryTypeBits,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (msaaType == UINT32_MAX)
            return false;

        VkMemoryAllocateInfo msaaAlloc{};
        msaaAlloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        msaaAlloc.allocationSize = msaaReq.size;
        msaaAlloc.memoryTypeIndex = msaaType;
        if (vkAllocateMemory(device, &msaaAlloc, nullptr, &msaaMemory_) != VK_SUCCESS)
            return false;
        vkBindImageMemory(device, msaaImage_, msaaMemory_, 0);

        VkImageViewCreateInfo msaaView = viewInfo;
        msaaView.image = msaaImage_;
        if (vkCreateImageView(device, &msaaView, nullptr, &msaaView_) != VK_SUCCESS)
            return false;
    }

    // Draw target first, resolve target second -- matching the render pass.
    const VkImageView attachments[2] = {msaaView_ != VK_NULL_HANDLE ? msaaView_ : view_, view_};

    VkFramebufferCreateInfo fb{};
    fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fb.renderPass = renderPass_;
    fb.attachmentCount = msaaView_ != VK_NULL_HANDLE ? 2u : 1u;
    fb.pAttachments = attachments;
    fb.width = extent_.width;
    fb.height = extent_.height;
    fb.layers = 1;
    if (vkCreateFramebuffer(device, &fb, nullptr, &framebuffer_) != VK_SUCCESS)
        return false;

    VkDescriptorImageInfo imageInfo{};
    imageInfo.sampler = sampler_;
    imageInfo.imageView = view_;
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set_;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    return true;
}

void DensityTarget::destroyAttachment(VkDevice device)
{
    if (framebuffer_ != VK_NULL_HANDLE)
        vkDestroyFramebuffer(device, framebuffer_, nullptr);
    if (view_ != VK_NULL_HANDLE)
        vkDestroyImageView(device, view_, nullptr);
    if (image_ != VK_NULL_HANDLE)
        vkDestroyImage(device, image_, nullptr);
    if (memory_ != VK_NULL_HANDLE)
        vkFreeMemory(device, memory_, nullptr);
    if (msaaView_ != VK_NULL_HANDLE)
        vkDestroyImageView(device, msaaView_, nullptr);
    if (msaaImage_ != VK_NULL_HANDLE)
        vkDestroyImage(device, msaaImage_, nullptr);
    if (msaaMemory_ != VK_NULL_HANDLE)
        vkFreeMemory(device, msaaMemory_, nullptr);
    framebuffer_ = VK_NULL_HANDLE;
    view_ = VK_NULL_HANDLE;
    image_ = VK_NULL_HANDLE;
    memory_ = VK_NULL_HANDLE;
    msaaView_ = VK_NULL_HANDLE;
    msaaImage_ = VK_NULL_HANDLE;
    msaaMemory_ = VK_NULL_HANDLE;
}

bool DensityTarget::resize(VkContext &ctx)
{
    destroyAttachment(ctx.device());
    return createAttachment(ctx);
}

void DensityTarget::beginPass(VkCommandBuffer cmd, VkExtent2D extent)
{
    VkClearValue clear[2]{};
    clear[0].color = {{0.0f, 0.0f, 0.0f, 0.0f}}; // zero density is clear paper
    clear[1].color = {{0.0f, 0.0f, 0.0f, 0.0f}};

    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = renderPass_;
    pass.framebuffer = framebuffer_;
    pass.renderArea.extent = extent;
    pass.clearValueCount = msaaView_ != VK_NULL_HANDLE ? 2u : 1u;
    pass.pClearValues = clear;
    vkCmdBeginRenderPass(cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport{};
    viewport.width = (float)extent.width;
    viewport.height = (float)extent.height;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.extent = extent;
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void DensityTarget::endPass(VkCommandBuffer cmd) { vkCmdEndRenderPass(cmd); }

void DensityTarget::drawTonemap(VkCommandBuffer cmd, float tint)
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 1, &set_,
                            0, nullptr);
    vkCmdPushConstants(cmd, pipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(tint),
                       &tint);
    vkCmdDraw(cmd, 3, 1, 0, 0); // one oversized triangle covers the screen
}

void DensityTarget::shutdown(VkDevice device)
{
    destroyAttachment(device);

    if (sampler_ != VK_NULL_HANDLE)
        vkDestroySampler(device, sampler_, nullptr);
    if (pipeline_ != VK_NULL_HANDLE)
        vkDestroyPipeline(device, pipeline_, nullptr);
    if (pipelineLayout_ != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, pipelineLayout_, nullptr);
    if (pool_ != VK_NULL_HANDLE)
        vkDestroyDescriptorPool(device, pool_, nullptr);
    if (setLayout_ != VK_NULL_HANDLE)
        vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    if (renderPass_ != VK_NULL_HANDLE)
        vkDestroyRenderPass(device, renderPass_, nullptr);

    sampler_ = VK_NULL_HANDLE;
    pipeline_ = VK_NULL_HANDLE;
    pipelineLayout_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
    renderPass_ = VK_NULL_HANDLE;
}
