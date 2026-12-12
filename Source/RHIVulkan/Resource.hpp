#pragma once
#include <RHICore/Resource.hpp>
#include <vk_mem_alloc.h>

#include "Common.hpp"
#include "RHICore/Resource.hpp"
namespace Foundation::RHI
{
    inline VmaAllocationCreateFlags vmaAllocationFlagsFromRHIResourceHostAccess(RHIResourceHostAccess access)
    {
        using enum RHIResourceHostAccess;
        switch (access)
        {
        case ReadWrite:
            return VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
        case WriteOnly:
            return VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
        case Invisible:
        default:
            return {};
        }
    }
    class VulkanDevice;

    class VulkanBuffer : public RHIBuffer
    {
    protected:
        VulkanDevice const& mDevice;
        VmaAllocation mAllocation{nullptr};
        size_t mAllocationBytes{};

        vk::raii::Buffer mBuffer{nullptr};
        void* mMapped{nullptr};

        RHIObjectPool<VulkanBuffer> mAliases;

    public:
        // Buffer created by other means.
        const bool mShared{false};

        VulkanBuffer(VulkanDevice const& device, RHIBufferDesc const& desc);
        // Thin wrapper for buffers created by swapchains or other external sources (e.g. aliasing)
        VulkanBuffer(VulkanDevice const& device, RHIBufferDesc const& desc, vk::raii::Buffer&& buffer,
                     bool shared = true);
        ~VulkanBuffer() override;

        auto& GetVkBuffer() { return mBuffer; }

        void* Map() override;
        void Flush(size_t offset, size_t size) override;
        void Unmap() override;

        vk::DeviceAddress GetBufferAddress() const override;
        RHIBufferScopedHandle<RHIBuffer> CreateAliasedBuffer(RHIBufferDesc const& desc, size_t offset) override;
        RHIBuffer* GetAliasedBuffer(Handle handle) const override;
        void DestroyAliasedBuffer(Handle handle) override;
        [[nodiscard]] size_t GetAllocationSize() const override { return mAllocationBytes; }

        void DebugSetObjectName(const char* name) override;
    };

    class VulkanTextureView;
    class VulkanTexture : public RHITexture
    {
        friend class VulkanTextureView;
        struct Storage
        {
            VulkanDevice const& device;
            SharedPtr<Storage> aliasSource;
            vk::raii::Image image{nullptr};
            VmaAllocation allocation{};
            size_t allocationBytes{};
            RHIMemoryCategory memoryCategory{RHIMemoryCategory::Other};
            bool external{};

            explicit Storage(VulkanDevice const& device) : device(device) {}
            ~Storage();
        };
    protected:
        VulkanDevice const& mDevice;
        SharedPtr<Storage> mStorage;

        RHIObjectPool<VulkanTexture> mAliases;
        RHIObjectPool<VulkanTextureView> mViews;

    public:
        VulkanTexture(VulkanDevice const& device, RHITextureDesc const& desc, size_t limit = SIZE_MAX,
                      size_t* requiredBytes = nullptr);
        // Thin wrapper for textures created by swapchains or other external sources (e.g. aliasing)
        VulkanTexture(VulkanDevice const& device, RHITextureDesc const& desc, vk::raii::Image&& image,
                      bool shared = true);
        auto const& GetVkImage() const { return mStorage->image; }

        RHITextureScopedHandle<RHITextureView> CreateTextureView(RHITextureViewDesc const& desc, bool allowAllocationFailure = false) override;
        RHITextureView* GetImageView(Handle handle) const override;
        void DestroyImageView(Handle handle) override;

        RHITextureScopedHandle<RHITexture> CreateAliasedTexture(RHITextureDesc const& desc, size_t offset) override;
        RHITexture* GetAliasedTexture(Handle handle) const override;
        void DestroyAliasedTexture(Handle handle) override;
        [[nodiscard]] size_t GetAllocationSize() const override { return mStorage->allocationBytes; }

        void DebugSetObjectName(const char* name) override;

        auto const& GetDevice() const { return mDevice; }
    };

    class VulkanTextureView : public RHITextureView
    {
        struct Storage
        {
            SharedPtr<VulkanTexture::Storage> image;
            vk::raii::ImageView view;
        };
    protected:
        SharedPtr<Storage> mStorage;
        VulkanTexture& mImage;

    public:
        VulkanTextureView(VulkanTexture& image, RHITextureViewDesc const& desc, vk::raii::ImageView&& view);

        [[nodiscard]] RHITexture* GetTexture() const override { return &mImage; }
        [[nodiscard]] SharedPtr<void> RetainForSampling() const override;

        [[nodiscard]] auto const& GetVkImageView() const { return mStorage->view; }
        [[nodiscard]] auto const& GetImage() const { return mImage; }

        void DebugSetObjectName(const char* name) override;
    };

    class VulkanAccelerationStructure : public RHIAccelerationStructure
    {
    protected:
        VulkanDevice const& mDevice;
        vk::raii::AccelerationStructureKHR mAS{nullptr};
        VulkanBuffer* mBuffer{nullptr};
        vk::DeviceAddress mASAddress{0};
    public:
        VulkanAccelerationStructure(VulkanDevice const& device, RHIAccelerationStructureDesc const& desc);

        [[nodiscard]] auto& GetVkBuffer() const { return mBuffer->GetVkBuffer(); }
        [[nodiscard]] auto& GetVkAccelerationStructure()  { return mAS; }
        [[nodiscard]] vk::DeviceAddress GetVkAccelerationStructureAddress() const;
        void DebugSetObjectName(const char* name) override;
    };
    vk::AccelerationStructureGeometryTrianglesDataKHR
    vkAccelerationTriangleDataFromRHI(RHIAccelerationStructureGeometryTriangleData const& desc);
    vk::AccelerationStructureGeometryAabbsDataKHR
    vkAccelerationAABBDataFromRHI(RHIAccelerationStructureGeometryAABBData const& desc);
    vk::AccelerationStructureBuildGeometryInfoKHR
    vkAccelerationBuildGeoInfoFromRHI(RHIAccelerationStructureBuildDesc const& desc,
                                      Vector<vk::AccelerationStructureGeometryKHR>& geometries,
                                      Vector<uint32_t>& primitiveCounts);
    vk::AccelerationStructureBuildRangeInfoKHR
    vkAccelerationBuildRangeInfoFromRHI(RHIAccelerationStructureBuildRangeInfo const& desc);
} // namespace Foundation::RHI
