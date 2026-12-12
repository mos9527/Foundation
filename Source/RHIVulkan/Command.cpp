using namespace Foundation::RHI;

VulkanCommandPool::VulkanCommandPool(const VulkanDevice& device, PoolDesc const& desc, Allocator* allocator) :
    RHICommandPool(device, desc), mAllocator(allocator), mDevice(device), mStorage(allocator)
{
    // Create the command pool
    vk::CommandPoolCreateFlagBits flag{};
    switch (desc.type)
    {
    case RHICommandPoolType::Transient:
        flag = vk::CommandPoolCreateFlagBits::eTransient;
        break;
    default:
    case RHICommandPoolType::Persistent:
        flag = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
        break;
    }
    vk::CommandPoolCreateInfo pool_info{
        .flags = flag,
        .queueFamilyIndex = static_cast<VulkanDeviceQueue*>(desc.queue)->GetVkQueueFamily(),
    };
    mCommandPool = VkExpect(device.GetVkDevice().createCommandPool(pool_info, device.GetVkAllocationCallbacks()));
    CHECK(*mCommandPool && "failed to create Vulkan command pool");
}

void VulkanCommandPool::DebugSetObjectName(const char* name)
{
    VkCommandPool handle = *mCommandPool;
    mDevice.GetVkDevice().setDebugUtilsObjectNameEXT({.objectType = vk::ObjectType::eCommandPool,
                                                      .objectHandle = reinterpret_cast<uint64_t>(handle),
                                                      .pObjectName = name});
}

RHICommandPoolScopedHandle<RHICommandList> VulkanCommandPool::CreateCommandList()
{
    return {this, mStorage.CreateObject<VulkanCommandList>(*this)};
}

RHICommandList* VulkanCommandPool::GetCommandList(Handle handle) const
{
    return mStorage.GetObjectPtr<RHICommandList>(handle);
}

void VulkanCommandPool::DestroyCommandList(Handle handle) { mStorage.DestroyObject(handle); }

void VulkanCommandPool::ResetAllCommandLists(bool freeResources)
{
    mCommandPool.reset(freeResources ? vk::CommandPoolResetFlagBits::eReleaseResources : vk::CommandPoolResetFlags{});
}

VulkanCommandList::VulkanCommandList(const VulkanCommandPool& commandPool) :
    RHICommandList(commandPool), mCommandPool(commandPool)
{
    vk::CommandBufferAllocateInfo alloc_info{
        .commandPool = *mCommandPool.GetVkCommandPool(),
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = 1,
    };
    auto const& device = mCommandPool.GetDevice().GetVkDevice();
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    VkExpect(device.getDispatcher()->vkAllocateCommandBuffers(
        static_cast<VkDevice>(*device),
        reinterpret_cast<const VkCommandBufferAllocateInfo*>(&alloc_info), &buffer));
    mCommandBuffer = vk::raii::CommandBuffer(device, buffer, *mCommandPool.GetVkCommandPool());
    CHECK(*mCommandBuffer && "failed to allocate Vulkan command buffer");
}

RHICommandList& VulkanCommandList::Begin(Allocator* scratchAllocator)
{
    bool isTransient = mCommandPool.mDesc.type == RHICommandPoolType::Transient;
    vk::CommandBufferBeginInfo beginInfo{.flags = isTransient
        ? vk::CommandBufferUsageFlagBits::eOneTimeSubmit
        : vk::CommandBufferUsageFlags{}};
    mCommandBuffer.begin(beginInfo);
    mAllocator = scratchAllocator ? scratchAllocator : mCommandPool.GetDevice().GetAllocator();
    mInTransition = false;
    mLastPSO = nullptr;
    return *this;
}

RHICommandList& VulkanCommandList::BeginTransition()
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(!mInTransition && "Transition already begun.");
    mBarriers = ConstructUnique<Barriers>(mAllocator, mAllocator);
    mInTransition = true;
    return *this;
}

#include "Resource.hpp"

void VulkanCommandList::AliasMemory(RHIPipelineStage src, RHIPipelineStage dst)
{
    CHECK(!mInTransition && dst);
    // A barrier on the incoming image alone cannot make writes to another VkImage available.
    // An empty local source scope joins cross-queue waits, including transitive dependencies.
    vk::MemoryBarrier2 barrier{
        .srcStageMask = src ? vkPipelineStageFlags2FromRHIPipelineStage(src)
                            : vk::PipelineStageFlags2(vk::PipelineStageFlagBits2::eAllCommands),
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vkPipelineStageFlags2FromRHIPipelineStage(dst),
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite};
    mCommandBuffer.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
}

RHICommandList& VulkanCommandList::SetBufferTransition(RHIBuffer* image, TransitionDesc const& desc)
{
    CHECK(mInTransition && mBarriers && "Invalid barrier states.");
    auto* res = static_cast<VulkanBuffer*>(image);
    if (image->mDesc.deviceAddressTable)
    {
        CHECK_MSG(image->mDesc.resource.shared, "Device address tables require shared backing buffers");
        mBarriers->memory.push_back(
            vk::MemoryBarrier2{.srcStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.srcStage),
                               .srcAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.srcAccess),
                               .dstStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.dstStage),
                               .dstAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.dstAccess)});
        return *this;
    }
    mBarriers->buffer.push_back(
        vk::BufferMemoryBarrier2{.srcStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.srcStage),
                                 .srcAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.srcAccess),
                                 .dstStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.dstStage),
                                 .dstAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.dstAccess),
                                 .srcQueueFamilyIndex = desc.srcQueueIndex,
                                 .dstQueueFamilyIndex = desc.dstQueueIndex,
                                 .buffer = *res->GetVkBuffer(),
                                 .offset = desc.srcBufferOffset,
                                 .size = desc.srcBufferSize == kFullSize ? VK_WHOLE_SIZE : desc.srcBufferSize});
    return *this;
}

RHICommandList& VulkanCommandList::SetImageTransition(RHITexture* image, TransitionDesc const& desc)
{
    CHECK(mInTransition && mBarriers && "Invalid barrier states.");
    CHECK_MSG(desc.srcImgRange.layer.aspect.value, "Aspect flag on transition subresource is NULL!!");
    auto* res = static_cast<VulkanTexture*>(image);
    mBarriers->image.push_back(vk::ImageMemoryBarrier2{
        .srcStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.srcStage),
        .srcAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.srcAccess),
        .dstStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.dstStage),
        .dstAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.dstAccess),
        .oldLayout = vkImageLayoutFromRHITextureLayout(desc.srcImgLayout),
        .newLayout = vkImageLayoutFromRHITextureLayout(desc.dstImgLayout),
        .srcQueueFamilyIndex = desc.srcQueueIndex,
        .dstQueueFamilyIndex = desc.dstQueueIndex,
        .image = *res->GetVkImage(),
        .subresourceRange = {.aspectMask = vkImageAspectFlagFromRHITextureAspect(desc.srcImgRange.layer.aspect),
                             .baseMipLevel = desc.srcImgRange.layer.mipLevel,
                             .levelCount = desc.srcImgRange.mipCount,
                             .baseArrayLayer = desc.srcImgRange.layer.baseArrayLayer,
                             .layerCount = desc.srcImgRange.layer.layerCount}});
    return *this;
}

RHICommandList& VulkanCommandList::SetAccelerationStructureTransition(RHIAccelerationStructure* as,
                                                                      TransitionDesc const& desc)
{
    CHECK(mInTransition && mBarriers && "Invalid barrier states.");
    auto* res = static_cast<VulkanAccelerationStructure*>(as);
    mBarriers->buffer.push_back(
        vk::BufferMemoryBarrier2{.srcStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.srcStage),
                                 .srcAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.srcAccess),
                                 .dstStageMask = vkPipelineStageFlags2FromRHIPipelineStage(desc.dstStage),
                                 .dstAccessMask = vkAccessFlagsFromRHIResourceAccess(desc.dstAccess),
                                 .srcQueueFamilyIndex = desc.srcQueueIndex,
                                 .dstQueueFamilyIndex = desc.dstQueueIndex,
                                 .buffer = *res->GetVkBuffer(),
                                 .offset = 0,
                                 .size = VK_WHOLE_SIZE});
    return *this;
}

RHICommandList& VulkanCommandList::EndTransition()
{
    CHECK(mInTransition && mBarriers && "Invalid barrier states.");
    if (mBarriers->image.empty() && mBarriers->buffer.empty() && mBarriers->memory.empty())
    {
        mBarriers.reset();
        mInTransition = false;
        return *this; // No transitions to apply
    }
    vk::DependencyInfo dependency_info{
        .memoryBarrierCount = static_cast<uint32_t>(mBarriers->memory.size()),
        .pMemoryBarriers = mBarriers->memory.data(),
        .bufferMemoryBarrierCount = static_cast<uint32_t>(mBarriers->buffer.size()),
        .pBufferMemoryBarriers = mBarriers->buffer.data(),
        .imageMemoryBarrierCount = static_cast<uint32_t>(mBarriers->image.size()),
        .pImageMemoryBarriers = mBarriers->image.data(),
    };
    mCommandBuffer.pipelineBarrier2(dependency_info);
    mBarriers.reset();
    mInTransition = false;
    return *this;
}

#include "PipelineState.hpp"

RHICommandList& VulkanCommandList::SetPipeline(PipelineDesc const& desc)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(desc.pipeline && "Pipeline is invalid.");
    mCommandBuffer.bindPipeline(vkPipelineBindPointFromRHIDevicePipelineType(desc.type),
                                *static_cast<VulkanPipelineState*>(desc.pipeline)->GetVkPipeline());
    mLastPSO = desc.pipeline;
    return *this;
}

RHICommandList& VulkanCommandList::SetViewport(float x, float y, float width, float height, float depth_min,
                                               float depth_max, bool flipY)
{
    CHECK(mAllocator && "Invalid command list states.");
    if (flipY)
    {
        y = height - y;
        height = -height;
    }
    vk::Viewport viewport{x, y, width, height, depth_min, depth_max};
    mCommandBuffer.setViewport(0, viewport);
    return *this;
}

RHICommandList& VulkanCommandList::SetScissor(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    CHECK(mAllocator && "Invalid command list states.");
    vk::Rect2D scissor{{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {width, height}};
    mCommandBuffer.setScissor(0, scissor);
    return *this;
}

RHICommandList& VulkanCommandList::Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                                        uint32_t first_instance)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.draw(vertex_count, instance_count, first_vertex, first_instance);
    return *this;
}

RHICommandList& VulkanCommandList::DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                                               int32_t vertex_offset, uint32_t first_instance)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawIndexed(index_count, instance_count, first_index, vertex_offset, first_instance);
    return *this;
}

RHICommandList& VulkanCommandList::DrawIndirectCount(RHIBuffer* buffer, size_t offset, RHIBuffer* count_buffer,
                                                     size_t count_offset, uint32_t max_draw_count, uint32_t stride)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawIndirectCount(static_cast<VulkanBuffer*>(buffer)->GetVkBuffer(), offset,
                                     static_cast<VulkanBuffer*>(count_buffer)->GetVkBuffer(), count_offset,
                                     max_draw_count, stride);
    return *this;
}

RHICommandList& VulkanCommandList::DrawIndexedIndirectCount(RHIBuffer* buffer, size_t offset, RHIBuffer* count_buffer,
                                                            size_t count_offset, uint32_t max_draw_count,
                                                            uint32_t stride)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawIndexedIndirectCount(static_cast<VulkanBuffer*>(buffer)->GetVkBuffer(), offset,
                                            static_cast<VulkanBuffer*>(count_buffer)->GetVkBuffer(), count_offset,
                                            max_draw_count, stride);
    return *this;
}

RHICommandList& VulkanCommandList::DrawMeshTasks(uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawMeshTasksEXT(group_count_x, group_count_y, group_count_z);
    return *this;
}

RHICommandList& VulkanCommandList::DrawMeshTasksIndirect(RHIBuffer* cmd_buffer, size_t cmd_offset, size_t draw_count,
                                                         size_t stride)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawMeshTasksIndirectEXT(static_cast<VulkanBuffer*>(cmd_buffer)->GetVkBuffer(), cmd_offset,
                                            draw_count, stride);
    return *this;
}

RHICommandList& VulkanCommandList::DrawMeshTasksIndirectCount(RHIBuffer* cmd_buffer, size_t cmd_offset,
                                                              RHIBuffer* count_buffer, size_t count_offset,
                                                              uint32_t max_draw_count, uint32_t cmd_stride)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.drawMeshTasksIndirectCountEXT(static_cast<VulkanBuffer*>(cmd_buffer)->GetVkBuffer(), cmd_offset,
                                                 static_cast<VulkanBuffer*>(count_buffer)->GetVkBuffer(), count_offset,
                                                 max_draw_count, cmd_stride);
    return *this;
}

RHICommandList& VulkanCommandList::PushConstant(RHIPipelineState* pipeline, RHIShaderStage stage, uint32_t offset,
                                                Span<const char> data)
{
    CHECK(mAllocator && "Invalid command list states.");
    vkCmdPushConstants(*mCommandBuffer, *static_cast<VulkanPipelineState*>(pipeline)->GetVkPipelineLayout(),
                       static_cast<VkShaderStageFlags>(vkShaderStageFlagsFromRHIShaderStage(stage)), offset,
                       data.size(), data.data());
    return *this;
}

RHICommandList& VulkanCommandList::UpdateBuffer(RHIBuffer* buffer, size_t offset, Span<const char> data)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vulkan_buffer = static_cast<VulkanBuffer*>(buffer);
    mCommandBuffer.updateBuffer<const char>(vulkan_buffer->GetVkBuffer(), offset, data);
    return *this;
}

RHICommandList& VulkanCommandList::FillBuffer(RHIBuffer* buffer, uint32_t value, size_t offset, size_t size)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vulkan_buffer = static_cast<VulkanBuffer*>(buffer);
    mCommandBuffer.fillBuffer(*vulkan_buffer->GetVkBuffer(), offset, size == kFullSize ? VK_WHOLE_SIZE : size, value);
    return *this;
}

RHICommandList& VulkanCommandList::CopyBuffer(RHIBuffer* src_buffer, RHIBuffer* dst_buffer,
                                              Span<const CopyBufferRegion> regions)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(src_buffer && dst_buffer && "Source and destination buffers must be valid.");

    auto* src_vulkan_buffer = static_cast<VulkanBuffer*>(src_buffer);
    auto* dst_vulkan_buffer = static_cast<VulkanBuffer*>(dst_buffer);

    Vector<vk::BufferCopy> vk_regions(mAllocator);
    for (auto const& region : regions)
    {
        size_t size = region.size;
        if (size == kFullSize)
        {
            size = std::min(src_vulkan_buffer->mDesc.size - region.srcOffset,
                            dst_vulkan_buffer->mDesc.size - region.dstOffset);
        }
        vk_regions.push_back(vk::BufferCopy{.srcOffset = static_cast<vk::DeviceSize>(region.srcOffset),
                                            .dstOffset = static_cast<vk::DeviceSize>(region.dstOffset),
                                            .size = size});
    }
    mCommandBuffer.copyBuffer(*src_vulkan_buffer->GetVkBuffer(), *dst_vulkan_buffer->GetVkBuffer(), vk_regions);
    return *this;
}

RHICommandList& VulkanCommandList::CopyImage(RHITexture* src_image, RHITextureLayout src_layout, RHITexture* dst_image,
                                             RHITextureLayout dst_layout, Span<const CopyImageRegion> regions)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(src_image && dst_image && "Source and destination images must be valid.");

    auto* src_vulkan_image = static_cast<VulkanTexture*>(src_image);
    auto* dst_vulkan_image = static_cast<VulkanTexture*>(dst_image);

    Vector<vk::ImageCopy> vk_regions(mAllocator);
    vk_regions.reserve(regions.size());
    for (auto const& region : regions)
    {
        vk_regions.push_back(vk::ImageCopy{
            .srcSubresource = {.aspectMask = vkImageAspectFlagFromRHITextureAspect(region.srcLayer.aspect),
                               .mipLevel = region.srcLayer.mipLevel,
                               .baseArrayLayer = region.srcLayer.baseArrayLayer,
                               .layerCount = region.srcLayer.layerCount},
            .srcOffset = {region.srcOffset.x, region.srcOffset.y, region.srcOffset.z},
            .dstSubresource = {.aspectMask = vkImageAspectFlagFromRHITextureAspect(region.dstLayer.aspect),
                               .mipLevel = region.dstLayer.mipLevel,
                               .baseArrayLayer = region.dstLayer.baseArrayLayer,
                               .layerCount = region.dstLayer.layerCount},
            .dstOffset = {region.dstOffset.x, region.dstOffset.y, region.dstOffset.z},
            .extent = {region.extent.x, region.extent.y, region.extent.z}});
    }

    mCommandBuffer.copyImage(*src_vulkan_image->GetVkImage(), vkImageLayoutFromRHITextureLayout(src_layout),
                             *dst_vulkan_image->GetVkImage(), vkImageLayoutFromRHITextureLayout(dst_layout),
                             vk_regions);

    return *this;
}

RHICommandList& VulkanCommandList::ClearColorImage(RHITexture* image, RHITextureLayout layout, RHIClearColor color,
                                                   RHITextureSubresourceRange range)
{
    vk::ClearColorValue value{Array<float, 4>{color.x, color.y, color.z, color.w}};
    if (image->mDesc.format == RHIResourceFormat::R32Uint || image->mDesc.format == RHIResourceFormat::R16Uint)
        value = vk::ClearColorValue{.uint32 = Array<uint32_t, 4>{static_cast<uint32_t>(color.x), 0u, 0u, 0u}};
    vk::ImageSubresourceRange subresources{.aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = range.layer.mipLevel, .levelCount = range.mipCount,
        .baseArrayLayer = range.layer.baseArrayLayer, .layerCount = range.layer.layerCount};
    mCommandBuffer.clearColorImage(*static_cast<VulkanTexture*>(image)->GetVkImage(),
                                   vkImageLayoutFromRHITextureLayout(layout), value, subresources);
    return *this;
}

RHICommandList& VulkanCommandList::CopyBufferToImage(RHIBuffer* src_buffer, RHITexture* dst_image,
                                                     RHITextureLayout dst_layout, Span<const CopyImageRegion> regions)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(src_buffer && dst_image && "Source buffer and destination image must be valid.");

    auto* src_vulkan_buffer = static_cast<VulkanBuffer*>(src_buffer);
    auto* dst_vulkan_image = static_cast<VulkanTexture*>(dst_image);

    Vector<vk::BufferImageCopy> vk_regions(mAllocator);
    vk_regions.reserve(regions.size());
    for (auto const& region : regions)
    {
        vk_regions.push_back(vk::BufferImageCopy{
            .bufferOffset = region.srcBufferOffset,
            .bufferRowLength = 0, // Tightly packed
            .bufferImageHeight = 0, // Tightly packed
            .imageSubresource = {.aspectMask = vkImageAspectFlagFromRHITextureAspect(region.dstLayer.aspect),
                                 .mipLevel = region.dstLayer.mipLevel,
                                 .baseArrayLayer = region.dstLayer.baseArrayLayer,
                                 .layerCount = region.dstLayer.layerCount},
            .imageOffset = {region.dstOffset.x, region.dstOffset.y, region.dstOffset.z},
            .imageExtent = {region.extent.x, region.extent.y, region.extent.z}});
    }

    mCommandBuffer.copyBufferToImage(*src_vulkan_buffer->GetVkBuffer(), *dst_vulkan_image->GetVkImage(),
                                     vkImageLayoutFromRHITextureLayout(dst_layout), vk_regions);

    return *this;
}

RHICommandList& VulkanCommandList::CopyImageToBuffer(RHITexture* src_image, RHITextureLayout src_layout,
                                                     RHIBuffer* dst_buffer, Span<const CopyImageRegion> regions)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(src_image && dst_buffer && "Source image and destination buffer must be valid.");

    auto* src_vulkan_image = static_cast<VulkanTexture*>(src_image);
    auto* dst_vulkan_buffer = static_cast<VulkanBuffer*>(dst_buffer);

    Vector<vk::BufferImageCopy> vk_regions(mAllocator);
    vk_regions.reserve(regions.size());
    for (auto const& region : regions)
    {
        vk_regions.push_back(vk::BufferImageCopy{
            .bufferOffset = region.dstBufferOffset,
            .bufferRowLength = 0, // Tightly packed
            .bufferImageHeight = 0, // Tightly packed
            .imageSubresource = {.aspectMask = vkImageAspectFlagFromRHITextureAspect(region.srcLayer.aspect),
                                 .mipLevel = region.srcLayer.mipLevel,
                                 .baseArrayLayer = region.srcLayer.baseArrayLayer,
                                 .layerCount = region.srcLayer.layerCount},
            .imageOffset = {region.srcOffset.x, region.srcOffset.y, region.srcOffset.z},
            .imageExtent = {region.extent.x, region.extent.y, region.extent.z}});
    }

    mCommandBuffer.copyImageToBuffer(*src_vulkan_image->GetVkImage(),
                                     vkImageLayoutFromRHITextureLayout(src_layout),
                                     *dst_vulkan_buffer->GetVkBuffer(), vk_regions);

    return *this;
}

RHICommandList& VulkanCommandList::CopyAccelerationStructure(RHIAccelerationStructure* src,
                                                             RHIAccelerationStructure* dst, bool compact)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(src && dst && "Source and destination AS must be valid.");
    auto* vkSrc = static_cast<VulkanAccelerationStructure*>(src);
    auto* vkDst = static_cast<VulkanAccelerationStructure*>(dst);
    mCommandBuffer.copyAccelerationStructureKHR({.src = vkSrc->GetVkAccelerationStructure(),
                                                 .dst = vkDst->GetVkAccelerationStructure(),
                                                 .mode = compact
                                                 ? vk::CopyAccelerationStructureModeKHR::eCompact
                                                 : vk::CopyAccelerationStructureModeKHR::eClone});
    return *this;
}

RHICommandList& VulkanCommandList::BeginGraphics(GraphicsDesc const& desc)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto vkRenderingAttachmentInfoFromAttachment =
        [](const GraphicsDesc::Attachment& attachment) -> vk::RenderingAttachmentInfo
    {
        vk::ClearValue clear_value{.color = vk::ClearColorValue{}};
        if (attachment.loadOp == RHIAttachmentLoadOp::Clear)
        {
            if (attachment.imageLayout == RHITextureLayout::DepthStencil)
                clear_value.depthStencil = vk::ClearDepthStencilValue{attachment.clearDepthStencil.first,
                                                                       attachment.clearDepthStencil.second};
            else
                clear_value.color = vk::ClearColorValue{Array<float, 4>{attachment.clearColor.x, attachment.clearColor.y,
                                                                    attachment.clearColor.z, attachment.clearColor.w}};
        }
        constexpr auto toLoadOp = [](RHIAttachmentLoadOp op) {
            switch (op) {
            case RHIAttachmentLoadOp::Clear:    return vk::AttachmentLoadOp::eClear;
            case RHIAttachmentLoadOp::DontCare: return vk::AttachmentLoadOp::eDontCare;
            default:                            return vk::AttachmentLoadOp::eLoad;
            }
        };
        constexpr auto toStoreOp = [](RHIAttachmentStoreOp op) {
            if (op == RHIAttachmentStoreOp::None)
                return vk::AttachmentStoreOp::eNone;
            return op == RHIAttachmentStoreOp::DontCare ? vk::AttachmentStoreOp::eDontCare
                                                        : vk::AttachmentStoreOp::eStore;
        };
        return vk::RenderingAttachmentInfo{
            .imageView = attachment.imageView
            ? static_cast<const VulkanTextureView*>(attachment.imageView)->GetVkImageView()
            : vk::ImageView{nullptr},
            .imageLayout = vkImageLayoutFromRHITextureLayout(attachment.imageLayout),
            .loadOp  = toLoadOp(attachment.loadOp),
            .storeOp = toStoreOp(attachment.storeOp),
            .clearValue = clear_value};
    };
    Vector<vk::RenderingAttachmentInfo> attachments(mAllocator);
    attachments.reserve(desc.colorAttachments.size());
    for (auto const& attachment : desc.colorAttachments)
    {
        attachments.push_back(vkRenderingAttachmentInfoFromAttachment(attachment));
    }
    vk::RenderingAttachmentInfo depth_attachment = vkRenderingAttachmentInfoFromAttachment(desc.depthAttachment);
    vk::RenderingAttachmentInfo stencil_attachment = vkRenderingAttachmentInfoFromAttachment(desc.stencilAttachment);
    vk::RenderingInfo renderingInfo{
        .renderArea = vk::Rect2D{{0, 0}, vk::Extent2D{desc.width, desc.height}},
        .layerCount = 1,
        .colorAttachmentCount = static_cast<uint32_t>(attachments.size()),
        .pColorAttachments = attachments.data(),
        .pDepthAttachment = desc.depthAttachment.IsValid() ? &depth_attachment : nullptr,
        .pStencilAttachment = desc.stencilAttachment.IsValid() ? &stencil_attachment : nullptr,
    };
    mCommandBuffer.beginRendering(renderingInfo);
    return *this;
}

RHICommandList& VulkanCommandList::BindVertexBuffer(uint32_t index, Span<RHIBuffer* const> buffers,
                                                    Span<const size_t> offsets)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(buffers.size() == offsets.size() && "Buffers and offsets must have the same size.");

    Vector<vk::Buffer> vk_buffers(mAllocator);
    Vector<vk::DeviceSize> vk_offsets(mAllocator);
    for (size_t i = 0; i < buffers.size(); ++i)
    {
        auto* buffer = static_cast<VulkanBuffer*>(buffers[i]);
        vk_buffers.push_back(*buffer->GetVkBuffer());
        vk_offsets.push_back(static_cast<vk::DeviceSize>(offsets[i]));
    }
    mCommandBuffer.bindVertexBuffers(index, vk_buffers, vk_offsets);
    return *this;
}

RHICommandList& VulkanCommandList::BindIndexBuffer(RHIBuffer* buffer, size_t offset, RHIResourceFormat format)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(buffer && "Buffer must be valid.");
    vk::IndexType type;
    switch (format)
    {
    case RHIResourceFormat::R32Uint:
        type = vk::IndexType::eUint32;
        break;
    case RHIResourceFormat::R16Uint:
        type = vk::IndexType::eUint16;
        break;
    default:
        CHECK_MSG(false, "unsupported index format");
        type = vk::IndexType::eUint32;
        break;
    }
    auto* vulkan_buffer = static_cast<VulkanBuffer*>(buffer);
    mCommandBuffer.bindIndexBuffer(*vulkan_buffer->GetVkBuffer(), offset, type);
    return *this;
}

#include "Descriptor.hpp"

RHICommandList& VulkanCommandList::BindDescriptorSet(RHIDevicePipelineType bindpoint, RHIPipelineState* pipeline,
                                                     Span<RHIDeviceDescriptorSet* const> sets, size_t first,
                                                     Span<const uint32_t> dynamicOffsets)
{
    CHECK(mAllocator && "Invalid command list states.");
    Vector<vk::DescriptorSet> vk_sets(mAllocator);
    for (auto* set : sets)
    {
        CHECK(set && "Descriptor set must be valid.");
        auto* vulkan_set = static_cast<VulkanDeviceDescriptorSet*>(set);
        vk_sets.push_back(*(vulkan_set->GetVkDescriptorSet()));
    }
    mCommandBuffer.bindDescriptorSets(vkPipelineBindPointFromRHIDevicePipelineType(bindpoint),
                                      static_cast<VulkanPipelineState*>(pipeline)->GetVkPipelineLayout(),
                                      static_cast<uint32_t>(first), vk_sets, dynamicOffsets);
    return *this;
}

RHICommandList& VulkanCommandList::EndGraphics()
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.endRendering();
    return *this;
}

RHICommandList& VulkanCommandList::Dispatch(uint32_t group_count_x, uint32_t group_count_y, uint32_t group_count_z)
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.dispatch(group_count_x, group_count_y, group_count_z);
    return *this;
}

RHICommandList& VulkanCommandList::DispatchIndirect(RHIBuffer* cmd_buffer, size_t cmd_offset)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vulkan_buffer = static_cast<VulkanBuffer*>(cmd_buffer);
    mCommandBuffer.dispatchIndirect(vulkan_buffer->GetVkBuffer(), cmd_offset);
    return *this;
}

RHICommandList& VulkanCommandList::BuildAccelerationStructure(Span<const RHIAccelerationStructureBuildDesc> descs)
{
    CHECK(mAllocator && "Invalid command list states.");
    Vector<vk::AccelerationStructureBuildGeometryInfoKHR> infos(mAllocator);
    Vector<Vector<vk::AccelerationStructureBuildRangeInfoKHR>> ranges(mAllocator);
    Vector<Vector<vk::AccelerationStructureGeometryKHR>> geos(mAllocator);
    Vector<Vector<uint32_t>> primitiveCounts(mAllocator);
    for (auto const& desc : descs)
    {
        auto& geoBuf = geos.emplace_back(mAllocator);
        auto& primBuf = primitiveCounts.emplace_back(mAllocator);
        auto& rangeBuf = ranges.emplace_back(mAllocator);
        infos.emplace_back(vkAccelerationBuildGeoInfoFromRHI(desc, geoBuf, primBuf));
        CHECK(desc.ranges.size() == desc.geometries.size());
        for (auto const& range : desc.ranges)
            rangeBuf.push_back(vkAccelerationBuildRangeInfoFromRHI(range));
    }
    CHECK(infos.size() == geos.size() && infos.size() == ranges.size());
    Vector<vk::AccelerationStructureBuildRangeInfoKHR*> pRanges(mAllocator);
    for (auto& rangeBuf : ranges)
        pRanges.emplace_back(rangeBuf.data());
    mCommandBuffer.buildAccelerationStructuresKHR(infos, pRanges);
    return *this;
}

RHICommandList& VulkanCommandList::TraceRays(uint32_t width, uint32_t height, uint32_t depth)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vkPSO = static_cast<VulkanPipelineState*>(mLastPSO);
    auto& sbt = vkPSO->GetVkSBT();
    mCommandBuffer.traceRaysKHR(
        sbt.raygen, sbt.miss, sbt.hit, sbt.callable, width, height, depth
        );
    return *this;
}

RHICommandList& VulkanCommandList::WriteTimestamp(RHIDeviceQueryPool* pool, RHIPipelineStageBits stage,
                                                  uint32_t queryIndex)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vkPool = static_cast<VulkanDeviceQueryPool*>(pool);
    mCommandBuffer.writeTimestamp(vkFlagsToBits(vkPipelineStageFlagsFromRHIPipelineStage(stage)),
                                  *vkPool->GetVkQueryPool(), queryIndex);
    return *this;
}

RHICommandList& VulkanCommandList::WriteAccelerationStructureCompactedSize(Span<RHIAccelerationStructure* const> as,
                                                                           RHIDeviceQueryPool* pool, size_t queryIndex)
{
    CHECK(mAllocator && "Invalid command list states.");
    auto* vkPool = static_cast<VulkanDeviceQueryPool*>(pool);
    Vector<vk::AccelerationStructureKHR> vkAS(mAllocator);
    for (auto* accelerationStructure : as)
        vkAS.push_back(static_cast<VulkanAccelerationStructure*>(accelerationStructure)->GetVkAccelerationStructure());
    mCommandBuffer.writeAccelerationStructuresPropertiesKHR(vkAS, vk::QueryType::eAccelerationStructureCompactedSizeKHR,
                                                            *vkPool->GetVkQueryPool(),
                                                            static_cast<uint32_t>(queryIndex));
    return *this;
}

void VulkanCommandList::End()
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(!mInTransition && "Cannot end command list while a transition is open.");
    mCommandBuffer.end();
    mBarriers.reset();
    mAllocator = nullptr;
}

void VulkanCommandList::Reset()
{
    mBarriers.reset();
    mInTransition = false;
    mAllocator = nullptr;
    mCommandBuffer.reset();
}

RHICommandList& VulkanCommandList::DebugBegin(const char* message)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(message && "Debug message must not be null");
    mCommandBuffer.beginDebugUtilsLabelEXT({.pLabelName = message});
    return *this;
}

RHICommandList& VulkanCommandList::DebugInsertMarker(const char* message)
{
    CHECK(mAllocator && "Invalid command list states.");
    CHECK(message && "Debug message must not be null");
    mCommandBuffer.insertDebugUtilsLabelEXT({.pLabelName = message});
    return *this;
}

RHICommandList& VulkanCommandList::DebugEnd()
{
    CHECK(mAllocator && "Invalid command list states.");
    mCommandBuffer.endDebugUtilsLabelEXT();
    return *this;
}

void VulkanCommandList::DebugSetObjectName(const char* name)
{
    VkCommandBuffer handle = *mCommandBuffer;
    mCommandPool.GetDevice().GetVkDevice().setDebugUtilsObjectNameEXT(
    {.objectType = vk::ObjectType::eCommandBuffer,
     .objectHandle = reinterpret_cast<uint64_t>(handle),
     .pObjectName = name});
}
