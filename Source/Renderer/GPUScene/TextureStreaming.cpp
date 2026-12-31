/**
 * @file
 * @brief GPU feedback and mip residency for scene textures.
 * @note References:
 *  - Xu et al., Residual Path Integrals for Re-rendering, for comparison with progressive accumulation
 *    - https://bingxu.tech/projects/2024_residual/page.html
 *  - OptiX Toolkit demand loading
 *    - https://github.com/NVIDIA/optix-toolkit/tree/master/DemandLoading
 *  - DirectX sampler feedback and SPIR-V texture footprints
 *    - https://microsoft.github.io/DirectX-Specs/d3d/SamplerFeedback.html
 *    - https://github.khronos.org/SPIRV-Registry/extensions/NV/SPV_NV_shader_image_footprint.html
 *  - The Design and Evolution of Disney's Hyperion Renderer
 *    - https://www.yiningkarlli.com/projects/hyperiondesign.html
 */

#include "Details.hpp"
#include <algorithm>
#include <cstring>

namespace
{
constexpr size_t MiB = 1ull << 20;
constexpr uint32_t holdCycles = 16;

struct MaterialMipRow
{
    uint32_t physical, width, height, range;
};
static_assert(sizeof(MaterialMipRow) == 16);

RHITextureDesc MipChainDesc(FSerializedTexture const& source, uint32_t first)
{
    auto desc = source.GetDesc();
    desc.resource.userData = GPUScene::kTextureAllocationTag;
    desc.extent = source.GetMipExtent(first);
    desc.mipLevels -= first;
    return desc;
}

RHIPipelineStage MaterialStages(RHIDevice* device)
{
    RHIPipelineStage stages = RHIPipelineStageBits::AllGraphics | RHIPipelineStageBits::ComputeShader;
    if (device->GetCapabilities().raytracingPipeline) stages |= RHIPipelineStageBits::RayTracingShader;
    return stages;
}

void ChangeLayout(RHICommandList* cmd, RHITexture* image, RHIPipelineStage shaders, bool ready)
{
    auto range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, image->mDesc.mipLevels, 0, 1);
    cmd->BeginTransition().SetImageTransition(image, {
        .srcAccess = ready ? RHIResourceAccess(RHIResourceAccessBits::TransferWrite) : RHIResourceAccess{},
        .dstAccess = ready ? RHIResourceAccessBits::ShaderRead : RHIResourceAccessBits::TransferWrite,
        .srcStage = ready ? RHIPipelineStageBits::Transfer : RHIPipelineStageBits::TopOfPipe,
        .dstStage = ready ? shaders : RHIPipelineStage(RHIPipelineStageBits::Transfer),
        .srcImgLayout = ready ? RHITextureLayout::TransferDst : RHITextureLayout::Undefined,
        .dstImgLayout = ready ? RHITextureLayout::ShaderReadOnly : RHITextureLayout::TransferDst,
        .srcImgRange = range}).EndTransition();
}
}

GPUScene::Result GPUScene::UploadMaterialTexture(FBlobDeserializer& blobs, FSerializedTexture const& source,
                                                TextureHandle& handle, const char* name, bool opaqueAlpha)
{
    if (!source.IsValid()) return Result::InvalidInput;
    uint32_t tail = 0;
    while (tail + 1 < source.GetNumMips() &&
           std::max(source.GetMipExtent(tail).x, source.GetMipExtent(tail).y) > kMaterialMipTailExtent)
        ++tail;
    if (!tail || !blobs.backing || handle.IsValid() || source.GetViewDimension() != RHITextureDimension::E2D ||
        source.GetNumLayers() != 1 || std::any_of(source.subresources.begin(), source.subresources.end(),
            [](FBlobRef const& ref) { return ref.codec != FBlobCodec::None; }))
        return mImpl->Upload(&blobs, source, handle, name, false, opaqueAlpha);

    FSerializedTexture coarse = source;
    auto extent = source.GetMipExtent(tail);
    coarse.header.width = extent.x;
    coarse.header.height = extent.y;
    coarse.header.mipMapCount = source.GetNumMips() - tail;
    coarse.subresources.assign(source.subresources.begin() + tail, source.subresources.end());
    auto result = mImpl->Upload(&blobs, coarse, handle, name, false, opaqueAlpha);
    if (result == Result::InProgress)
    {
        std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
        auto const& slot = mImpl->mTexture2DSlots[handle.index];
        if (!slot.live || slot.version != handle.version) return Result::InvalidHandle;
        if (!mImpl->textureRetirement)
            mImpl->textureRetirement = ConstructUnique<GPUSceneBuffers::Retirement>(mImpl->mAllocator, mImpl->mDevice, mImpl->mAllocator);
        auto bytes = mImpl->mTexture2DPool.GetResource(handle.index)->GetAllocationSize();
        mImpl->streams.emplace(handle.index, Details::StreamTexture{blobs, source, handle.version, tail, tail,
            handle.index, tail, 0, 0, 0, bytes, 0});
        mImpl->fixedTextureFailure.reset();
        mImpl->streamDirty = true;
    }
    return result;
}

void GPUScene::Details::DropStream(uint32_t id)
{
    auto it = streams.find(id);
    if (it == streams.end()) return;
    textureRetirement->BeginEpoch();
    RetireDetail(id, it->second);
    if (mipUpload && mipUpload->logical == id)
        mipUpload->cancelled = true; // outstanding transfer owns its physical image until completion
    streams.erase(it);
    fixedTextureFailure.reset();
    streamDirty = true;
}

GPUScene::TextureStreamingStats GPUScene::Details::TextureStats() const
{
    auto stats = streamStats;
    stats.textures = uint32_t(streams.size());
    for (auto const& [id, texture] : streams)
    {
        stats.resident += texture.tailBytes + texture.detailBytes;
        stats.tailsOnly += texture.physical == id;
    }
    for (auto const& image : retiredImages)
        stats.retiring += image.bytes;
    if (mipUpload)
        stats.pending = mipUpload->bytes;
    return stats;
}

void GPUScene::Details::ReadFeedback(TextureFrame& frame)
{
    if (!frame.feedback || frame.serial < firstAutoFrame) return;
    ++feedbackCycle;
    ++streamStats.feedbackFrames;
    auto const* primary = frame.host->Map<uint32_t>() + 4 * frame.count;
    auto const* secondary = primary + frame.count;
    for (auto& [id, texture] : streams)
    {
        if (id >= frame.count || frame.generations[id] != texture.generation)
            continue;
        if (secondary[id] != UINT32_MAX)
        {
            ++streamStats.secondaryReports;
            texture.secondaryHits = feedbackCycle - texture.lastSecondary <= holdCycles ? texture.secondaryHits + 1 : 1;
            texture.lastSecondary = feedbackCycle;
            texture.secondaryMip = secondary[id];
        }
        if (primary[id] != UINT32_MAX)
        {
            ++streamStats.primaryReports;
            texture.lastPrimary = feedbackCycle;
            texture.primaryMip = primary[id];
        }
        bool recentlyPrimary = texture.lastPrimary && feedbackCycle - texture.lastPrimary <= holdCycles;
        bool recentlySecondary = texture.secondaryHits >= 2 && feedbackCycle - texture.lastSecondary <= holdCycles;
        uint32_t wanted = recentlyPrimary ? texture.primaryMip : texture.tail;
        if (recentlySecondary) wanted = std::min(wanted, texture.secondaryMip);
        texture.wanted = recentlyPrimary || recentlySecondary
            ? uint32_t(std::clamp(int(wanted) + std::clamp(owner.textureStreaming.detailBias, -31, 31), 0, int(texture.tail)))
            : texture.tail;
    }
}

void GPUScene::Details::RetireDetail(uint32_t id, StreamTexture& texture)
{
    if (texture.physical == id) return;
    retiredImages.push_back({texture.physical, texture.detailBytes, textureRetirement->Checkpoint()});
    texture.physical = id;
    texture.first = texture.tail;
    texture.detailBytes = 0;
    streamDirty = true;
}

String GPUScene::Details::FixedTextureBudgetError()
{
    auto const& settings = owner.textureStreaming;
    if (fixedTextureFailure)
    {
        if (fixedTextureFailure->mip == settings.fixedMip && fixedTextureFailure->budgetMiB == settings.budgetMiB)
            return fixedTextureFailure->message;
        fixedTextureFailure.reset();
    }
    if (FixedMipReady()) return {};
    const size_t budgetMiB = std::max(settings.budgetMiB, 1u);
    size_t total = 0;
    for (auto& [id, texture] : streams)
    {
        total += texture.tailBytes; // The fallback stays allocated alongside any other mip chain.
        const uint32_t first = std::min(settings.fixedMip, texture.source.GetNumMips() - 1);
        if (first == texture.tail) continue;
        auto& bytes = texture.allocationBytes[first];
        if (first == texture.first) bytes = texture.detailBytes;
        else if (!bytes) bytes = mDevice->GetTextureAllocationSize(MipChainDesc(texture.source, first));
        if (!bytes) return Format("Could not query GPU memory for Bake Mip Level {}.", settings.fixedMip);
        total += bytes;
    }
    if (total <= budgetMiB * MiB) return {};
    return Format("Path tracing textures are over budget. Under Textures, increase Resident budget or choose a "
                  "coarser Bake Mip Level (higher number).\nMip {} requires {} MiB. The budget is {} MiB.",
                  settings.fixedMip, (total + MiB - 1) / MiB, budgetMiB);
}

bool GPUScene::Details::StartMipUpload(bool fixed, String& error)
{
    auto settings = owner.textureStreaming;
    size_t budget = std::max(settings.budgetMiB, 1u) * MiB;
    auto stats = TextureStats();
    size_t used = stats.resident + stats.retiring;
    auto pool = mTexture2DPool.GetStats();
    uint32_t best = UINT32_MAX, target = 0;
    uint64_t priority = 0;
    uint32_t cold = UINT32_MAX;
    uint32_t oldest = 0, secondaryVictim = UINT32_MAX, victimAge = 0;
    size_t primaryShortfall = SIZE_MAX, secondaryBytes = 0;
    for (auto& [id, texture] : streams)
    {
        uint32_t wanted = fixed ? std::min(settings.fixedMip, texture.source.GetNumMips() - 1) : texture.wanted;
        uint32_t age = feedbackCycle - std::max(texture.lastPrimary, texture.lastSecondary);
        if (wanted == texture.tail && (fixed || age > holdCycles || used >= budget || texture.first > texture.tail))
        {
            RetireDetail(id, texture);
            continue;
        }
        if (!fixed && texture.physical != id && age >= oldest && (age > holdCycles || stats.resident > budget))
        {
            oldest = age;
            cold = id;
        }
        bool recentPrimary = texture.lastPrimary && feedbackCycle - texture.lastPrimary <= holdCycles;
        if (!fixed && !recentPrimary && texture.detailBytes)
        {
            secondaryBytes += texture.detailBytes;
            if (age >= victimAge) { secondaryVictim = id; victimAge = age; }
        }
        bool satisfied = fixed ? wanted == texture.first : wanted >= texture.first;
        if (satisfied || (!fixed && textureSerial < texture.retryFrame) || !mTexture2DSlots[id].resident) continue;
        size_t bytes = 0;
        for (uint32_t mip = texture.source.GetNumMips(); mip-- > wanted;)
            bytes += texture.source.GetSubresourceSize(0, mip);
        auto required = [&] { return texture.allocationBytes[wanted] ? texture.allocationBytes[wanted] : bytes; };
        // If primary detail cannot fit, make room ahead of secondary-only detail. Allow the
        // retirement checkpoint to complete before trying to spend the reclaimed bytes.
        while (!fixed && wanted < texture.first && (used >= budget || required() > budget - used))
        {
            if (recentPrimary && !stats.retiring && used <= budget)
                primaryShortfall = std::min(primaryShortfall, required() - (budget - used));
            bytes -= texture.source.GetSubresourceSize(0, wanted++);
        }
        if (fixed && texture.detailBytes &&
            (used >= budget || required() > budget - used || pool.activeBindings >= pool.capacity))
        {
            RetireDetail(id, texture);
            continue;
        }
        if ((!fixed && wanted >= texture.first) || used >= budget || required() > budget - used) continue;
        uint64_t rank = (uint64_t(recentPrimary) << 48) +
                        (uint64_t(std::max(texture.lastPrimary, texture.lastSecondary)) << 8) +
                        uint32_t(std::abs(int(texture.first) - int(wanted)));
        if (best == UINT32_MAX || rank > priority) { best = id; target = wanted; priority = rank; }
    }
    if (cold != UINT32_MAX && stats.resident > budget)
    {
        RetireDetail(cold, streams.at(cold));
        return false;
    }
    if (primaryShortfall <= secondaryBytes && secondaryVictim != UINT32_MAX && (best == UINT32_MAX || !(priority >> 48)))
    {
        RetireDetail(secondaryVictim, streams.at(secondaryVictim));
        return false;
    }
    if (best == UINT32_MAX) return false;
    if (pool.activeBindings >= pool.capacity)
    {
        if (fixed && retiredImages.empty()) error = "No texture binding is available for the selected Bake Mip Level.";
        return false;
    }
    auto& texture = streams.at(best);
    auto desc = MipChainDesc(texture.source, target);
    auto& requiredBytes = texture.allocationBytes[target];
    auto image = mDevice->TryCreateTexture(desc, budget - used, requiredBytes);
    if (!image)
    {
        if (requiredBytes <= budget - used)
        {
            if (fixed) error = Format("The GPU could not allocate texture memory for Bake Mip Level {}. "
                                      "Choose a coarser level or free GPU memory.", settings.fixedMip);
            texture.retryFrame = textureSerial + holdCycles;
        }
        return false;
    }
    image->DebugSetObjectName(Format("Material texture {} from mip {}", best, target).c_str());
    auto view = image->CreateTextureView({.format = desc.format, .dimension = desc.dimension,
        .range = RHITextureSubresourceRange::Create(RHITextureAspectFlagBits::Color, 0, desc.mipLevels, 0, 1)}, true);
    if (!view)
    {
        if (fixed) error = "The GPU could not create a texture view for the selected Bake Mip Level.";
        texture.retryFrame = textureSerial + holdCycles;
        return false;
    }
    auto physical = mTexture2DPool.Allocate(std::move(image), std::move(view));
    mipUpload = MipUpload{best, texture.generation, physical, target, target};
    mipUpload->bytes = mTexture2DPool.GetResource(physical)->GetAllocationSize();
    return true;
}

void GPUScene::Details::PumpMipUpload(bool fixed, String& error)
{
    if (mipUpload)
    {
        auto& upload = *mipUpload;
        auto found = streams.find(upload.logical);
        size_t budget = std::max(1u, owner.textureStreaming.budgetMiB) * MiB;
        auto stats = TextureStats();
        if (found != streams.end() && found->second.generation == upload.generation)
        {
            auto& t = found->second;
            upload.cancelled |= fixed ? upload.first != std::min(owner.textureStreaming.fixedMip, t.source.GetNumMips() - 1)
                                      : upload.first < t.wanted;
        }
        upload.cancelled |= stats.resident + stats.pending + stats.retiring > budget;
        if ((upload.finished || upload.cancelled) && (!upload.completion || mipStaging->WaitTimeline(upload.completion, 0)))
        {
            if (!upload.cancelled && found != streams.end() && found->second.generation == upload.generation &&
                upload.mip == found->second.source.GetNumMips())
            {
                // A host timeline query establishes completion. Queue waits also make transferred pixels visible
                // to future submissions on compute queues distinct from the upload queue.
                auto* compute = mDevice->GetDeviceQueue(RHIDeviceQueueType::Compute);
                if (compute && compute != mDevice->GetDeviceQueue(RHIDeviceQueueType::Graphics))
                {
                    RHIDeviceQueue::TimelinePair wait{mipStaging->CompletionTimeline(), upload.completion};
                    RHIPipelineStage stage = RHIPipelineStageBits::TopOfPipe;
                    RHIDeviceQueue::SubmitDesc submit{.timelineWaits = {&wait, 1}, .waitsStages = {&stage, 1}};
                    compute->Submit({&submit, 1});
                }
                auto& texture = found->second;
                RetireDetail(upload.logical, texture);
                texture.physical = upload.physical;
                texture.first = upload.first;
                texture.detailBytes = mTexture2DPool.GetResource(upload.physical)->GetAllocationSize();
                streamDirty = true;
            }
            else mTexture2DPool.Free(upload.physical);
            mipUpload.reset();
        }
    }
    if (!mipUpload && !StartMipUpload(fixed, error)) return;
    auto& upload = *mipUpload;
    if (upload.finished || upload.cancelled) return;
    auto& texture = streams.at(upload.logical);
    size_t allowance = std::clamp(owner.textureStreaming.uploadMiB, 1u, 64u) * MiB;
    if (mipStaging && mipStaging->Capacity() < allowance && !upload.completion)
    {
        textureRetirement->BeginEpoch();
        retiredMipStaging.push_back({std::move(mipStaging), textureRetirement->Checkpoint()});
    }
    if (!mipStaging)
        mipStaging = ConstructUnique<ImmediateUpload>(mAllocator, mDevice, allowance, RHIDeviceQueueType::Graphics, 1,
                                                      kBufferAllocationTag);
    ImmediateUpload::UploadBatch batch;
    if (!mipStaging->TryBeginBatch(batch)) return;
    auto* image = mTexture2DPool.GetResource(upload.physical);
    if (upload.mip == upload.first && upload.row == 0)
        ChangeLayout(batch.Get(), image, MaterialStages(mDevice), false);
    auto& source = texture.source;
    uint32_t block = source.GetBlockSize() ? 4u : 1u;
    const auto layout = GetTextureUploadLayout(source);
    while (upload.mip < source.GetNumMips())
    {
        auto extent = source.GetMipExtent(upload.mip);
        uint32_t rows = (extent.y + block - 1) / block;
        size_t pitch = size_t((extent.x + block - 1) / block) * layout.blockBytes;
        if (!batch.Align(layout.offsetAlignment)) break;
        uint32_t count = uint32_t(std::min<size_t>(rows - upload.row,
            std::min<size_t>(batch.end - batch.ptr, allowance) / pitch));
        if (!count) break;
        uint32_t y = upload.row * block;
        size_t bytes = pitch * count;
        auto dst = batch.Upload(image, bytes, {RHITextureAspectFlagBits::Color, upload.mip - upload.first, 0, 1},
                                {0, int32_t(y), 0}, {extent.x, std::min(extent.y - y, count * block), 1});
        auto src = texture.blobs.StoredBytes(source.GetSubresourceBlob(0, upload.mip));
        std::memcpy(dst, src.data() + upload.row * pitch, bytes);
        streamStats.uploaded += bytes;
        allowance -= bytes;
        upload.row += count;
        if (upload.row == rows) { ++upload.mip; upload.row = 0; }
    }
    upload.finished = upload.mip == source.GetNumMips();
    if (upload.finished) ChangeLayout(batch.Get(), image, MaterialStages(mDevice), true);
    batch.End();
    upload.completion = batch.CompletionValue();
}

void GPUScene::Details::PublishTextureFrame(TextureFrame& frame, bool newTails)
{
    if (!frame.publish)
    {
        frame.publish = ConstructUnique<ImmediateContext>(mAllocator, mDevice);
        frame.readback = ConstructUnique<ImmediateContext>(mAllocator, mDevice);
        frame.timeline = mDevice->CreateSemaphore(true);
    }
    auto* cmd = frame.publish->Get();
    cmd->Begin();
    size_t bytes = size_t(frame.count) * sizeof(uint32_t) * (frame.feedback ? 6u : 4u);
    cmd->CopyBuffer(frame.host.Get(), frame.buffer.Get(), {{{.size = bytes}}});
    cmd->BeginTransition().SetBufferTransition(frame.buffer.Get(),
        {.srcAccess = RHIResourceAccessBits::TransferWrite,
         .dstAccess = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite,
         .srcStage = RHIPipelineStageBits::Transfer, .dstStage = MaterialStages(mDevice)}).EndTransition();
    cmd->End();
    ImmediateSubmitDesc submit{};
    RHIPipelineStage start = RHIPipelineStageBits::TopOfPipe;
    RHIDeviceQueue::TimelinePair tails{};
    if (newTails)
    {
        // Initial coarse chains use the ordinary scene transfer queue. Make those writes visible
        // to all graphics and compute views when their first streaming snapshot is published.
        tails = {frame.timeline.Get(), ++frame.sequence};
        RHIDeviceQueue::SubmitDesc signal{.timelineSignals = {&tails, 1}};
        mDevice->GetDeviceQueue(RHIDeviceQueueType::Transfer)->Submit({&signal, 1});
        submit.timelineWaits = {&tails, 1};
        submit.waitStages = {&start, 1};
    }
    RHIDeviceQueue::TimelinePair ready{frame.timeline.Get(), ++frame.sequence};
    submit.timelineSignals = {&ready, 1};
    frame.publish->Submit(submit);
    auto* compute = mDevice->GetDeviceQueue(RHIDeviceQueueType::Compute);
    if (compute && compute != mDevice->GetDeviceQueue(RHIDeviceQueueType::Graphics))
    {
        RHIPipelineStage stage = RHIPipelineStageBits::TopOfPipe;
        RHIDeviceQueue::SubmitDesc wait{.timelineWaits = {&ready, 1}, .waitsStages = {&stage, 1}};
        compute->Submit({&wait, 1});
    }
}

void GPUScene::Details::SubmitFeedbackReadback(TextureFrame& frame)
{
    // Graphics owns both copies. Join any separate compute queue after its last view submitted.
    auto* compute = mDevice->GetDeviceQueue(RHIDeviceQueueType::Compute);
    RHIDeviceQueue::TimelinePair done{frame.timeline.Get(), ++frame.sequence};
    RHIPipelineStage transfer = RHIPipelineStageBits::Transfer;
    ImmediateSubmitDesc submit{};
    if (compute && compute != mDevice->GetDeviceQueue(RHIDeviceQueueType::Graphics))
    {
        RHIDeviceQueue::SubmitDesc signal{.timelineSignals = {&done, 1}};
        compute->Submit({&signal, 1});
        submit.timelineWaits = {&done, 1};
        submit.waitStages = {&transfer, 1};
    }
    auto* cmd = frame.readback->Get();
    size_t offset = sizeof(MaterialMipRow) * frame.count, bytes = sizeof(uint32_t) * 2 * frame.count;
    cmd->Begin();
    cmd->BeginTransition().SetBufferTransition(frame.buffer.Get(),
        {.srcAccess = RHIResourceAccessBits::ShaderWrite | RHIResourceAccessBits::TransferWrite,
         .dstAccess = RHIResourceAccessBits::TransferRead,
         .srcStage = MaterialStages(mDevice) | RHIPipelineStageBits::Transfer, .dstStage = transfer,
         .srcBufferOffset = offset, .srcBufferSize = bytes}).EndTransition();
    cmd->CopyBuffer(frame.buffer.Get(), frame.host.Get(), {{{.srcOffset = offset, .dstOffset = offset, .size = bytes}}});
    cmd->BeginTransition().SetBufferTransition(frame.host.Get(),
        {.srcAccess = RHIResourceAccessBits::TransferWrite, .dstAccess = RHIResourceAccessBits::HostRead,
         .srcStage = transfer, .dstStage = RHIPipelineStageBits::Host}).EndTransition();
    cmd->End();
    frame.readback->Submit(submit);
}

// For comparison, Disney streams Ptex tiles. Our feedback and residency operate on whole mip levels.
// https://www.yiningkarlli.com/projects/gpuptex.html
// https://blog.yiningkarlli.com/2025/08/texture-streaming-pipeline-for-real-time-gpu-ray-tracing.html
bool GPUScene::Details::TickTextures(bool fixed, String& error)
{
    streamStats.uploaded = 0;
    if (!textureRetirement) return true;
    ++textureSerial;
    if (!fixed && previousFixed)
    {
        firstAutoFrame = textureSerial;
        for (auto& [id, t] : streams)
        {
            t.wanted = t.tail;
            t.lastPrimary = t.lastSecondary = t.secondaryHits = 0;
        }
    }
    previousFixed = fixed;
    textureRetirement->BeginEpoch();
    for (size_t i = retiredImages.size(); i-- > 0;)
        if (textureRetirement->IsComplete(retiredImages[i].checkpoint))
        {
            mTexture2DPool.Free(retiredImages[i].physical);
            retiredImages.erase(retiredImages.begin() + i);
        }
    std::erase_if(retiredMipStaging, [&](RetiredStaging const& old) { return textureRetirement->IsComplete(old.checkpoint); });
    if (fixed && !streams.empty() && FixedMipReady()) return true;
    // Consume completed snapshots in submission order before preparing the next writable slot.
    for (;;)
    {
        TextureFrame* oldest = nullptr;
        for (auto& frame : textureFrames)
            if (frame.checkpoint && (!oldest || frame.checkpoint < oldest->checkpoint)) oldest = &frame;
        if (!oldest || !textureRetirement->IsComplete(oldest->checkpoint)) break;
        ReadFeedback(*oldest);
        oldest->checkpoint = 0;
    }
    if (streams.empty() && currentTextureFrame < 0 && !mipUpload && retiredImages.empty() && retiredMipStaging.empty())
    {
        if (std::none_of(std::begin(textureFrames), std::end(textureFrames),
                         [](auto const& frame) { return frame.checkpoint != 0; }))
        {
            for (auto& frame : textureFrames) frame = TextureFrame{};
            mipStaging.reset();
            textureRetirement.reset();
        }
        return true;
    }
    int next = -1;
    for (int i = 0; i < 4; ++i)
        if (i != currentTextureFrame && !textureFrames[i].checkpoint) { next = i; break; }
    if (next < 0 && streamDirty)
    {
        // A reloaded logical slot cannot sample a snapshot of its previous generation.
        auto* oldest = std::min_element(std::begin(textureFrames), std::end(textureFrames),
            [](auto const& a, auto const& b) { return (a.checkpoint ? a.checkpoint : SIZE_MAX) <
                                                    (b.checkpoint ? b.checkpoint : SIZE_MAX); });
        CHECK(textureRetirement->IsComplete(oldest->checkpoint, SIZE_MAX));
        ReadFeedback(*oldest);
        oldest->checkpoint = 0;
        next = int(oldest - textureFrames);
    }
    if (next < 0) return !fixed;
    if (currentTextureFrame >= 0)
    {
        auto& prev = textureFrames[currentTextureFrame];
        if (prev.feedback) SubmitFeedbackReadback(prev);
        prev.checkpoint = textureRetirement->Checkpoint();
    }
    PumpMipUpload(fixed, error);
    currentTextureFrame = -1;
    fixedSnapshot = false;
    const bool bindingsChanged = std::exchange(streamDirty, false);
    if (bindingsChanged) ++textureResidencyRevision;
    if (streams.empty()) return true;
    auto& frame = textureFrames[next];
    frame.count = streams.rbegin()->first + 1;
    size_t bytes = 6 * sizeof(uint32_t) * frame.count;
    if (!frame.buffer || frame.buffer->mDesc.size < bytes)
    {
        auto copy = RHIBufferUsageBits::TransferDestination | RHIBufferUsageBits::TransferSource;
        frame.buffer = mDevice->CreateBuffer(
            {.resource = {.shared = true, .userData = kBufferAllocationTag},
             .usage = copy | RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
             .size = bytes});
        frame.host = mDevice->CreateBuffer(
            {.resource = {.heap = RHIDeviceHeapType::Upload,
                          .hostAccess = RHIResourceHostAccess::ReadWrite,
                          .coherent = true,
                          .userData = kBufferAllocationTag},
             .usage = copy, .size = bytes});
        frame.buffer->DebugSetObjectName("Material mip table and feedback");
        frame.host->DebugSetObjectName("Material mip staging and readback");
    }
    auto* rows = frame.host->Map<MaterialMipRow>();
    std::fill_n(rows, frame.count, MaterialMipRow{});
    std::fill_n(reinterpret_cast<uint32_t*>(rows + frame.count), 2 * frame.count, UINT32_MAX);
    frame.generations.assign(frame.count, UINT32_MAX);
    bool ready = true, newTails = false;
    for (auto& [id, t] : streams)
    {
        rows[id] = {t.physical, t.source.GetWidth(), t.source.GetHeight(),
                    t.first | ((t.source.GetNumMips() - 1) << 16)};
        frame.generations[id] = t.generation;
        if (!t.tailVisible && mTexture2DSlots[id].resident)
        {
            newTails = true;
            t.tailVisible = true;
        }
        ready &= t.first == std::min(t.source.GetNumMips() - 1, owner.textureStreaming.fixedMip) && mTexture2DSlots[id].resident;
    }
    frame.serial = textureSerial;
    frame.feedback = !fixed && owner.textureStreaming.feedback;
    PublishTextureFrame(frame, newTails);
    if (newTails && !bindingsChanged) ++textureResidencyRevision;
    currentTextureFrame = next;
    auto stats = TextureStats();
    fixedSnapshot = fixed && ready && !mipUpload && stats.resident <= std::max(1u, owner.textureStreaming.budgetMiB) * MiB;
    lastBudget = owner.textureStreaming.budgetMiB;
    lastFixedMip = owner.textureStreaming.fixedMip;
    return !fixed || fixedSnapshot;
}

String GPUScene::FixedTextureBudgetError() const
{
    if (mBakeSource)
        return mBakeSource->FixedTextureBudgetError();
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    return mImpl->FixedTextureBudgetError();
}

bool GPUScene::BeginTextureFrame(bool requireFixed, String* error)
{
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    const bool fixed = requireFixed || textureStreaming.fixed;
    if (!fixed) mImpl->fixedTextureFailure.reset();
    String failure = fixed ? mImpl->FixedTextureBudgetError() : String{};
    // Keep publishing adaptive snapshots for interactive views if a reference job cannot start.
    bool ready = mImpl->TickTextures(fixed && failure.empty(), failure);
    if (!failure.empty() && !mImpl->fixedTextureFailure)
        mImpl->fixedTextureFailure.emplace(textureStreaming.fixedMip, textureStreaming.budgetMiB, failure);
    mImpl->streamStats.waitingForFixedMip = !ready && failure.empty();
    ready &= failure.empty();
    if (error) *error = std::move(failure);
    return ready;
}

GPUScene::TextureStreamingStats GPUScene::GetTextureStreamingStats() const
{
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    return mImpl->TextureStats();
}

bool GPUScene::Details::FixedMipReady() const
{
    return streams.empty() || (fixedSnapshot && !streamDirty &&
        lastFixedMip == owner.textureStreaming.fixedMip && lastBudget == owner.textureStreaming.budgetMiB);
}

bool GPUScene::FixedTextureMipReady() const
{
    if (mBakeSource)
        return mBakeSource->FixedTextureMipReady();
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    return mImpl->FixedMipReady();
}
