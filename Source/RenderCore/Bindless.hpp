#pragma once
#include <RHICore/Device.hpp>
#include <Core/Container.hpp>
#include <Core/Thread.hpp>
#include <atomic>
namespace Foundation::RenderCore
{
    using namespace RHI;
    // TODO: Buffers?
    class BindlessPool
    {
        using Resource = Variant<
            RHITexture*,
            RHIDeviceScopedHandle<RHITexture>
        >;
        using View = Variant<
            // Texture Views
            RHITextureView*,
            RHITextureScopedHandle<RHITextureView>
        >;
        struct Binding
        {
            uint32_t id;
            Resource resource;
            View view;
            size_t referencedTextureBytes{};
            size_t ownedTextureBytes{};
            RHITextureView* storageView{};
        };

        RHIDevice* const mDevice;
        Allocator* const mAllocator;

        // Slots, not addresses, identify bindings; growing this table keeps every id intact.
        Vector<Optional<Binding>> mBindings;
        Vector<uint32_t> mFreeBindings;

        RHIDeviceScopedHandle<RHIDeviceDescriptorSetLayout> mDescLayout;
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> mDescPool;
        RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet> mDescSet;
        RHIDeviceScopedHandle<RHIDeviceDescriptorSetLayout> mStorageDescLayout;
        RHIDeviceScopedHandle<RHIDeviceDescriptorPool> mStorageDescPool;
        RHIDeviceDescriptorPoolScopedHandle<RHIDeviceDescriptorSet> mStorageDescSet;

        mutable Mutex mDescMutex;
        uint32_t mActiveBindings{0};
        uint32_t mOwnedTextureBindings{0};
        size_t mReferencedTextureBytes{0};
        size_t mOwnedTextureBytes{0};

        RHIDeviceIdleGuard mIdleGuard;

        // Helpers require mDescMutex (except during construction).
        bool Grow(uint32_t minimumCapacity, bool lastUseComplete);
        void CreateDescriptors(uint32_t capacity);
        Binding* FindBinding(uint32_t id);
        uint32_t AllocateBinding(Binding&& binding);
        uint32_t UpdateDescriptor(uint32_t id, RHITextureView* view);
        void UpdateStorageDescriptor(uint32_t id, RHITextureView* view);
        void AddStats(Binding const& binding);
        void RemoveStats(Binding const& binding);
    public:
        struct BindlessPoolDesc
        {
            uint32_t maxBindings = 1024;
        };
        struct Stats
        {
            uint32_t activeBindings{};
            uint32_t capacity{};
            uint32_t ownedTextureBindings{};
            size_t referencedTextureBytes{};
            size_t ownedTextureBytes{};
        };
        BindlessPoolDesc mDesc;
        BindlessPool(RHIDevice* device, Allocator * allocator, BindlessPoolDesc const& desc);

        // Explicitly grow between frames, after releasing dependent renderer/pipeline layouts.
        // Waits for GPU completion and preserves resources and binding IDs. Returns true if grown.
        // New recordings must use the new descriptor-set layouts; Allocate never grows implicitly.
        bool Reserve(uint32_t minimumCapacity) { return Grow(minimumCapacity, false); }
        // All GPU use of these descriptor sets has completed. Rebuild affected layouts before submitting work.
        bool ReserveAfterGPUCompletion(uint32_t minimumCapacity) { return Grow(minimumCapacity, true); }

        /**
         * @breif Create a binding for the given texture view, with ownership remaining with the caller.
         */
        uint32_t Allocate(RHITextureView* view);
        /**
         * @brief Takes ownership of the texture, and creates a binding for it.
         */
        uint32_t Allocate(RHIDeviceScopedHandle<RHITexture>&& texture, RHITextureScopedHandle<RHITextureView>&& view);
        /**
         * @brief Replaces an owned texture binding in-place while keeping the same bindless id.
         */
        uint32_t Update(uint32_t id, RHIDeviceScopedHandle<RHITexture>&& texture, RHITextureScopedHandle<RHITextureView>&& view);
        /**
         * @brief Free a binding, and - with it - the owned resource (if any).
         */
        void Free(uint32_t id);

        RHITexture* GetResource(uint32_t id);
        RHITextureView* GetView(uint32_t id);
        [[nodiscard]] Stats GetStats() const;

        RHIDeviceDescriptorSetLayout* GetDescriptorSetLayout() const { return mDescLayout.Get(); }
        RHIDeviceDescriptorSet* GetDescriptorSet() const { return mDescSet.Get(); }
        RHIDeviceDescriptorSetLayout* GetStorageDescriptorSetLayout() const { return mStorageDescLayout.Get(); }
        RHIDeviceDescriptorSet* GetStorageDescriptorSet() const { return mStorageDescSet.Get(); }
        void UpdateStorageView(uint32_t id, RHITextureView* view);
        void ClearStorageView(uint32_t id) { UpdateStorageView(id, nullptr); }
    };
}