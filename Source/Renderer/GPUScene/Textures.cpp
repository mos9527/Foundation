#include "Details.hpp"
#include <Renderer/Precompute.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

BindlessPool& GPUScene::Details::SelectTexturePool(RHITextureDimension viewDimension)
{
    return TexturePool(ClassifyTexturePool(viewDimension));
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
                                          TextureHandle& outTextureIndex, const char* debugName, bool pinned,
                                          bool opaqueAlpha)
{
    CHECK(blobs != nullptr);
    if (!source.IsValid())
        return Result::InvalidInput;
    FTextureHeader const& metadata = static_cast<FTextureHeader const&>(source);
    TexturePoolKind const poolKind = ClassifyTexturePool(metadata.GetViewDimension());
    auto desc = metadata.GetDesc();
    desc.resource.userData = kTextureAllocationTag;
    auto texture = mDevice->CreateTexture(desc);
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
        BindlessPool& pool = TexturePool(poolKind);
        Vector<Texture>& slots = TextureSlots(poolKind);
        if (!outTextureIndex.IsValid())
        {
            uint32_t slot = pool.Allocate(std::move(texture), std::move(view));
            if (slot >= slots.size())
                slots.resize(slot + 1);
            slots[slot].live = true;
            outTextureIndex = {slot, slots[slot].version, poolKind};
        }
        else
        {
            CHECK_MSG(outTextureIndex.pool == poolKind && outTextureIndex.index < slots.size() &&
                          slots[outTextureIndex.index].live &&
                          slots[outTextureIndex.index].version == outTextureIndex.version,
                      "Upload in-place update on a stale texture handle (slot {}, version {})", outTextureIndex.index,
                      outTextureIndex.version);
            if (poolKind == TexturePoolKind::E2D) DropStream(outTextureIndex.index);
            pool.Update(outTextureIndex.index, std::move(texture), std::move(view));
        }
        auto& state = slots[outTextureIndex.index];
        state.pinned = pinned;
        state.resident = false;
        state.opaqueAlpha = opaqueAlpha;
        pending = {.index = outTextureIndex.index, .blobs = *blobs, .source = source};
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
    auto blobs = source.BlobReader();
    Result r = Upload(&blobs, adaptor, outTextureIndex, debugName, pinned);
    // This overload also accepts caller-owned pixel buffers and completes before they can be released.
    if (r != Result::InProgress)
        return r;
    Join();
    return Result::Ready;
}

GPUScene::Result GPUScene::Details::Query(TextureHandle texture) const
{
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    Vector<Texture> const& slots = TextureSlots(texture.pool);
    if (!texture.IsValid() || texture.index >= slots.size() || !slots[texture.index].live ||
        slots[texture.index].version != texture.version)
        return Result::InvalidHandle;
    return slots[texture.index].resident ? Result::Ready : Result::InProgress;
}

GPUScene::Result GPUScene::Details::Allocate(RHITextureDesc const& sourceDesc, const char* debugName, TextureHandle& outHandle, bool isGpu)
{
    if (outHandle.IsValid())
        return Result::InvalidInput;
    if (sourceDesc.dimension == RHITextureDimension::E1D || sourceDesc.extent.x == 0 || sourceDesc.extent.y == 0 ||
        sourceDesc.extent.z == 0 || sourceDesc.mipLevels == 0 || sourceDesc.arrayLayers == 0 ||
        (sourceDesc.dimension == RHITextureDimension::ECube &&
         (sourceDesc.extent.x != sourceDesc.extent.y || sourceDesc.extent.z != 1 || sourceDesc.arrayLayers != 6)) ||
        (isGpu && sourceDesc.mipLevels != 1))
        return Result::InvalidInput;
    if (isGpu && !(sourceDesc.usage & (RHITextureUsageBits::StorageImage | RHITextureUsageBits::RenderTarget)))
        return Result::InvalidInput;

    TexturePoolKind const poolKind = ClassifyTexturePool(sourceDesc.dimension);
    RHITextureDesc desc = sourceDesc;
    if (!desc.resource.userData)
        desc.resource.userData = kTextureAllocationTag;
    desc.resource.shared |= isGpu;
    desc.usage |= RHITextureUsageBits::SampledImage;
    if (!isGpu)
        desc.usage |= RHITextureUsageBits::TransferDestination;
    auto texture = mDevice->CreateTexture(desc);
    if (debugName)
        texture->DebugSetObjectName(debugName);
    auto view = texture->CreateTextureView(
        {.format = desc.format,
         .dimension = desc.dimension,
         .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, desc.mipLevels, 0,
                                                     desc.arrayLayers)});

    BindlessPool& pool = TexturePool(poolKind);
    Vector<Texture>& slots = TextureSlots(poolKind);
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
    {
        if (poolKind == TexturePoolKind::ECube)
        {
            state.storageView = pool.GetResource(slot)->CreateTextureView(
                {.format = desc.format,
                 .dimension = RHITextureDimension::E2DArray,
                 .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, desc.mipLevels, 0,
                                                             desc.arrayLayers)});
            pool.UpdateStorageView(slot, state.storageView.Get());
        }
        else
            pool.UpdateStorageView(slot, pool.GetView(slot));
    }
    mDynamicTextures.push_back(EncodeDynamicSlot(poolKind, slot));
    outHandle = {slot, version, poolKind};
    return Result::Ready;
}

void GPUScene::Details::FreeTextureSlot(TexturePoolKind poolKind, uint32_t slot)
{
    Vector<Texture>& slots = TextureSlots(poolKind);
    CHECK(slot < slots.size());
    Texture& s = slots[slot];
    if (!s.live)
        return;
    if (poolKind == TexturePoolKind::E2D) DropStream(slot);
    s.storageView.Reset();
    TexturePool(poolKind).Free(slot); // releases the bindless binding + owned resource
    uint32_t const encoded = EncodeDynamicSlot(poolKind, slot);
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
    FEnvironmentLighting lighting(mAllocator);
    PrepareEnvironmentMap(source, lighting, mJobs, mAllocator);
    const Pair<FTexture*, TextureHandle*> textures[] = {{&lighting.marginal, &owner.mEnvMapMarginalCDFIndex},
                                                        {&lighting.conditional, &owner.mEnvMapConditionalCDFIndex},
                                                        {&lighting.panorama, &owner.mEnvMapIndex},
                                                        {&lighting.specular, &owner.mEnvMapSpecularIndex}};
    for (auto [image, handle] : textures)
        if (auto result = Upload(*image, *handle, "Environment map", true); result != Result::Ready)
            return result;
    owner.SetEnvironmentLighting(owner.mEnvMapMarginalCDFIndex, owner.mEnvMapConditionalCDFIndex,
                                 owner.mEnvMapIndex, owner.mEnvMapSpecularIndex, lighting);
    return Result::Ready;
}

void GPUScene::SetEnvironmentLighting(TextureHandle marginal, TextureHandle conditional, TextureHandle panorama,
                                      TextureHandle specular, FEnvironmentLighting const& lighting, TextureHandle sky)
{
    mEnvMapMarginalCDFIndex = marginal;
    mEnvMapConditionalCDFIndex = conditional;
    mEnvMapIndex = panorama;
    mEnvMapSkyIndex = sky;
    mEnvRadianceScale = lighting.radianceScale;
    mEnvSkyAverageRadiance = sky.IsValid() ? lighting.skyAverageRadiance : lighting.averageRadiance;
    mEnvAverageColor = lighting.averageColor;
    mEnvMapSpecularIndex = specular;
    mEnvMapPrefilteredMips = specular.IsValid() ? lighting.specular.GetNumMips() : 0u;
    mEnvMapAverageRadiance = lighting.averageRadiance;
    mEnvSHCoeffs = lighting.sh;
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
