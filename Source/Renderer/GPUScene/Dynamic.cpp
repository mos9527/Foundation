#include "Details.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <numeric>

uint32_t GPUScene::Details::AllocateDynamicStaging(uint32_t size, uint32_t alignment)
{
    CHECK(alignment != 0);
    // Buffer copies need 4-byte offsets; image copies also need texel-block alignment.
    uint32_t const copyAlignment = std::lcm(4u, alignment);
    if (std::has_single_bit(copyAlignment))
        return mDynamicStaging.AllocateMore(size, copyAlignment).second;

    // RGB formats can require non-power-of-two alignment. Reserve padding, but align
    // the physical buffer offset, not the virtual offset (page bases may not align).
    CHECK_MSG(size <= UINT32_MAX - (copyAlignment - 1u), "Dynamic staging size exceeds the virtual byte address range");
    uint32_t const offset = mDynamicStaging.AllocateMore(size + copyAlignment - 1u, 4u).second;
    size_t const localOffset = mDynamicStaging.Resolve(offset).offset;
    uint32_t const padding = static_cast<uint32_t>((copyAlignment - localOffset % copyAlignment) % copyAlignment);
    return offset + padding;
}

void GPUScene::Details::BeginDynamicUpdate()
{
    CHECK_MSG(!mDynamicIsUpdate, "BeginDynamicUpdate called while a window is already open");
    CHECK_MSG(mDynamicUploadRegions.empty() && mDynamicTextureUploads.empty(),
              "BeginDynamicUpdate called before pending CPU updates were uploaded");
    mUploadRetirement.BeginEpoch();
    mDynamicStaging.BeginUpdate();
    mDynamicIsUpdate = true;
}

void GPUScene::Details::UpdateDynamicMeshGPU(GeometryHandle handle, bool updateVertices, bool updateIndices)
{
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicMeshGPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate "
              "window");
    Geometry* g = ResolveGeometry(handle);
    CHECK_MSG(g && g->dynamic && g->type == kGSInstanceTypeMesh,
              "UpdateDynamicMeshGPU on a non-dynamic mesh or invalid geometry handle");
    CHECK_MSG(g->isGpu, "UpdateDynamicMeshGPU called on CPU-authored geometry");
    CHECK_MSG(updateVertices || updateIndices, "UpdateDynamicMeshGPU requires at least one updated range");
    g->MarkStreams(updateVertices, updateIndices);
    g->dirty = true;
    g->dynamicIndicesDirty |= updateIndices;
}

void GPUScene::Details::UpdateDynamicCurveGPU(GeometryHandle handle, bool updateVertices, bool updateIndices, bool updateLeaves)
{
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicCurveGPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate window");
    Geometry* g = ResolveGeometry(handle);
    CHECK_MSG(g && g->dynamic && g->type == kGSInstanceTypeCurve,
              "UpdateDynamicCurveGPU on a non-dynamic curve or invalid geometry handle");
    CHECK_MSG(g->isGpu, "UpdateDynamicCurveGPU called on CPU-authored geometry");
    CHECK_MSG(updateVertices || updateIndices || updateLeaves,
              "UpdateDynamicCurveGPU requires at least one updated range");
    g->MarkStreams(updateVertices, updateIndices, updateLeaves);
    g->dirty = true;
    g->dynamicIndicesDirty |= updateIndices;
}

void GPUScene::Details::UpdateDynamicMeshCPU(GeometryHandle handle, Span<const FDynamicVertex> vertices,
                                        Span<const uint32_t> indices)
{
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicMeshCPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate "
              "window");
    Geometry* g = ResolveGeometry(handle);
    CHECK_MSG(g && g->dynamic && g->type == kGSInstanceTypeMesh,
              "UpdateDynamicMeshCPU on a non-dynamic mesh or invalid geometry handle");
    CHECK_MSG(!g->isGpu, "CPU-authored UpdateDynamicMeshCPU called on GPU-authored geometry");
    CHECK_MSG(!vertices.empty() || !indices.empty(), "UpdateDynamicMeshCPU requires at least one updated range");
    CHECK_MSG(vertices.empty() || vertices.size() == g->mesh.vertices.count,
              "Dynamic vertex update has {} vertices; expected {}", vertices.size(), g->mesh.vertices.count);
    CHECK_MSG(indices.empty() || indices.size() == g->mesh.indices.count,
              "Dynamic index update has {} indices; expected {}", indices.size(), g->mesh.indices.count);

    if (!vertices.empty())
    {
        uint32_t const size = static_cast<uint32_t>(vertices.size_bytes());
        uint32_t const srcOffset = AllocateDynamicStaging(size, alignof(FDynamicVertex));
        std::memcpy(mDynamicStaging.Mapped(srcOffset), vertices.data(), size);
        mDynamicUploadRegions.push_back({.srcOffset = srcOffset, .dstOffset = g->mesh.vertices.offset, .size = size});
    }
    if (!indices.empty())
    {
        uint32_t const size = static_cast<uint32_t>(indices.size_bytes());
        uint32_t const srcOffset = AllocateDynamicStaging(size, alignof(uint32_t));
        std::memcpy(mDynamicStaging.Mapped(srcOffset), indices.data(), size);
        mDynamicUploadRegions.push_back({.srcOffset = srcOffset, .dstOffset = g->mesh.indices.offset, .size = size});
        g->dynamicIndicesDirty = true;
    }
    g->MarkStreams(!vertices.empty(), !indices.empty());
    g->dirty = true;
}

void GPUScene::Details::UpdateDynamicCurveCPU(GeometryHandle handle, Span<const FCurveDOTSVertex> vertices,
                                         Span<const uint32_t> indices, Span<const FCurveLeaf> leaves)
{
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicCurveCPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate window");
    Geometry* g = ResolveGeometry(handle);
    CHECK_MSG(g && g->dynamic && g->type == kGSInstanceTypeCurve,
              "UpdateDynamicCurveCPU on a non-dynamic curve or invalid geometry handle");
    CHECK_MSG(!g->isGpu, "CPU-authored UpdateDynamicCurveCPU called on GPU-authored geometry");
    CHECK_MSG(!vertices.empty() || !indices.empty() || !leaves.empty(),
              "UpdateDynamicCurveCPU requires at least one updated range");
    CHECK_MSG(vertices.empty() || vertices.size() == g->curve.vertices.count,
              "Dynamic curve vertex update has {} vertices; expected {}", vertices.size(), g->curve.vertices.count);
    CHECK_MSG(indices.empty() || indices.size() == g->curve.indices.count,
              "Dynamic curve index update has {} indices; expected {}", indices.size(), g->curve.indices.count);
    CHECK_MSG(leaves.empty() || leaves.size() == g->curve.leaves.count,
              "Dynamic curve leaf update has {} leaves; expected {}", leaves.size(), g->curve.leaves.count);

    if (!vertices.empty())
    {
        uint32_t const size = static_cast<uint32_t>(vertices.size_bytes());
        uint32_t const srcOffset = AllocateDynamicStaging(size, alignof(FCurveDOTSVertex));
        std::memcpy(mDynamicStaging.Mapped(srcOffset), vertices.data(), size);
        mDynamicUploadRegions.push_back({.srcOffset = srcOffset, .dstOffset = g->curve.vertices.offset, .size = size});
    }
    if (!indices.empty())
    {
        uint32_t const size = static_cast<uint32_t>(indices.size_bytes());
        uint32_t const srcOffset = AllocateDynamicStaging(size, alignof(uint32_t));
        std::memcpy(mDynamicStaging.Mapped(srcOffset), indices.data(), size);
        mDynamicUploadRegions.push_back({.srcOffset = srcOffset, .dstOffset = g->curve.indices.offset, .size = size});
        g->dynamicIndicesDirty = true;
    }
    if (!leaves.empty())
    {
        uint32_t const size = static_cast<uint32_t>(leaves.size_bytes());
        uint32_t const srcOffset = AllocateDynamicStaging(size, alignof(FCurveLeaf));
        std::memcpy(mDynamicStaging.Mapped(srcOffset), leaves.data(), size);
        mDynamicUploadRegions.push_back({.srcOffset = srcOffset, .dstOffset = g->curve.leaves.offset, .size = size});
    }
    g->MarkStreams(!vertices.empty(), !indices.empty(), !leaves.empty());
    g->dirty = true;
}

void GPUScene::Details::UpdateDynamicTextureCPU(TextureHandle handle, FTexture const& source)
{
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicTextureCPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate window");
    Vector<Texture>& slots = TextureSlots(handle.pool);
    CHECK_MSG(handle.IsValid() && handle.index < slots.size() && slots[handle.index].live &&
                  slots[handle.index].version == handle.version,
              "UpdateDynamicTextureCPU on an invalid texture handle");
    Texture& state = slots[handle.index];
    CHECK_MSG(state.dynamicTexture, "UpdateDynamicTextureCPU requires a dynamically allocated texture");
    CHECK_MSG(!state.isGpu, "CPU-authored UpdateDynamicTextureCPU called on GPU-authored texture");
    CHECK_MSG(source.IsValid(), "UpdateDynamicTextureCPU source texture is invalid");
    RHITextureDesc const sourceDesc = source.GetDesc();
    CHECK_MSG(sourceDesc.dimension == state.textureDesc.dimension && sourceDesc.format == state.textureDesc.format &&
                  sourceDesc.extent.x == state.textureDesc.extent.x && sourceDesc.extent.y == state.textureDesc.extent.y &&
                  sourceDesc.extent.z == state.textureDesc.extent.z && sourceDesc.mipLevels == state.textureDesc.mipLevels &&
                  sourceDesc.arrayLayers == state.textureDesc.arrayLayers,
              "UpdateDynamicTextureCPU source description does not match the allocated texture");

    BindlessPool& pool = TexturePool(handle.pool);
    RHITexture* texture = pool.GetResource(handle.index);
    CHECK(texture);
    uint32_t const alignment = GetTextureUploadLayout(source).blockBytes;
    for (uint32_t layer = 0; layer < source.GetNumLayers(); ++layer)
    {
        for (uint32_t mip = 0; mip < source.GetNumMips(); ++mip)
        {
            auto subresource = source.GetSubresource(mip, layer);
            CHECK_MSG(subresource.size() <= UINT32_MAX, "Texture upload exceeds the virtual byte address range");
            uint32_t const srcOffset = AllocateDynamicStaging(static_cast<uint32_t>(subresource.size()), alignment);
            std::memcpy(mDynamicStaging.Mapped(srcOffset), subresource.data(), subresource.size());
            auto src = mDynamicStaging.Resolve(srcOffset);
            mDynamicTextureUploads.push_back(
                {texture, src.buffer, state.initialized,
                 {.srcBufferOffset = static_cast<uint32_t>(src.offset),
                  .dstLayer = {.aspect = RHITextureAspectFlagBits::Color,
                               .mipLevel = mip,
                               .baseArrayLayer = layer,
                               .layerCount = 1},
                  .extent = source.GetMipExtent(mip)}});
        }
    }
    state.initialized = true;
}

uint32_t GPUScene::Details::UpdateDynamicTextureGPU(TextureHandle handle, GPUScene::DynamicTextureGPUAccess access)
{
    CHECK_MSG(mDynamicIsUpdate,
              "UpdateDynamicTextureGPU must be called inside a BeginDynamicUpdate / EndDynamicUpdate window");
    Vector<Texture>& slots = TextureSlots(handle.pool);
    CHECK_MSG(handle.IsValid() && handle.index < slots.size() && slots[handle.index].live &&
                  slots[handle.index].version == handle.version,
              "UpdateDynamicTextureGPU on an invalid texture handle");
    Texture& state = slots[handle.index];
    CHECK_MSG(state.dynamicTexture, "UpdateDynamicTextureGPU requires a dynamically allocated texture");
    CHECK_MSG(state.isGpu, "UpdateDynamicTextureGPU called on CPU-authored texture");
    CHECK_MSG(access != GPUScene::DynamicTextureGPUAccess::RTV || handle.pool != TexturePoolKind::E3D,
              "RTV updates only support 2D and cubemap textures");
    RHITextureUsage const requiredUsage = access == GPUScene::DynamicTextureGPUAccess::UAV
        ? RHITextureUsageBits::StorageImage
        : RHITextureUsageBits::RenderTarget;
    CHECK_MSG(state.textureDesc.usage & requiredUsage, "Dynamic texture does not support the requested GPU access");
    uint32_t const encodedSlot = EncodeDynamicSlot(handle.pool, handle.index);
    auto const existing = std::find_if(mDynamicTextureGPUUpdates.begin(), mDynamicTextureGPUUpdates.end(),
                                       [encodedSlot](DynamicTextureGPUUpdate const& update)
                                       { return update.encodedSlot == encodedSlot; });
    CHECK_MSG(existing == mDynamicTextureGPUUpdates.end() || existing->access == access,
              "A dynamic texture cannot be updated through UAV and RTV access in the same update window");
    if (existing == mDynamicTextureGPUUpdates.end())
        mDynamicTextureGPUUpdates.push_back({encodedSlot, access});
    return handle.index;
}

void GPUScene::Details::EndDynamicUpdate()
{
    CHECK_MSG(mDynamicIsUpdate, "EndDynamicUpdate called without a matching BeginDynamicUpdate");
    bool invalidate = !mDynamicTextureUploads.empty() || !mDynamicTextureGPUUpdates.empty();
    for (uint32_t slot : mDynamicGeometries)
    {
        Geometry& g = mGeometry[slot];
        bool const tracked = g.mesh.historyOffset != UINT32_MAX || g.curve.historyOffset != UINT32_MAX;
        invalidate |= g.historyDiscontinuous || (g.pendingStreams && (!tracked || !g.HasCompletePose()));
        if (!tracked)
            g.pendingStreams = 0;
    }
    if (invalidate)
        ++mDynamicHistoryRevision;
    mDynamicIsUpdate = false;
}

void GPUScene::Details::UploadDynamicGeometryCPU(RHICommandList* cmd)
{
    std::lock_guard<Mutex> residencyLock(mUploadStateMutex);
    CHECK_MSG(!mDynamicIsUpdate,
              "UploadDynamicGeometryCPU recorded while a dynamic update is still in progress "
              "(call EndDynamicUpdate before the upload pass)");
    CHECK(cmd);
    if (mDynamicGeometries.empty())
        return;

    for (uint32_t slot : mDynamicGeometries)
    {
        Geometry& g = mGeometry[slot];
        if (!g.live || !g.dynamic)
            continue;
        if (g.uploadHeader)
        {
            auto dst = mDynamicPrimitive->Resolve(g.offset);
            if (g.type == kGSInstanceTypeCurve)
                cmd->UpdateBuffer(dst.buffer, dst.offset, AsBytes(AsSpan(g.curve)));
            else
                cmd->UpdateBuffer(dst.buffer, dst.offset, AsBytes(AsSpan(g.mesh)));
            g.uploadHeader = false;
        }
    }
    for (auto const& upload : mDynamicUploadRegions)
    {
        auto src = mDynamicStaging.Resolve(static_cast<uint32_t>(upload.srcOffset), upload.size);
        auto dst = mDynamicPrimitive->Resolve(static_cast<uint32_t>(upload.dstOffset), upload.size);
        RHICommandList::CopyBufferRegion region{.srcOffset = src.offset, .dstOffset = dst.offset, .size = upload.size};
        cmd->CopyBuffer(src.buffer, dst.buffer, {&region, 1});
    }
    mDynamicUploadRegions.clear();
}

void GPUScene::Details::UploadDynamicTexturesCPU(RHICommandList* cmd)
{
    CHECK_MSG(!mDynamicIsUpdate,
              "UploadDynamicTexturesCPU recorded while a dynamic update is still in progress "
              "(call EndDynamicUpdate before the upload pass)");
    CHECK(cmd);
    CopyTextureUploads(cmd, mDynamicTextureUploads);
}

void GPUScene::Details::CopyTextureUploads(RHICommandList* cmd, Vector<DynamicTextureUpload>& uploads)
{
    if (uploads.empty())
        return;

    Vector<RHITexture*> transitioned(mAllocator);
    for (DynamicTextureUpload const& upload : uploads)
    {
        if (std::find(transitioned.begin(), transitioned.end(), upload.texture) == transitioned.end())
        {
            transitioned.push_back(upload.texture);
            cmd->BeginTransition();
            cmd->SetImageTransition(
                upload.texture,
                {.srcAccess = upload.initialized ? RHIResourceAccessBits::ShaderRead : RHIResourceAccessBits{},
                 .dstAccess = RHIResourceAccessBits::TransferWrite,
                 .srcStage = upload.initialized
                     ? RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader |
                         RHIPipelineStageBits::RayTracingShader
                     : RHIPipelineStageBits::TopOfPipe,
                 .dstStage = RHIPipelineStageBits::Transfer,
                 .srcImgLayout = upload.initialized ? RHITextureLayout::ShaderReadOnly : RHITextureLayout::Undefined,
                 .dstImgLayout = RHITextureLayout::TransferDst,
                 .srcImgRange = RHITextureSubresourceRange::Create(
                     RHITextureAspectFlagBits::Color, 0, upload.texture->mDesc.mipLevels, 0,
                     upload.texture->mDesc.arrayLayers)});
            cmd->EndTransition();
        }
    }
    for (DynamicTextureUpload const& upload : uploads)
    {
        cmd->CopyBufferToImage(upload.staging, upload.texture, RHITextureLayout::TransferDst, {&upload.region, 1});
    }
    for (RHITexture* texture : transitioned)
    {
        cmd->BeginTransition();
        cmd->SetImageTransition(
            texture,
            {.srcAccess = RHIResourceAccessBits::TransferWrite,
             .dstAccess = RHIResourceAccessBits::ShaderRead,
             .srcStage = RHIPipelineStageBits::Transfer,
             .dstStage = RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader |
                 RHIPipelineStageBits::RayTracingShader,
             .srcImgLayout = RHITextureLayout::TransferDst,
             .dstImgLayout = RHITextureLayout::ShaderReadOnly,
             .srcImgRange = RHITextureSubresourceRange::Create(
                 RHITextureAspectFlagBits::Color, 0, texture->mDesc.mipLevels, 0, texture->mDesc.arrayLayers)});
        cmd->EndTransition();
    }
    uploads.clear();
}

void GPUScene::Details::BeginDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind targetPool,
                                               GPUScene::DynamicTextureGPUAccess access)
{
    CHECK(cmd);
    if (mDynamicTextureGPUUpdates.empty())
        return;
    CHECK_MSG(!mDynamicIsUpdate,
              "BeginDynamicTextureGPU must be recorded after EndDynamicUpdate");
    for (DynamicTextureGPUUpdate const& update : mDynamicTextureGPUUpdates)
    {
        if (update.access != access)
            continue;
        uint32_t const encoded = update.encodedSlot;
        if (DecodeDynamicPool(encoded) != targetPool)
            continue;
        uint32_t const slot = DecodeDynamicIndex(encoded);
        Vector<Texture> const& slots = TextureSlots(targetPool);
        CHECK_MSG(slot < slots.size() && slots[slot].live && slots[slot].dynamicTexture,
                  "Dynamic GPU texture slot {} is no longer valid", slot);
        Texture const& state = slots[slot];
        RHITextureUsage const requiredUsage = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHITextureUsageBits::StorageImage
            : RHITextureUsageBits::RenderTarget;
        CHECK_MSG(state.textureDesc.usage & requiredUsage,
                  "Dynamic GPU texture slot {} does not support the requested write access", slot);
        RHITexture* texture = TexturePool(targetPool).GetResource(slot);
        CHECK(texture);
        RHIResourceAccess const writeAccess = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHIResourceAccessBits::ShaderWrite
            : RHIResourceAccessBits::RenderTargetWrite;
        RHIPipelineStage const writeStage = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHIPipelineStageBits::ComputeShader
            : RHIPipelineStageBits::RenderTargetOutput;
        RHITextureLayout const writeLayout = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHITextureLayout::General
            : RHITextureLayout::RenderTarget;
        cmd->BeginTransition();
        cmd->SetImageTransition(
            texture,
            {.srcAccess = state.initialized ? RHIResourceAccessBits::ShaderRead : RHIResourceAccessBits{},
             .dstAccess = writeAccess,
             .srcStage = state.initialized
                 ? RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader |
                     RHIPipelineStageBits::RayTracingShader
                 : RHIPipelineStageBits::TopOfPipe,
             .dstStage = writeStage,
             .srcImgLayout = state.initialized ? RHITextureLayout::ShaderReadOnly : RHITextureLayout::Undefined,
             .dstImgLayout = writeLayout,
             .srcImgRange = RHITextureSubresourceRange::Create(
                 RHITextureAspectFlagBits::Color, 0, state.textureDesc.mipLevels, 0, state.textureDesc.arrayLayers)});
        cmd->EndTransition();
    }
}

void GPUScene::Details::EndDynamicTextureGPU(RHICommandList* cmd, TexturePoolKind targetPool,
                                             GPUScene::DynamicTextureGPUAccess access)
{
    CHECK(cmd);
    if (mDynamicTextureGPUUpdates.empty())
        return;
    for (DynamicTextureGPUUpdate const& update : mDynamicTextureGPUUpdates)
    {
        if (update.access != access)
            continue;
        uint32_t const encoded = update.encodedSlot;
        if (DecodeDynamicPool(encoded) != targetPool)
            continue;
        uint32_t const slot = DecodeDynamicIndex(encoded);
        Vector<Texture>& slots = TextureSlots(targetPool);
        CHECK_MSG(slot < slots.size() && slots[slot].live && slots[slot].dynamicTexture,
                  "Dynamic GPU texture slot {} is no longer valid", slot);
        Texture& state = slots[slot];
        RHIResourceAccess const writeAccess = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHIResourceAccessBits::ShaderWrite
            : RHIResourceAccessBits::RenderTargetWrite;
        RHIPipelineStage const writeStage = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHIPipelineStageBits::ComputeShader
            : RHIPipelineStageBits::RenderTargetOutput;
        RHITextureLayout const writeLayout = access == GPUScene::DynamicTextureGPUAccess::UAV
            ? RHITextureLayout::General
            : RHITextureLayout::RenderTarget;
        RHITexture* texture = TexturePool(targetPool).GetResource(slot);
        CHECK(texture);
        cmd->BeginTransition();
        cmd->SetImageTransition(
            texture,
            {.srcAccess = writeAccess,
             .dstAccess = RHIResourceAccessBits::ShaderRead,
             .srcStage = writeStage,
             .dstStage = RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader |
                 RHIPipelineStageBits::RayTracingShader,
             .srcImgLayout = writeLayout,
             .dstImgLayout = RHITextureLayout::ShaderReadOnly,
             .srcImgRange = RHITextureSubresourceRange::Create(
                 RHITextureAspectFlagBits::Color, 0, state.textureDesc.mipLevels, 0, state.textureDesc.arrayLayers)});
        cmd->EndTransition();
        state.initialized = true;
    }
    auto first = std::remove_if(mDynamicTextureGPUUpdates.begin(), mDynamicTextureGPUUpdates.end(),
                                [targetPool, access](DynamicTextureGPUUpdate const& update)
                                {
                                    return update.access == access &&
                                        DecodeDynamicPool(update.encodedSlot) == targetPool;
                                });
    mDynamicTextureGPUUpdates.erase(first, mDynamicTextureGPUUpdates.end());
}

RHITexture* GPUScene::Details::ResolveDynamicTextureGPU(TextureHandle handle, RHITextureUsage requiredUsage)
{
    CHECK_MSG(handle.pool != TexturePoolKind::E3D, "Render-to-texture only supports 2D and cubemap textures");
    Vector<Texture> const& slots = TextureSlots(handle.pool);
    CHECK_MSG(handle.IsValid() && handle.index < slots.size() && slots[handle.index].live &&
                  slots[handle.index].version == handle.version,
              "ResolveDynamicTextureGPU on an invalid texture handle");
    Texture const& state = slots[handle.index];
    CHECK_MSG(state.dynamicTexture && state.isGpu, "ResolveDynamicTextureGPU requires a dynamic GPU texture");
    CHECK_MSG(state.textureDesc.usage & requiredUsage, "Dynamic GPU texture does not support the required usage");
    return TexturePool(handle.pool).GetResource(handle.index);
}

void GPUScene::Details::CompleteDynamicTextureGPU(TextureHandle handle, GPUScene::DynamicTextureGPUAccess access)
{
    Vector<Texture>& slots = TextureSlots(handle.pool);
    CHECK_MSG(handle.IsValid() && handle.index < slots.size() && slots[handle.index].live &&
                  slots[handle.index].version == handle.version,
              "CompleteDynamicTextureGPU on an invalid texture handle");
    uint32_t const encodedSlot = EncodeDynamicSlot(handle.pool, handle.index);
    auto const update = std::find_if(mDynamicTextureGPUUpdates.begin(), mDynamicTextureGPUUpdates.end(),
                                     [encodedSlot, access](DynamicTextureGPUUpdate const& candidate)
                                     { return candidate.encodedSlot == encodedSlot && candidate.access == access; });
    CHECK_MSG(update != mDynamicTextureGPUUpdates.end(), "Dynamic GPU texture was not marked for this update pass");
    slots[handle.index].initialized = true;
    mDynamicTextureGPUUpdates.erase(update);
}
