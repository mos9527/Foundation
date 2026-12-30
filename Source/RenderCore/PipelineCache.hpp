#pragma once
#include <RHICore/Device.hpp>

namespace Foundation::RenderCore
{
    class Shader;

    /// Device-local, thread-safe cache. Destroy it after its renderers and before its device.
    class PipelineCache
    {
        struct Storage;
        Core::UniquePtr<Storage> mStorage;
        RHI::RHIDevice& mDevice;

    public:
        PipelineCache(RHI::RHIDevice& device, Core::Allocator* allocator,
                      Core::Span<const unsigned char> initialData = {});
        /// Wrap a caller-owned driver cache, which must outlive this cache.
        PipelineCache(RHI::RHIDevice& device, Core::Allocator* allocator, RHI::RHIPipelineStateCache& backingCache);
        ~PipelineCache();

        [[nodiscard]] RHI::RHIDevice& GetDevice() const { return mDevice; }
        [[nodiscard]] RHI::RHIPipelineStateCache& GetBackingCache() const;
        /// Save the exact SPIR-V passed to the device for offline debugging. Disabled by default.
        /// Configure once before the first shader lookup. Existing files survive cache destruction.
        [[nodiscard]] bool EnableShaderBinaryDump(Core::StringView directory);
        [[nodiscard]] Core::StringView GetShaderBinaryDumpDirectory() const;
        [[nodiscard]] Shader const& GetShaderReflection(Core::Span<const char> bytecode);
        [[nodiscard]] RHI::RHIShaderModule* GetShaderModule(Core::Span<const char> bytecode, const char* name);
        [[nodiscard]] RHI::RHIDeviceHandle<RHI::RHIDeviceDescriptorSetLayout>
        GetDescriptorSetLayout(RHI::RHIDeviceDescriptorSetLayoutDesc const& desc, const char* name = nullptr);
        /// Use modules returned by GetShaderModule. Set layouts are matched by their binding declarations.
        [[nodiscard]] RHI::RHIDeviceHandle<RHI::RHIPipelineState>
        GetPipelineState(RHI::RHIPipelineState::PipelineStateDesc const& desc, const char* name);
    };
} // namespace Foundation::RenderCore
