using namespace Foundation;
using namespace Foundation::RHI;
static void WarnIfUnexpectedMemoryPlacement(VulkanDevice const& device, VmaAllocationInfo const& info,
                                            RHIResourceDesc const& desc, const char* resourceType,
                                            bool allowTransferInstead = false)
{
    auto memoryProperties = device.GetVkPhysicalDevice().getMemoryProperties();
    auto flags = memoryProperties.memoryTypes[info.memoryType].propertyFlags;

    bool matches = false;
    const char* requestedHeap = nullptr;
    switch (desc.heap)
    {
    case RHIDeviceHeapType::Local:
        matches = static_cast<bool>(flags & vk::MemoryPropertyFlagBits::eDeviceLocal);
        requestedHeap = "Local";
        break;
    case RHIDeviceHeapType::Upload:
        matches = allowTransferInstead || static_cast<bool>(flags & vk::MemoryPropertyFlagBits::eHostVisible);
        requestedHeap = "Upload";
        break;
    case RHIDeviceHeapType::Readback:
        matches = allowTransferInstead || static_cast<bool>(flags & vk::MemoryPropertyFlagBits::eHostVisible);
        requestedHeap = "Readback";
        break;
    }

    if (!matches)
        LOG(VulkanResource, LogWarn,
            "{} requested the {} heap, but VMA selected memory type {} with property flags 0x{:x}.",
            resourceType, requestedHeap, info.memoryType, static_cast<uint32_t>(flags));
}

VmaMemoryUsage vmaMemoryUsageFlagsFromResource(RHIResourceDesc const& desc)
{
    switch (desc.heap)
    {
    case RHIDeviceHeapType::Local:
        return VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    case RHIDeviceHeapType::Readback:
    case RHIDeviceHeapType::Upload:
    default:
        return VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    }
}
vk::BufferCreateInfo vkBufferCreateInfoFromRHIBufferDesc(RHIBufferDesc const& desc)
{
    return vk::BufferCreateInfo{.size = desc.size,
                                .usage = vkBufferUsageFromRHIBufferUsage(desc.usage),
                                .sharingMode =
                                    desc.resource.shared ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive};
}
vk::ImageCreateInfo vkImageCreateInfoFromRHITextureDesc(RHITextureDesc const& desc)
{
    vk::ImageType type{};
    using enum RHITextureDimension;
    switch (desc.dimension)
    {
    case E1D:
        type = vk::ImageType::e1D;
        break;
    case E3D:
        type = vk::ImageType::e3D;
        break;
    default:
    case E2D:
        type = vk::ImageType::e2D;
        break;
    }
    vk::ImageCreateFlags flags =
        desc.resource.isAlias ? vk::ImageCreateFlags(vk::ImageCreateFlagBits::eAlias) : vk::ImageCreateFlags{};
    if (desc.dimension == ECube || desc.dimension == ECubeArray)
        flags |= vk::ImageCreateFlagBits::eCubeCompatible;
    return vk::ImageCreateInfo{
        .flags = flags,
        .imageType = type,
        .format = vkFormatFromRHIFormat(desc.format),
        .extent = vk::Extent3D{desc.extent.x, desc.extent.y, desc.extent.z},
        .mipLevels = desc.mipLevels,
        .arrayLayers = desc.arrayLayers,
        .samples = vkSampleCountFlagFromRHIMultisampleCount(desc.sampleCount),
        .tiling = vk::ImageTiling::eOptimal,
        .usage = vkImageUsageFlagsFromRHITextureUsage(desc.usage),
        .sharingMode = desc.resource.shared ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive,
        .initialLayout = vkImageLayoutFromRHITextureLayout(desc.initialLayout),
    };
}
uint32_t FillQueueFamilies(VulkanDevice const& device, uint32_t* dst, RHIDeviceQueueFlags queueFlags)
{
    Bitset<256> uniqueFamilies{};
    if (queueFlags & RHIDeviceQueueFlagsBits::Graphics)
        uniqueFamilies[device.GetDeviceQueue(RHIDeviceQueueType::Graphics)->GetVkQueueFamily()] = true;
    if (queueFlags & RHIDeviceQueueFlagsBits::Compute)
        uniqueFamilies[device.GetDeviceQueue(RHIDeviceQueueType::Compute)->GetVkQueueFamily()] = true;
    if (queueFlags & RHIDeviceQueueFlagsBits::Transfer)
        uniqueFamilies[device.GetDeviceQueue(RHIDeviceQueueType::Transfer)->GetVkQueueFamily()] = true;
    uint32_t* p = dst;
    for (size_t i = 0; i < uniqueFamilies.size(); ++i)
    {
        if (uniqueFamilies[i])
            *p++ = static_cast<uint32_t>(i);
    }
    return p - dst;
}
static vk::BufferCreateInfo BufferInfo(VulkanDevice const& device, RHIBufferDesc const& desc,
                                       uint32_t (&queueFamilies)[8])
{
    vk::BufferCreateInfo bufferInfo = vkBufferCreateInfoFromRHIBufferDesc(desc);
    if (desc.resource.shared)
    {
        bufferInfo.pQueueFamilyIndices = queueFamilies;
        bufferInfo.queueFamilyIndexCount = FillQueueFamilies(device, &queueFamilies[0], desc.resource.sharedQueues);
        if (bufferInfo.queueFamilyIndexCount < 2)
            bufferInfo.sharingMode = vk::SharingMode::eExclusive;
    }
    return bufferInfo;
}
VulkanBuffer::VulkanBuffer(VulkanDevice const& device, RHIBufferDesc const& desc) :
    RHIBuffer(device, desc), mDevice(device), mAliases(device.GetAllocator())
{
    uint32_t queueFamilies[8]{};
    auto bufferInfo = BufferInfo(device, desc, queueFamilies);
    auto flags = vmaAllocationFlagsFromRHIResourceHostAccess(desc.resource.hostAccess);
    if (desc.resource.isAlias)
        flags |= VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT;
    if (desc.resource.staging)
        flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    VkMemoryPropertyFlags requiredFlags = desc.resource.coherent ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0;
    if (desc.resource.heap == RHIDeviceHeapType::Local && desc.resource.hostAccess != RHIResourceHostAccess::Invisible)
        requiredFlags |= VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    VmaAllocationCreateInfo allocInfo = {.flags = flags,
                                         .usage = vmaMemoryUsageFlagsFromResource(desc.resource),
                                         .requiredFlags = requiredFlags};
    auto allocator = device.GetVkAllocator();
    VkBuffer buffer;
    VmaAllocationInfo allocation{};
    auto res = vmaCreateBufferWithAlignment(allocator, reinterpret_cast<const VkBufferCreateInfo*>(&bufferInfo), &allocInfo, desc.alignment, &buffer, &mAllocation,
                                            &allocation);
    CHECK(res == VK_SUCCESS && "failed to create Vulkan buffer");
    mAllocationBytes = size_t(allocation.size);
    device.AdjustAllocationBytes(desc.resource.userData, ptrdiff_t(mAllocationBytes));
    WarnIfUnexpectedMemoryPlacement(device, allocation, desc.resource, "Buffer", desc.resource.staging);
    mBuffer = vk::raii::Buffer(device.GetVkDevice(), vk::Buffer(buffer), device.GetVkAllocationCallbacks());
}
VulkanBuffer::VulkanBuffer(VulkanDevice const& device, RHIBufferDesc const& desc, vk::raii::Buffer&& buffer,
                           bool shared) :
    RHIBuffer(device, desc), mDevice(device), mBuffer(std::move(buffer)), mAliases(device.GetAllocator()),
    mShared(shared)
{
}

VulkanBuffer::~VulkanBuffer()
{
    if (mShared && *mBuffer)
    {
        // If the buffer is shared (e.g. from a swapchain), we do not destroy it here.
        mBuffer.release();
    }
    if (mMapped)
        VulkanBuffer::Unmap();
    if (mAllocation)
    {
        auto allocator = mDevice.GetVkAllocator();
        vmaDestroyBuffer(allocator, mBuffer.release(), mAllocation);
        mDevice.AdjustAllocationBytes(mDesc.resource.userData, -ptrdiff_t(mAllocationBytes));
    }
}

void* VulkanBuffer::Map()
{
    if (!mMapped)
        vmaMapMemory(mDevice.GetVkAllocator(), mAllocation, &mMapped);
    return mMapped;
}
void VulkanBuffer::Flush(size_t offset, size_t size)
{
    if (mDesc.resource.coherent || !mMapped)
        return;
    if (size == kFullSize)
        size = VK_WHOLE_SIZE;
    vmaFlushAllocation(mDevice.GetVkAllocator(), mAllocation, offset, size);
}
void VulkanBuffer::Unmap()
{
    if (mMapped)
        vmaUnmapMemory(mDevice.GetVkAllocator(), mAllocation);
    mMapped = nullptr;
}
vk::DeviceAddress VulkanBuffer::GetBufferAddress() const
{
    return mDevice.GetVkDevice().getBufferAddress({.buffer = mBuffer});
}

static vk::ImageCreateInfo TextureImageInfo(VulkanDevice const& device, RHITextureDesc const& desc,
                                           uint32_t (&queueFamilies)[8])
{
    vk::ImageCreateInfo imageInfo = vkImageCreateInfoFromRHITextureDesc(desc);
    if (desc.resource.shared)
    {
        imageInfo.pQueueFamilyIndices = queueFamilies;
        imageInfo.queueFamilyIndexCount = FillQueueFamilies(device, &queueFamilies[0], desc.resource.sharedQueues);
        if (imageInfo.queueFamilyIndexCount < 2)
            imageInfo.sharingMode = vk::SharingMode::eExclusive;
    }
    return imageInfo;
}

RHIMemoryRequirements VulkanDevice::GetMemoryRequirements(RHIBufferDesc const& desc) const
{
    uint32_t families[8]{};
    const auto info = BufferInfo(*this, desc, families);
    const VkDeviceBufferMemoryRequirements query{.sType = VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS,
                                                 .pCreateInfo = reinterpret_cast<const VkBufferCreateInfo*>(&info)};
    VkMemoryDedicatedRequirements dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 result{.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated};
    const auto& device = GetVkDevice();
    device.getDispatcher()->vkGetDeviceBufferMemoryRequirements(*device, &query, &result);
    auto const& r = result.memoryRequirements;
    return {r.size, std::max<uint64_t>(r.alignment, desc.alignment), r.memoryTypeBits,
            dedicated.requiresDedicatedAllocation != 0};
}

RHIMemoryRequirements VulkanDevice::GetMemoryRequirements(RHITextureDesc const& desc) const
{
    uint32_t families[8]{};
    const auto info = TextureImageInfo(*this, desc, families);
    const VkDeviceImageMemoryRequirements query{.sType = VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
                                                .pCreateInfo = reinterpret_cast<const VkImageCreateInfo*>(&info)};
    VkMemoryDedicatedRequirements dedicated{.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 result{.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated};
    const auto& device = GetVkDevice();
    device.getDispatcher()->vkGetDeviceImageMemoryRequirements(*device, &query, &result);
    auto const& r = result.memoryRequirements;
    return {r.size, r.alignment, r.memoryTypeBits, dedicated.requiresDedicatedAllocation != 0};
}

static size_t ImageMemoryRequirement(VulkanDevice const& device, vk::ImageCreateInfo const& imageInfo)
{
    auto const& vkDevice = device.GetVkDevice();
    auto* dispatch = vkDevice.getDispatcher();
    auto callbacks = reinterpret_cast<VkAllocationCallbacks const*>(device.GetVkAllocationCallbacks());
    VkImage unbound{};
    auto result = dispatch->vkCreateImage(*vkDevice, reinterpret_cast<VkImageCreateInfo const*>(&imageInfo),
                                          callbacks, &unbound);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) return 0;
    VkExpect(result);
    VkMemoryRequirements requirements;
    dispatch->vkGetImageMemoryRequirements(*vkDevice, unbound, &requirements);
    dispatch->vkDestroyImage(*vkDevice, unbound, callbacks);
    return size_t(requirements.size);
}

size_t VulkanDevice::GetTextureAllocationSize(RHITextureDesc const& desc) const
{
    uint32_t queueFamilies[8]{};
    return ImageMemoryRequirement(*this, TextureImageInfo(*this, desc, queueFamilies));
}

VulkanTexture::VulkanTexture(VulkanDevice const& device, RHITextureDesc const& desc, size_t limit, size_t* requiredBytes) :
    RHITexture(device, desc), mDevice(device), mStorage(ConstructShared<Storage>(device.GetAllocator(), device)),
    mAliases(device.GetAllocator()), mViews(device.GetAllocator())
{
    CHECK_MSG(desc.extent.x > 0 && desc.extent.y > 0 && desc.extent.z > 0,
              "Extents must be greater than 0. Current x={},y={},z={}", desc.extent.x, desc.extent.y, desc.extent.z);
    uint32_t queueFamilies[8]{};
    auto imageInfo = TextureImageInfo(device, desc, queueFamilies);
    VmaAllocationCreateInfo allocInfo = {.flags = vmaAllocationFlagsFromRHIResourceHostAccess(desc.resource.hostAccess),
                                         .usage = vmaMemoryUsageFlagsFromResource(desc.resource),
                                         .requiredFlags = static_cast<VkMemoryPropertyFlags>(
                                             desc.resource.coherent ? VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0)};
    if (desc.resource.isAlias)
        allocInfo.flags |= VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT;
    auto allocator = device.GetVkAllocator();
    if (requiredBytes)
    {
        *requiredBytes = ImageMemoryRequirement(device, imageInfo);
        if (!*requiredBytes || *requiredBytes > limit) return;
        allocInfo.flags |= VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT;
    }
    VkImage image;
    VmaAllocationInfo allocation{};
    auto res = vmaCreateImage(allocator, reinterpret_cast<const VkImageCreateInfo*>(&imageInfo), &allocInfo, &image, &mStorage->allocation, &allocation);
    if (requiredBytes && (res == VK_ERROR_OUT_OF_DEVICE_MEMORY || res == VK_ERROR_OUT_OF_HOST_MEMORY)) return;
    CHECK_MSG(res == VK_SUCCESS, "failed to create Vulkan image");
    mStorage->allocationBytes = size_t(allocation.size);
    mStorage->userData = desc.resource.userData;
    device.AdjustAllocationBytes(mStorage->userData, ptrdiff_t(mStorage->allocationBytes));
    WarnIfUnexpectedMemoryPlacement(device, allocation, desc.resource, "Texture");
    mStorage->image = vk::raii::Image(device.GetVkDevice(), vk::Image(image), device.GetVkAllocationCallbacks());
}

VulkanTexture::VulkanTexture(VulkanDevice const& device, RHITextureDesc const& desc, vk::raii::Image&& image,
                             bool shared) :
    RHITexture(device, desc), mDevice(device), mStorage(ConstructShared<Storage>(device.GetAllocator(), device)),
    mAliases(device.GetAllocator()), mViews(device.GetAllocator())
{
    mStorage->image = std::move(image);
    mStorage->external = shared;
}

VulkanTexture::Storage::~Storage()
{
    if (external && *image)
    {
        image.release();
    }
    if (allocation)
    {
        vmaDestroyImage(device.GetVkAllocator(), image.release(), allocation);
        device.AdjustAllocationBytes(userData, -ptrdiff_t(allocationBytes));
    }
}

RHITextureScopedHandle<RHITextureView> VulkanTexture::CreateTextureView(RHITextureViewDesc const& desc,
                                                                        bool allowAllocationFailure)
{
    auto const& device = mDevice.GetVkDevice();
    using enum RHITextureDimension;
    vk::ImageViewType type{};
    switch (desc.dimension)
    {
    case E1D:
        type = vk::ImageViewType::e1D;
        break;
    case E2D:
        type = vk::ImageViewType::e2D;
        break;
    case E3D:
        type = vk::ImageViewType::e3D;
        break;
    case ECube:
        type = vk::ImageViewType::eCube;
        break;
    case E1DArray:
        type = vk::ImageViewType::e1DArray;
        break;
    case E2DArray:
        type = vk::ImageViewType::e2DArray;
        break;
    case ECubeArray:
        type = vk::ImageViewType::eCubeArray;
    }
    auto result = device.createImageView(
        vk::ImageViewCreateInfo{
            .image = *mStorage->image,
            .viewType = type,
            .format = vkFormatFromRHIFormat(desc.format),
            .subresourceRange =
                vk::ImageSubresourceRange{.aspectMask = vkImageAspectFlagFromRHITextureAspect(desc.range.layer.aspect),
                                          .baseMipLevel = desc.range.layer.mipLevel,
                                          .levelCount = desc.range.mipCount,
                                          .baseArrayLayer = desc.range.layer.baseArrayLayer,
                                          .layerCount = desc.range.layer.layerCount}},
        mDevice.GetVkAllocationCallbacks());
    if (allowAllocationFailure && (result.result == vk::Result::eErrorOutOfDeviceMemory ||
                                   result.result == vk::Result::eErrorOutOfHostMemory)) return {};
    auto image_view = VkExpect(std::move(result));
    return {this, mViews.CreateObject<VulkanTextureView>(*this, desc, std::move(image_view))};
}
RHITextureView* VulkanTexture::GetImageView(Handle handle) const { return mViews.GetObjectPtr<RHITextureView>(handle); }
void VulkanTexture::DestroyImageView(Handle handle) { mViews.DestroyObject(handle); }

VulkanTextureView::VulkanTextureView(VulkanTexture& image, RHITextureViewDesc const& desc, vk::raii::ImageView&& view) :
    RHITextureView(image, desc),
    mStorage(ConstructShared<Storage>(image.GetDevice().GetAllocator(), image.mStorage, std::move(view))), mImage(image)
{
}

SharedPtr<void> VulkanTextureView::RetainForSampling() const
{
    CHECK_MSG(!mStorage->image->external && (mImage.mDesc.usage & RHITextureUsageBits::SampledImage),
              "A retained sampled view requires a sampleable, application-owned image");
    return mStorage;
}

RHIBufferScopedHandle<RHIBuffer> VulkanBuffer::CreateAliasedBuffer(RHIBufferDesc const& desc, size_t offset)
{
    if (!mAllocation || !mDesc.resource.isAlias || !desc.resource.isAlias)
        return {};
    uint32_t families[8]{};
    auto info = BufferInfo(mDevice, desc, families);
    VkBuffer aliased{};
    if (vmaCreateAliasingBuffer2(mDevice.GetVkAllocator(), mAllocation, offset,
                                 reinterpret_cast<const VkBufferCreateInfo*>(&info), &aliased) != VK_SUCCESS)
        return {};
    return {this,
            mAliases.CreateObject<VulkanBuffer>(mDevice, desc,
                                                vk::raii::Buffer(mDevice.GetVkDevice(), aliased,
                                                                 mDevice.GetVkAllocationCallbacks()),
                                                false /* shared=false */)};
}
RHIBuffer* VulkanBuffer::GetAliasedBuffer(Handle handle) const { return mAliases.GetObjectPtr<RHIBuffer>(handle); }
void VulkanBuffer::DestroyAliasedBuffer(Handle handle) { mAliases.DestroyObject(handle); }

void VulkanBuffer::DebugSetObjectName(const char* name)
{
    VkBuffer handle = *mBuffer;
    mDevice.GetVkDevice().setDebugUtilsObjectNameEXT({.objectType = vk::ObjectType::eBuffer,
                                                      .objectHandle = reinterpret_cast<uint64_t>(handle),
                                                      .pObjectName = name});
}

RHITextureScopedHandle<RHITexture> VulkanTexture::CreateAliasedTexture(RHITextureDesc const& desc, size_t offset)
{
    if (!mStorage->allocation || !mDesc.resource.isAlias || !desc.resource.isAlias)
        return {};
    uint32_t families[8]{};
    auto info = TextureImageInfo(mDevice, desc, families);
    VkImage aliased{};
    if (vmaCreateAliasingImage2(mDevice.GetVkAllocator(), mStorage->allocation, offset,
                                reinterpret_cast<const VkImageCreateInfo*>(&info), &aliased) != VK_SUCCESS)
        return {};
    auto handle = mAliases.CreateObject<VulkanTexture>(mDevice, desc,
        vk::raii::Image(mDevice.GetVkDevice(), aliased, mDevice.GetVkAllocationCallbacks()), false);
    mAliases.GetObjectPtr(handle)->mStorage->aliasSource = mStorage;
    return {this, handle};
}
RHITexture* VulkanTexture::GetAliasedTexture(Handle handle) const { return mAliases.GetObjectPtr<RHITexture>(handle); }
void VulkanTexture::DestroyAliasedTexture(Handle handle) { mAliases.DestroyObject(handle); }

void VulkanTexture::DebugSetObjectName(const char* name)
{
    VkImage handle = *mStorage->image;
    mDevice.GetVkDevice().setDebugUtilsObjectNameEXT({.objectType = vk::ObjectType::eImage,
                                                      .objectHandle = reinterpret_cast<uint64_t>(handle),
                                                      .pObjectName = name});
}

void VulkanTextureView::DebugSetObjectName(const char* name)
{
    VkImageView handle = *mStorage->view;
    mImage.GetDevice().GetVkDevice().setDebugUtilsObjectNameEXT({.objectType = vk::ObjectType::eImageView,
                                                                 .objectHandle = reinterpret_cast<uint64_t>(handle),
                                                                 .pObjectName = name});
}
VulkanAccelerationStructure::VulkanAccelerationStructure(VulkanDevice const& device,
                                                         RHIAccelerationStructureDesc const& desc) :
    RHIAccelerationStructure(device, desc), mDevice(device)
{
    mBuffer = static_cast<VulkanBuffer*>(desc.buffer);
    mAS = VkExpect(device.GetVkDevice().createAccelerationStructureKHR(
        vk::AccelerationStructureCreateInfoKHR{
            .buffer = mBuffer->GetVkBuffer(),
            .offset = desc.offset,
            .size = desc.size,
            .type = desc.type == RHIAccelerationStructureType::TopLevel
                ? vk::AccelerationStructureTypeKHR::eTopLevel
                : vk::AccelerationStructureTypeKHR::eBottomLevel},
        device.GetVkAllocationCallbacks()));
    mASAddress = mDevice.GetVkDevice().getAccelerationStructureAddressKHR({.accelerationStructure = mAS});
}
vk::DeviceAddress VulkanAccelerationStructure::GetVkAccelerationStructureAddress() const
{
    return mASAddress;
}
void VulkanAccelerationStructure::DebugSetObjectName(const char* name) { 
    VkAccelerationStructureKHR handle = *mAS;
    mDevice.GetVkDevice().setDebugUtilsObjectNameEXT({.objectType = vk::ObjectType::eAccelerationStructureKHR,
        .objectHandle = reinterpret_cast<uint64_t>(handle),
		.pObjectName = name});
}

vk::AccelerationStructureGeometryTrianglesDataKHR
RHI::vkAccelerationTriangleDataFromRHI(RHIAccelerationStructureGeometryTriangleData const& src)
{
    auto vbuf = static_cast<VulkanBuffer*>(src.vertexBuffer)->GetBufferAddress() + src.vertexOffset;
    auto ibuf = static_cast<VulkanBuffer*>(src.indexBuffer)->GetBufferAddress() + src.indexOffset;
    CHECK(src.indexFormat == RHIResourceFormat::R32Uint || src.indexFormat == RHIResourceFormat::R16Uint);
    vk::DeviceAddress transform = 0;
    if (src.transformBuffer)
    {
        transform = static_cast<VulkanBuffer*>(src.transformBuffer)->GetBufferAddress() + src.transformByteOffset;
        CHECK((transform & 15u) == 0);
    }
    return vk::AccelerationStructureGeometryTrianglesDataKHR{
        .vertexFormat = vkFormatFromRHIFormat(src.vertexFormat),
        .vertexData = vk::DeviceOrHostAddressConstKHR{.deviceAddress = vbuf},
        .vertexStride = src.vertexStride,
        .maxVertex = src.vertexCount - 1,
        .indexType = src.indexFormat == RHIResourceFormat::R32Uint ? vk::IndexType::eUint32 : vk::IndexType::eUint16,
        .indexData = vk::DeviceOrHostAddressConstKHR{.deviceAddress = ibuf},
        .transformData = vk::DeviceOrHostAddressConstKHR{.deviceAddress = transform},
    };
}

vk::AccelerationStructureGeometryAabbsDataKHR
RHI::vkAccelerationAABBDataFromRHI(RHIAccelerationStructureGeometryAABBData const& src)
{
    auto* buf = static_cast<VulkanBuffer*>(src.aabbBuffer);
    auto addr = buf->GetBufferAddress() + src.offset;
    CHECK(src.count > 0);
    CHECK(src.offset < buf->mDesc.size);
    CHECK(src.stride >= sizeof(RHIAccelerationStructureAABB));
    CHECK(src.offset + static_cast<uint64_t>(src.count) * src.stride <= buf->mDesc.size);
    return vk::AccelerationStructureGeometryAabbsDataKHR{
        .data = vk::DeviceOrHostAddressConstKHR{.deviceAddress = addr},
        .stride = src.stride,
    };
}

vk::AccelerationStructureBuildGeometryInfoKHR
RHI::vkAccelerationBuildGeoInfoFromRHI(RHIAccelerationStructureBuildDesc const& desc,
                                       Vector<vk::AccelerationStructureGeometryKHR>& geometries,
                                       Vector<uint32_t>& primitiveCounts)
{
    geometries.resize(desc.geometries.size()), primitiveCounts.clear();
    for (size_t i = 0; auto const& src : desc.geometries)
    {
        auto& geo = geometries[i];
        switch (src.type)
        {
        case RHIAccelerationGeometryType::Triangles:
            {
                CHECK(src.triangleData.indexCount && src.triangleData.indexCount % 3 == 0);
                geo.geometryType = vk::GeometryTypeKHR::eTriangles;
                // Fractional shadow visibility must attenuate at most once per triangle.
                geo.flags = vk::GeometryFlagBitsKHR::eNoDuplicateAnyHitInvocation;
                // vvv Unions don't initialize these themselves.
                geo.geometry.triangles.sType = vk::StructureType::eAccelerationStructureGeometryTrianglesDataKHR;
                geo.geometry.triangles = vkAccelerationTriangleDataFromRHI(src.triangleData);
                primitiveCounts.push_back(src.triangleData.indexCount / 3);
                break;
            }
        case RHIAccelerationGeometryType::AABBs:
            {
                geo.geometryType = vk::GeometryTypeKHR::eAabbs;
                geo.geometry.aabbs.sType = vk::StructureType::eAccelerationStructureGeometryAabbsDataKHR;
                geo.geometry.aabbs = vkAccelerationAABBDataFromRHI(src.aabbData);
                primitiveCounts.push_back(src.aabbData.count);
                break;
            }
        case RHIAccelerationGeometryType::Instances:
            {
                auto* buf = static_cast<VulkanBuffer*>(src.instanceData.instanceBuffer);
                auto addr = buf->GetBufferAddress();
                CHECK(src.instanceData.instanceOffset < buf->mDesc.size);
                geo.geometryType = vk::GeometryTypeKHR::eInstances;
                geo.geometry.instances.sType = vk::StructureType::eAccelerationStructureGeometryInstancesDataKHR;
                geo.geometry.instances.data = {.deviceAddress = addr + src.instanceData.instanceOffset};
                primitiveCounts.push_back(src.instanceData.totalPrimitives);
                break;
            }
        }
        i++;
    }
    auto res = vk::AccelerationStructureBuildGeometryInfoKHR{
        .type = desc.type == RHIAccelerationStructureType::TopLevel ? vk::AccelerationStructureTypeKHR::eTopLevel
                                                                    : vk::AccelerationStructureTypeKHR::eBottomLevel,
        .flags = vkBuildAccelerationStructureFlagsFromRHIAccelerationStructureBuildFlags(desc.flags),
        .mode = desc.operation == RHIAccelerationStructureBuildOp::Build
            ? vk::BuildAccelerationStructureModeKHR::eBuild
            : vk::BuildAccelerationStructureModeKHR::eUpdate,
        .geometryCount = static_cast<uint32_t>(geometries.size()),
        .pGeometries = geometries.data(),
    };
    if (desc.scratchBuffer)
    {
        auto* vkBuffer = static_cast<VulkanBuffer*>(desc.scratchBuffer);
        res.scratchData = {.deviceAddress = vkBuffer->GetBufferAddress() + desc.scratchBufferOffset};
    }
    if (desc.srcAS)
        res.srcAccelerationStructure =
            static_cast<VulkanAccelerationStructure*>(desc.srcAS)->GetVkAccelerationStructure();
    if (desc.dstAS)
        res.dstAccelerationStructure =
            static_cast<VulkanAccelerationStructure*>(desc.dstAS)->GetVkAccelerationStructure();
    return res;
}
vk::AccelerationStructureBuildRangeInfoKHR
RHI::vkAccelerationBuildRangeInfoFromRHI(RHIAccelerationStructureBuildRangeInfo const& desc)
{
    return vk::AccelerationStructureBuildRangeInfoKHR{
        .primitiveCount = desc.primitiveCount,
        .primitiveOffset = desc.offset,
        .firstVertex = desc.firstVertex,
        .transformOffset = desc.transformOffset,
    };
}
