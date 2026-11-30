#include "Details.hpp"
#include <Renderer/Precompute.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

BindlessPool& GPUScene::Details::SelectTexturePool(RHITextureDimension viewDimension)
{
    if (IsTexture3DView(viewDimension))
        return mTexture3DPool;
    CHECK_MSG(viewDimension != RHITextureDimension::E1D && viewDimension != RHITextureDimension::E1DArray,
              "Unsupported bindless texture view dimension {}", static_cast<uint32_t>(viewDimension));
    return mTexture2DPool;
}

BindlessPool const& GPUScene::Details::SelectTexturePool(RHITextureDimension viewDimension) const
{
    return const_cast<Details*>(this)->SelectTexturePool(viewDimension);
}

uint32_t GPUScene::Details::GetTextureUploadAlignment(FTextureHeader const& metadata)
{
    uint32_t const alignment = std::max(metadata.GetBpp() / 8, metadata.GetBlockSize());
    CHECK_MSG(alignment != 0, "Unsupported texture format {}", metadata.GetFormat());
    return alignment;
}

static FSerializedTexture SerializedFromTexture(FTexture const& source, Allocator* alloc)
{
    FSerializedTexture adaptor(alloc);
    adaptor.magic = source.magic;
    adaptor.header = source.header;
    adaptor.header10 = source.header10;
    uint32_t const layers = adaptor.GetNumLayers();
    uint32_t const mips = adaptor.GetNumMips();
    adaptor.subresources.resize(static_cast<size_t>(layers) * mips);
    const unsigned char* base = source.bytes.data();
    for (uint32_t layer = 0; layer < layers; ++layer)
        for (uint32_t mip = 0; mip < mips; ++mip)
        {
            Span<unsigned char> sub = source.GetSubresource(mip, layer);
            FBlobRef ref{};
            ref.offset = static_cast<uint64_t>(sub.data() - base);
            ref.storedSize = sub.size_bytes();
            ref.decodedSize = sub.size_bytes();
            ref.codec = FBlobCodec::None;
            adaptor.subresources[adaptor.GetSubresourceIndex(layer, mip)] = ref;
        }
    return adaptor;
}

size_t GPUScene::Details::StageTextureSubresource(ImmediateUpload::UploadBatch* batch, FSerializedTexture const& source,
                                             RHITexture* texture, uint32_t layer, uint32_t mip,
                                             Vector<BlobCopyTask>& outWrites)
{
    CHECK(texture != nullptr);
    CHECK_MSG(source.IsValid(), "Serialized texture is invalid");

    FTextureHeader const& metadata = static_cast<FTextureHeader const&>(source);
    FBlobRef const& subresourceBlob = source.GetSubresourceBlob(layer, mip);
    size_t const subresourceSize = metadata.GetSubresourceSize(layer, mip);
    CHECK_MSG(subresourceBlob.decodedSize == subresourceSize,
              "Serialized texture subresource size mismatch: layer {}, mip {}, blob {}, expected {}", layer, mip,
              subresourceBlob.decodedSize, subresourceSize);

    uint32_t const alignment = GetTextureUploadAlignment(metadata);
    char* preflight = reinterpret_cast<char*>(AlignUp(reinterpret_cast<uintptr_t>(batch->ptr), alignment));
    if (preflight >= batch->end || static_cast<size_t>(batch->end - preflight) < subresourceSize)
        return 0;

    CHECK(batch->Align(alignment));
    RHIExtent3D const mipExtent = metadata.GetMipExtent(mip);
    char* ptr = batch->Upload(
        texture, subresourceSize,
        {.aspect = RHITextureAspectFlagBits::Color, .mipLevel = mip, .baseArrayLayer = layer, .layerCount = 1},
        {0, 0, 0}, mipExtent);
    CHECK(ptr != nullptr);
    outWrites.push_back({subresourceBlob, ptr, subresourceSize});
    return subresourceSize;
}

GPUScene::Result GPUScene::Details::Upload(FBlobDeserializer* blobs, FSerializedTexture const& source,
                                      TextureHandle& outTextureIndex, const char* debugName, bool pinned)
{
    CHECK(blobs != nullptr);
    if (!source.IsValid())
        return Result::InvalidInput;
    FTextureHeader const& metadata = static_cast<FTextureHeader const&>(source);
    bool const is3D = IsTexture3DView(metadata.GetViewDimension());
    auto texture = mDevice->CreateTexture(metadata.GetDesc());
    if (debugName)
        texture->DebugSetObjectName(debugName);
    auto view = texture->CreateTextureView(
        {.format = metadata.GetFormat(),
         .dimension = metadata.GetViewDimension(),
         .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, metadata.GetNumMips(), 0,
                                                     texture->mDesc.arrayLayers)});
    PendingTextureUpload pending;
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        BindlessPool& pool = TexturePool(is3D);
        Vector<Texture>& slots = TextureSlots(is3D);
        if (!outTextureIndex.IsValid())
        {
            uint32_t slot = pool.Allocate(std::move(texture), std::move(view));
            if (slot >= slots.size())
                slots.resize(slot + 1);
            slots[slot].live = true;
            slots[slot].pinned = pinned;
            slots[slot].resident = false;
            outTextureIndex = {slot, slots[slot].version, is3D};
        }
        else
        {
            CHECK_MSG(outTextureIndex.is3D == is3D && outTextureIndex.index < slots.size() &&
                          slots[outTextureIndex.index].live &&
                          slots[outTextureIndex.index].version == outTextureIndex.version,
                      "Upload in-place update on a stale texture handle (slot {}, version {})", outTextureIndex.index,
                      outTextureIndex.version);
            slots[outTextureIndex.index].pinned = pinned;
            slots[outTextureIndex.index].resident = false; // re-upload: not Ready until the drain completes
            pool.Update(outTextureIndex.index, std::move(texture), std::move(view));
        }
        pending = {.index = outTextureIndex.index, .blobs = *blobs, .source = &source};
    }
    EnqueueUpload(mUploadTextureQueue, std::move(pending));
    return Result::InProgress;
}

GPUScene::Result GPUScene::Details::Upload(FTexture const& source, TextureHandle& outTextureIndex, const char* debugName,
                                      bool pinned)
{
    if (!source.IsValid())
        return Result::InvalidInput;
    FSerializedTexture adaptor = SerializedFromTexture(source, mAllocator);
    FBlobDeserializer blobs(Span<const unsigned char>(source.bytes.data(), source.bytes.size()));
    Result r = Upload(&blobs, adaptor, outTextureIndex, debugName, pinned);
    // Lifetime for the serialized blob must outlive the upload itself, so we can't really do this asynchronously within
    // this helper func. See also @ref FImportedMesh upload next, same thing here.
    // TODO: Just offer SerializedFromTexture, etc as public APIs...
    if (r != Result::InProgress)
        return r;
    Join();
    return Result::Ready;
}

GPUScene::Result GPUScene::Details::Query(TextureHandle texture) const
{
    Vector<Texture> const& slots = TextureSlots(texture.is3D);
    if (!texture.IsValid() || texture.index >= slots.size() || !slots[texture.index].live ||
        slots[texture.index].version != texture.version)
        return Result::InvalidHandle;
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    return slots[texture.index].resident ? Result::Ready : Result::InProgress;
}

GPUScene::Result GPUScene::Details::Allocate(RHITextureDesc const& sourceDesc, const char* debugName, TextureHandle& outHandle, bool isGpu)
{
    if (outHandle.IsValid())
        return Result::InvalidInput;
    if (sourceDesc.dimension == RHITextureDimension::E1D || sourceDesc.extent.x == 0 || sourceDesc.extent.y == 0 ||
        sourceDesc.extent.z == 0 || sourceDesc.mipLevels == 0 || sourceDesc.arrayLayers == 0 ||
        (isGpu && sourceDesc.mipLevels != 1))
        return Result::InvalidInput;
    if (isGpu && !(sourceDesc.usage & (RHITextureUsageBits::StorageImage | RHITextureUsageBits::RenderTarget)))
        return Result::InvalidInput;

    bool const is3D = IsTexture3DView(sourceDesc.dimension);
    RHITextureDesc desc = sourceDesc;
    desc.resource.shared |= isGpu;
    desc.usage |= RHITextureUsageBits::SampledImage;
    auto texture = mDevice->CreateTexture(desc);
    if (debugName)
        texture->DebugSetObjectName(debugName);
    auto view = texture->CreateTextureView(
        {.format = desc.format,
         .dimension = desc.dimension,
         .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, desc.mipLevels, 0,
                                                     desc.arrayLayers)});

    BindlessPool& pool = TexturePool(is3D);
    Vector<Texture>& slots = TextureSlots(is3D);
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    uint32_t const slot = pool.Allocate(std::move(texture), std::move(view));
    if (slot >= slots.size())
        slots.resize(slot + 1);
    Texture& state = slots[slot];
    uint32_t const version = state.version;
    state = Texture{};
    state.version = version;
    state.live = true;
    state.pinned = true; // Dynamic handles have no separate public free operation.
    state.resident = true;
    state.dynamicTexture = true;
    state.isGpu = isGpu;
    state.textureDesc = desc;
    if (isGpu && (desc.usage & RHITextureUsageBits::StorageImage))
        pool.UpdateStorageView(slot, pool.GetView(slot));
    mDynamicTextures.push_back(slot | (is3D ? 0x80000000u : 0u));
    outHandle = {slot, version, is3D};
    return Result::Ready;
}

void GPUScene::Details::FreeTextureSlot(bool is3D, uint32_t slot)
{
    Vector<Texture>& slots = TextureSlots(is3D);
    CHECK(slot < slots.size());
    Texture& s = slots[slot];
    if (!s.live)
        return;
    TexturePool(is3D).Free(slot); // releases the bindless binding + owned resource
    uint32_t const encoded = slot | (is3D ? 0x80000000u : 0u);
    for (size_t i = 0; i < mDynamicTextures.size(); ++i)
    {
        if (mDynamicTextures[i] == encoded)
        {
            mDynamicTextures[i] = mDynamicTextures.back();
            mDynamicTextures.pop_back();
            break;
        }
    }
    s.live = false;
    ++s.version; // invalidate outstanding handles to this slot
}

GPUScene::Result GPUScene::Details::UploadEnvironmentMap(FTexture const& source)
{
    uint32_t width = source.GetWidth();
    uint32_t height = source.GetHeight();
    Span<const unsigned char> data = source.GetSubresource(0, 0);
    const float4* pixels = reinterpret_cast<const float4*>(data.data());

    Vector<float> f(width * height, mAllocator);
    size_t const grain = std::max<size_t>(1u, height / std::max<size_t>(mJobs->GetMaxConcurrency() * 4u, 1u));
    mJobs->Wait(mJobs->ParallelFor("EnvLuminance", height, grain,
                                   [&](size_t begin, size_t end, JobContext&)
                                   {
                                       for (size_t y = begin; y < end; ++y)
                                       {
                                           float v = (static_cast<float>(y) + 0.5f) / height;
                                           float sinTheta = std::sin(pi<float>() * v);
                                           for (uint32_t x = 0; x < width; ++x)
                                           {
                                               float4 pixel = pixels[y * width + x];
                                               float luminance = max(pixel.x, max(pixel.y, pixel.z));
                                               f[y * width + x] = luminance * sinTheta;
                                           }
                                       }
                                   }));

    PiecewiseConstant2D cdf(f, width, height, mAllocator);
    owner.mEnvMapAverageRadiance = cdf.Int() * pi<float>() / 2.0f;

    auto UploadR32Texture = [this](Span<const float> values, uint32_t texWidth, uint32_t texHeight,
                                   TextureHandle& outTexture, const char* debugName) -> Result
    {
        FTexture texture(mAllocator);
        texture.Initialize(RHIResourceFormat::R32SignedFloat, RHITextureDimension::E2D, texWidth, texHeight);
        texture.bytes.resize(values.size_bytes());
        std::memcpy(texture.bytes.data(), values.data(), values.size_bytes());
        return Upload(texture, outTexture, debugName, true);
    };

    uint32_t marginalWidth = static_cast<uint32_t>(cdf.mMarginal->mCDF.size());
    if (Result r = UploadR32Texture(cdf.mMarginal->mCDF, marginalWidth, 1u, owner.mEnvMapMarginalCDFIndex,
                                    "Environment Map Marginal CDF");
        r != Result::Ready)
        return r;

    uint32_t conditionalWidth = static_cast<uint32_t>(cdf.mConditional[0]->mCDF.size());
    Vector<float> conditionalCDF(static_cast<size_t>(height) * conditionalWidth, mAllocator);

    for (uint32_t y = 0; y < height; ++y)
    {
        std::memcpy(conditionalCDF.data() + static_cast<size_t>(y) * conditionalWidth, cdf.mConditional[y]->mCDF.data(),
                    cdf.mConditional[y]->mCDF.size() * sizeof(float));
    }

    if (Result r = UploadR32Texture(conditionalCDF, conditionalWidth, height, owner.mEnvMapConditionalCDFIndex,
                                    "Environment Map Conditional CDF");
        r != Result::Ready)
        return r;

    float3 shCoeffs[9];
    PrefilterEnvmapSH9(source, shCoeffs, mJobs, mAllocator);
    for (int i = 0; i < 9; ++i)
        owner.mEnvSHCoeffs[static_cast<size_t>(i)] = shCoeffs[i];

    FTexture prefiltered = PrefilterEnvmapSpecular(source, mJobs, mAllocator);
    owner.mEnvMapPrefilteredMips = prefiltered.GetNumMips();
    if (Result r = Upload(prefiltered, owner.mEnvMapIndex, "Environment Map", true); r != Result::Ready)
        return r;

    LOG(GPUScene, LogDebug, "Environment map uploaded: {}x{} ({} prefilter mips)", source.GetWidth(),
        source.GetHeight(), owner.mEnvMapPrefilteredMips);
    return Result::Ready;
}

static RHITexture* ResolvePoolTexture(BindlessPool& pool, uint32_t index)
{
    if (index == UINT32_MAX)
        return nullptr;
    return pool.GetResource(index);
}

RHITexture* GPUScene::GetFoundationDefaultTexture2D() const
{
    return ResolvePoolTexture(const_cast<BindlessPool&>(mImpl->mTexture2DPool), mFoundationDefaultTexture2DIndex.index);
}

RHITexture* GPUScene::GetFoundationDefaultTexture2DFloat() const
{
    return ResolvePoolTexture(const_cast<BindlessPool&>(mImpl->mTexture2DPool),
                              mFoundationDefaultTexture2DFloatIndex.index);
}
