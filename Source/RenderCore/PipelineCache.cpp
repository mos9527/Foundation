#include "PipelineCache.hpp"
#include <Core/MemoryMapped.hpp>
#include <Core/UUID.hpp>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include "Shader.hpp"

using namespace Foundation::Core;
using namespace Foundation::RenderCore;
using namespace Foundation::RHI;

namespace
{
    using Desc = RHIPipelineState::PipelineStateDesc;

    // Process-local keys. Encode fields and sequence lengths individually so padding, pass names
    // and the addresses of temporary spans cannot affect equality.
    struct Key
    {
        StringAlloc bytes;
        explicit Key(Allocator* allocator) : bytes(allocator) {}

        template <typename... T>
        void Fields(T... values)
        {
            static_assert((std::is_scalar_v<T> && ...));
            (bytes.append(reinterpret_cast<const char*>(&values), sizeof(values)), ...);
        }
        void Bytes(Span<const char> data)
        {
            Fields(data.size());
            if (!data.empty())
                bytes.append(data.data(), data.size());
        }
    };

    void AppendLayout(Key& key, RHIDeviceDescriptorSetLayoutDesc const& desc)
    {
        key.Fields(desc.updateAfterBind, desc.bindings.size());
        for (auto const& [count, stage, type] : desc.bindings)
            key.Fields(count, stage.value, type);
    }

    Key PipelineKey(Desc const& d, Allocator* allocator)
    {
        Key key(allocator);
        key.Fields(d.type, d.topology);
        auto const& v = d.viewport;
        auto const& s = d.scissor;
        auto const& r = d.rasterizer;
        auto const& z = d.depthStencil;
        key.Fields(v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth, s.x, s.y, s.width, s.height);
        key.Fields(r.fillMode, r.cullMode, r.frontFace, r.enableDepthBias, r.depthBias, r.lineFillWidth);
        key.Fields(d.multisample.enabled, d.multisample.sampleCount, z.depthFormat, z.stencilFormat, z.depthTest,
                   z.depthWrite, z.depthCompareOp);
        key.Fields(d.vertexInput.bindings.size());
        for (auto const& [stride, perInstance] : d.vertexInput.bindings)
            key.Fields(stride, perInstance);
        key.Fields(d.vertexInput.attributes.size());
        for (auto const& [location, offset, format, binding] : d.vertexInput.attributes)
            key.Fields(location, offset, format, binding);
        key.Fields(d.attachments.size());
        for (auto const& [blend, target] : d.attachments)
            key.Fields(target.format, blend.enabled, blend.srcColorBlendFactor, blend.dstColorBlendFactor,
                       blend.srcAlphaBlendFactor, blend.dstAlphaBlendFactor, blend.colorBlendOp, blend.alphaBlendOp);
        key.Fields(d.shaderStages.size());
        for (auto const& [stage, module] : d.shaderStages)
        {
            key.Fields(module, stage.stage.value, stage.raytracingHitGroupIndex, stage.raytracingHitGroupType);
            key.Bytes(StringView(stage.entryPoint));
            key.Bytes(stage.specializationData);
        }
        key.Fields(d.descriptorSetLayouts.size());
        for (auto* layout : d.descriptorSetLayouts)
            AppendLayout(key, layout->mDesc);
        key.Fields(d.pushConstants.size());
        for (auto const& [stage, offset, size] : d.pushConstants)
            key.Fields(stage.value, offset, size);
        return key;
    }

    // RHIPipelineState exposes its creation descriptor. Back its spans for the entire cached PSO lifetime.
    struct CachedPipeline
    {
        Vector<Desc::VertexInput::Binding> bindings;
        Vector<RHIVertexAttribute> attributes;
        Vector<Desc::Attachment> attachments;
        Vector<RHIDeviceDescriptorSetLayout*> layouts;
        Vector<Desc::PushConstant> constants;
        Vector<Pair<String, String>> stageData;
        Vector<Desc::ShaderStage> stages;
        RHIDeviceScopedHandle<RHIPipelineState> state;

        CachedPipeline(PipelineCache& cache, Desc desc, Allocator* alloc) :
            bindings(desc.vertexInput.bindings.begin(), desc.vertexInput.bindings.end(), alloc),
            attributes(desc.vertexInput.attributes.begin(), desc.vertexInput.attributes.end(), alloc),
            attachments(desc.attachments.begin(), desc.attachments.end(), alloc),
            layouts(desc.descriptorSetLayouts.begin(), desc.descriptorSetLayouts.end(), alloc),
            constants(desc.pushConstants.begin(), desc.pushConstants.end(), alloc), stageData(alloc),
            stages(desc.shaderStages.begin(), desc.shaderStages.end(), alloc)
        {
            // An external layout may belong to a short-lived scene or graph.
            for (auto& layout : layouts)
                layout = cache.GetDescriptorSetLayout(layout->mDesc).Get();
            stageData.reserve(stages.size());
            for (auto& stage : stages)
            {
                auto spec = stage.desc.specializationData;
                auto& [entry, data] = stageData.emplace_back(stage.desc.entryPoint, String(spec.begin(), spec.end()));
                stage.desc.entryPoint = entry.c_str();
                stage.desc.specializationData = data;
            }
            desc.vertexInput = {.bindings = bindings, .attributes = attributes};
            desc.attachments = attachments;
            desc.descriptorSetLayouts = layouts;
            desc.pushConstants = constants;
            desc.shaderStages = stages;
            desc.psoCache = &cache.GetBackingCache();
            state = cache.GetDevice().CreatePipelineState(desc);
        }
    };

    template <typename T>
    struct Entry
    {
        std::once_flag once;
        T object;

        template <typename Create>
        T const& GetOrCreate(Create create)
        {
            std::call_once(once, [&] { object = create(); });
            return object;
        }
    };
    template <typename T>
    using Entries = Map<StringAlloc, Entry<T>, std::less<>>;

    struct ShaderSource
    {
        Vector<uint32_t> words;
        Entry<UniquePtr<Shader>> reflection;
        Entry<RHIDeviceScopedHandle<RHIShaderModule>> module;

        explicit ShaderSource(Vector<uint32_t>&& code) : words(std::move(code)) {}
        Span<const char> Bytes() const { return AsBytes(Span<const uint32_t>(words)); }
    };

    void DumpShaderBinary(StringView directory, const char* name, Span<const char> code)
    {
        // A single source path can have several pass-specific binding layouts.
        StringView label = name ? name : "";
        if (auto separator = label.find_last_of("/\\"); separator != StringView::npos)
            label.remove_prefix(separator + 1);
        if (label.ends_with(".spv"))
            label.remove_suffix(4);
        // Keep long permutation names and arbitrary debug labels safe as a single filename.
        String stem(label.empty() ? "shader" : label.substr(0, 112));
        for (char& c : stem)
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') &&
                c != '-' && c != '_' && c != '.' && c != '=')
                c = '_';

        char id[40];
        auto hash = FUUID::FromBytes(code.data(), code.size());
        auto path = Format("{}/{}.{}.spv", directory, stem, hash.Format(id, sizeof(id)));
        if (auto existing = AssetBytes::Open(path);
            existing.size() == code.size() && std::memcmp(existing.data(), code.data(), code.size()) == 0)
            return;

        // Publish only closed, complete modules. Other processes may be reading or writing the same file.
        auto temp = Format("{}/{}.tmp", directory, FUUID::Generate().Format(id, sizeof(id)));
        auto file = std::filesystem::u8path(temp);
        std::ofstream output(file, std::ios::binary);
        output.write(code.data(), static_cast<std::streamsize>(code.size()));
        output.close();
        if (output && !Foundation::Platform::ReplaceFileGeneration(temp, path))
            return;
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
        LOG(Renderer, LogWarn, "Failed to save shader binary {}", path);
    }
} // namespace

struct PipelineCache::Storage
{
    Allocator* allocator;
    RHIDeviceScopedHandle<RHIPipelineStateCache> ownedBacking;
    RHIPipelineStateCache* backing{};
    std::mutex mutex;
    String shaderDumpDirectory;
    Map<StringView, ShaderSource> sources;
    Entries<RHIDeviceScopedHandle<RHIDeviceDescriptorSetLayout>> layouts;
    Entries<UniquePtr<CachedPipeline>> pipelines;

    explicit Storage(Allocator* alloc) : allocator(alloc), sources(alloc), layouts(alloc), pipelines(alloc) {}

    ShaderSource& GetSource(Span<const char> bytecode)
    {
        CHECK(!bytecode.empty() && bytecode.size() % sizeof(uint32_t) == 0);
        std::lock_guard lock(mutex);
        auto it = sources.find({bytecode.data(), bytecode.size()});
        if (it == sources.end())
        {
            // The map key views the node's owned, word-aligned SPIR-V.
            Vector<uint32_t> words(bytecode.size() / sizeof(uint32_t), allocator);
            std::memcpy(words.data(), bytecode.data(), bytecode.size());
            StringView key(reinterpret_cast<const char*>(words.data()), bytecode.size());
            it = sources.try_emplace(key, std::move(words)).first;
        }
        return it->second;
    }

    // Nodes stay valid until teardown. Release the map lock before doing driver work.
    template <typename T>
    Entry<T>& FindOrInsert(Entries<T>& entries, StringAlloc key)
    {
        std::lock_guard lock(mutex);
        return entries.try_emplace(std::move(key)).first->second;
    }
};

PipelineCache::PipelineCache(RHIDevice& device, Allocator* allocator, Span<const unsigned char> initialData) :
    mStorage(ConstructUnique<Storage>(allocator, allocator)), mDevice(device)
{
    mStorage->ownedBacking = device.CreatePipelineCache({.initialData = initialData});
    mStorage->backing = mStorage->ownedBacking.Get();
}

PipelineCache::PipelineCache(RHIDevice& device, Allocator* allocator, RHIPipelineStateCache& backingCache) :
    mStorage(ConstructUnique<Storage>(allocator, allocator)), mDevice(device)
{
    mStorage->backing = &backingCache;
}

PipelineCache::~PipelineCache() = default;
RHIPipelineStateCache& PipelineCache::GetBackingCache() const { return *mStorage->backing; }

bool PipelineCache::EnableShaderBinaryDump(StringView directory)
{
    if (directory.empty())
        return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    auto path = fs::absolute(fs::u8path(directory), ec);
    if (ec)
        return false;
    fs::create_directories(path, ec);
    if (ec)
        return false;
    auto text = path.generic_u8string();
    std::lock_guard lock(mStorage->mutex);
    // GetSource takes the same lock. Once it inserts a shader the directory is immutable.
    if (!mStorage->sources.empty() || !mStorage->shaderDumpDirectory.empty())
        return false;
    mStorage->shaderDumpDirectory.assign(reinterpret_cast<const char*>(text.data()), text.size());
    return true;
}

StringView PipelineCache::GetShaderBinaryDumpDirectory() const
{
    std::lock_guard lock(mStorage->mutex);
    return mStorage->shaderDumpDirectory;
}

Shader const& PipelineCache::GetShaderReflection(Span<const char> bytecode)
{
    auto& source = mStorage->GetSource(bytecode);
    return *source.reflection.GetOrCreate(
        [&] { return ConstructUnique<Shader>(mStorage->allocator, source.Bytes(), mStorage->allocator); });
}

RHIShaderModule* PipelineCache::GetShaderModule(Span<const char> bytecode, const char* name)
{
    auto& source = mStorage->GetSource(bytecode);
    auto const& module = source.module.GetOrCreate([&]
    {
        if (!mStorage->shaderDumpDirectory.empty())
            DumpShaderBinary(mStorage->shaderDumpDirectory, name, source.Bytes());
        auto shader = mDevice.CreateShaderModule({.source = source.Bytes()});
        shader->DebugSetObjectName(name);
        return shader;
    });
    return module.Get();
}

RHIDeviceHandle<RHIDeviceDescriptorSetLayout>
PipelineCache::GetDescriptorSetLayout(RHIDeviceDescriptorSetLayoutDesc const& desc, const char* name)
{
    Key key(mStorage->allocator);
    AppendLayout(key, desc);
    auto& entry = mStorage->FindOrInsert(mStorage->layouts, std::move(key.bytes));
    return entry.GetOrCreate([&]
    {
        auto layout = mDevice.CreateDescriptorSetLayout(desc);
        if (name)
            layout->DebugSetObjectName(name);
        return layout;
    });
}

RHIDeviceHandle<RHIPipelineState> PipelineCache::GetPipelineState(Desc const& desc, const char* name)
{
    auto key = PipelineKey(desc, mStorage->allocator);
    auto& entry = mStorage->FindOrInsert(mStorage->pipelines, std::move(key.bytes));
    auto const& pipeline = entry.GetOrCreate([&]
    {
        auto start = std::chrono::steady_clock::now();
        auto compiled = ConstructUnique<CachedPipeline>(mStorage->allocator, *this, desc, mStorage->allocator);
        compiled->state->DebugSetObjectName(name);
        LOG(Renderer, LogDebug, "Compiled {} in {:.3f}s", name,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        return compiled;
    });
    return pipeline->state;
}
