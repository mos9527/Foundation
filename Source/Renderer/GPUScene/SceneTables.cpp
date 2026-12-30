#include "Details.hpp"
#include <Renderer/Renderer.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numbers>

template <typename T>
GSOffsetCount GPUScene::Details::UploadTable(UploadGPUPagedBuffer<T>& pages, Span<T> data)
{
    CHECK_MSG(data.size() <= UINT32_MAX, "GPUScene table exceeds the virtual element address range");
    uint32_t const count = static_cast<uint32_t>(data.size());
    auto [ptr, offset] = pages.Allocate(count);
    if (count != 0u)
        std::memcpy(ptr, data.data(), data.size_bytes());
    return {offset, count};
}

template <typename T>
GSOffsetCount GPUScene::Details::UploadTable(UploadGPUPagedBuffer<T>& pages, Span<T> data, uint64_t hash,
                                        GSOffsetCount previous, uint64_t previousHash)
{
    if (hash == previousHash && previous.count == data.size())
        return previous;
    return UploadTable(pages, data);
}

GPUScene::GPUSceneTables GPUScene::Details::BeginScene(uint32_t instanceCount, uint32_t materialCount,
                                                       uint32_t lightCount, bool trackInstanceMotion,
                                                       uint32_t volumeCount)
{
    mMotionIDs.assign(trackInstanceMotion ? instanceCount : 0u, UINT64_MAX);
    owner.mCommittedInstances.resize(instanceCount);
    owner.mCommittedMaterials.resize(materialCount);
    owner.mCommittedLights.resize(lightCount);
    owner.mCommittedVolumes.resize(volumeCount);
    return {.instances = owner.mCommittedInstances,
            .materials = owner.mCommittedMaterials,
            .lights = owner.mCommittedLights,
            .volumes = owner.mCommittedVolumes,
            .instanceMotionIDs = mMotionIDs};
}

void GPUScene::Details::ResolveInstanceHistory(GPUSceneTables const& tables, UpdateResult& result)
{
    mPendingPoses.clear();
    mPreviousPoseRows.assign(tables.instanceMotionIDs.size(), GSInstancePose{});
    for (uint32_t i = 0; i < tables.instanceMotionIDs.size(); ++i)
    {
        uint64_t const id = tables.instanceMotionIDs[i];
        if (id == UINT64_MAX)
            continue;
        auto const& instance = tables.instances[i];
        GeometryHandle const geometry{instance.resourceIndex, mGeometry[instance.resourceIndex].version};
        GSInstancePose const current{instance.transform, instance.rotation, instance.scale};
        GSInstancePose previous = current;
        previous.state = GSInstanceMotionState::NewInstance;
        auto last = std::lower_bound(mRenderedPoses.begin(), mRenderedPoses.end(), id,
                                     [](KeyedPose const& pose, uint64_t key) { return pose.id < key; });
        if (last != mRenderedPoses.end() && last->id == id && last->geometry.index == geometry.index &&
            last->geometry.version == geometry.version)
        {
            if (mHoldMotionHistory)
                previous = last->previous;
            else
            {
                previous = last->current;
                bool const same = std::memcmp(&previous, &current, offsetof(GSInstancePose, state)) == 0;
                previous.state = same ? GSInstanceMotionState::Stationary : GSInstanceMotionState::Moving;
            }
        }
        mPreviousPoseRows[i] = previous;
        mPendingPoses.push_back({id, geometry, instance.materialIndex, current, previous});
    }
    std::sort(mPendingPoses.begin(), mPendingPoses.end(),
              [](KeyedPose const& a, KeyedPose const& b) { return a.id < b.id; });
    for (size_t i = 1; i < mPendingPoses.size(); ++i)
        CHECK_MSG(mPendingPoses[i - 1].id != mPendingPoses[i].id, "Duplicate GPUScene instance motion ID");
    // Key order is independent of transient scene-table row order. Ordinary keyed TRS changes
    // have motion vectors, while a new identity, geometry binding or material changes the key.
    for (auto const& pose : mPendingPoses)
    {
        mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, pose.id);
        mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, pose.geometry.index);
        mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, pose.geometry.version);
        mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, pose.materialIndex);
    }
    ++mSceneSample;
    mPosesPending = true;
    auto rows = Span<GSInstancePose>(mPreviousPoseRows);
    result.previousPosesHash = FNV1a64(rows);
    result.previousPoses = UploadTable(mPreviousPoseBuffer, rows, result.previousPosesHash,
                                        owner.mLastUpdateResult.previousPoses, owner.mLastUpdateResult.previousPosesHash);
}

GPUScene::Result GPUScene::QuerySceneMaterialStats(GSMaterialStats& outStats) const
{
    outStats = mLastUpdateResult.materialStats;
    // Every published scene, including an empty one, has an environment row.
    return mLastUpdateResult.lights.count ? Result::Ready : Result::InProgress;
}

GPUScene::Result GPUScene::QuerySceneGeometryStats(GSGeometryStats& outStats) const
{
    outStats = mLastUpdateResult.geometryStats;
    return mLastUpdateResult.lights.count ? Result::Ready : Result::InProgress;
}

GSPrimitiveCounts GPUScene::GetInstancePrimitiveCounts(uint32_t index) const
{
    CHECK(index < mLastUpdateResult.geometryStats.instanceCount);
    return mImpl->mGeometryStats[mCommittedInstances[index].resourceIndex].counts;
}

static void CountMaterial(GSMaterialStats& stats, GSMaterial const& material, bool alpha, bool additive)
{
    ++stats.referencedMaterialCount;
    if (material.shaderBlockID < kMaterialShaderBlockCount)
        ++stats.shaderBlockCounts[material.shaderBlockID];
    else
        ++stats.unknownShaderBlockCount;
    stats.subsurfaceCount += material.CanScatterSubsurface();
    stats.transmissiveCount += material.CanTransmit();
    stats.emissiveCount += any(greaterThan(material.emissiveFactor, float3(0.f)));
    bool const blended = additive || material.alphaMode == GSAlphaMode::Blended;
    stats.blendedCount += alpha && blended;
    stats.alphaTestedCount += alpha && !blended;
}

GPUScene::UpdateResult GPUScene::Details::EndScene(GPUSceneTables& tables, GPUSceneUpdateFlags flag)
{
    UpdateResult res{};
    CHECK_MSG(!tables.lights.empty(), "Scene must contain an environment light");
    // Keep the derived HDRI sun in slot 1 for PT. Stable order gives each directional
    // a table index equal to its one-based ordinal, independent of local lights.
    std::stable_sort(tables.lights.begin(), tables.lights.end(), [](GSLight const& a, GSLight const& b)
                     { return GSLightTypeCPU(a) < GSLightTypeCPU(b); });
    GSLight& environment = tables.lights.front();
    CHECK_MSG(GSLightTypeCPU(environment) == kGSLightTypeEnvironment,
              "First light must be an environment light, got {}", GSLightTypeCPU(environment));
    if (tables.mainDirectional < tables.lights.size() &&
        GSLightTypeCPU(tables.lights[tables.mainDirectional]) == kGSLightTypeDirectional)
        res.rasterMainLight = tables.mainDirectional;
    // When not using a HDRI, we set env's radiance to 0...so it in effect never particpates in NEE evaluation
    // and improves NEE for the rest of the lights.
    environment.params.y =
        (environment.flags & to_integer(GSLightFlagsBits::EnvironmentMap)) != 0u ? owner.mEnvMapAverageRadiance : 0.0f;
    // Job waits may service unrelated upload tasks. Finish CPU relighting before locking residency.
    ProbeAtlasPacking atlas(mAllocator);
    bool publish = PrepareProbes(tables, res, atlas);
    auto& assets = *owner.Assets().mImpl;
    std::lock_guard<Mutex> residencyLock(assets.mUploadStateMutex);
    mUploadRetirement.BeginEpoch();
    if (publish)
        CommitProbes(tables, res, atlas);
    // Resolve instance resources and build the draw list for optional deformation motion.
    mInstanceHistoryHash = kFNV1a64OffsetBasis;
    mHistoryDraws.clear();
    res.rasterQueueMask = RasterQueueBit(RasterQueue::Opaque);
    res.rasterAdditive = false;
    auto& geometry = res.geometryStats;
    geometry.instanceCount = uint32_t(tables.instances.size());
    res.materialStats.materialCount = uint32_t(tables.materials.size());
    mGeometryStats.assign(assets.mGeometry.size(), GeometryStatsEntry{});
    mReferencedMaterials.assign(tables.materials.size(), 0);
    for (uint32_t i = 0; i < tables.instances.size(); ++i)
    {
        GSInstance& inst = tables.instances[i];
        Geometry* g = assets.ResolveGeometry({inst.resourceIndex, 0u});
        CHECK_MSG(g, "Instance isn't assigned with a valid resourceIndex");
        auto& entry = mGeometryStats[inst.resourceIndex];
        bool const curve = g->type == kGSInstanceTypeCurve;
        if (!entry.referenced)
        {
            entry.referenced = true;
            if (curve)
            {
                ++geometry.curveCount;
                geometry.dynamicCurveCount += g->dynamic;
                entry.counts.curveSegmentCount = g->curve.leaves.count;
            }
            else
            {
                ++geometry.meshCount;
                geometry.dynamicMeshCount += g->dynamic;
                entry.counts.vertexCount = g->mesh.vertices.count;
                entry.counts.triangleCount = g->mesh.indices.count / 3u;
            }
        }
        geometry.curveInstanceCount += curve;
        geometry.meshInstanceCount += !curve;
        geometry.AddPrimitives(entry.counts);
        inst.resourceOffset = g->ActiveOffset();
        inst.type = g->type | (inst.type & to_integer(GSInstanceFlagsBits::LightmapReceiver));
        inst.rasterQueue = RasterQueue::Opaque;
        inst.sortID = 0;
        if (g->dynamic)
            inst.type |= to_integer(GSInstanceFlagsBits::Dynamic);
        if (inst.materialIndex < tables.materials.size())
        {
            auto const& material = tables.materials[inst.materialIndex];
            // Include mesh sidedness in the instance hash so editing only cullMode updates the TLAS.
            if (g->type == kGSInstanceTypeMesh)
            {
                if (material.cullMode == GSCullMode::None)
                    inst.type |= to_integer(GSInstanceFlagsBits::DoubleSided);
                else if (material.cullMode == GSCullMode::Front)
                    inst.type |= to_integer(GSInstanceFlagsBits::CullFront);
            }
            uint32_t const texture = material.baseColorTexture;
            bool const opaqueTexture = texture < assets.mTexture2DSlots.size() && assets.mTexture2DSlots[texture].opaqueAlpha;
            bool const additive = material.alphaMode == GSAlphaMode::Additive && !material.CanTransmit();
            bool const alpha = additive || material.HasAlpha(opaqueTexture);
            if (!mReferencedMaterials[inst.materialIndex])
            {
                mReferencedMaterials[inst.materialIndex] = 1;
                CountMaterial(res.materialStats, material, alpha, additive);
            }
            if (alpha)
            {
                inst.type |= to_integer(GSInstanceFlagsBits::Alpha);
                if (additive || material.alphaMode == GSAlphaMode::Blended)
                    inst.rasterQueue = RasterQueue::Transparency;
                res.rasterAdditive |= additive;
            }
            if (material.CanTransmit())
            {
                inst.type |= to_integer(GSInstanceFlagsBits::Transmissive);
                inst.rasterQueue = RasterQueue::Transmission;
            }
            // Textured holes are tested per fragment. A zero factor can still pass a zero cutoff.
            if (inst.rasterQueue != RasterQueue::Opaque && !material.unlit &&
                (material.baseColorFactor.w > 0 || (material.alphaMode == GSAlphaMode::Discard && material.alphaCutoff <= 0)))
                res.rasterFrontQueues |= RasterQueueBit(inst.rasterQueue);
            if (!(inst.type & kGSInstanceTransparencyMask))
                inst.type |= to_integer(GSInstanceFlagsBits::Opaque);
        }
        if (inst.rasterQueue != RasterQueue::Opaque)
        {
            res.rasterQueueMask |= RasterQueueBit(inst.rasterQueue);
            inst.sortID = tables.instanceMotionIDs.empty() ? UINT64_MAX : tables.instanceMotionIDs[i];
            if (inst.sortID == UINT64_MAX)
                inst.sortID = (uint64_t(inst.resourceIndex) << 32) | inst.materialIndex;
        }
        inst.emissiveClusterOffset = UINT32_MAX;
        if (tables.instanceMotionIDs.empty() || tables.instanceMotionIDs[i] == UINT64_MAX)
        {
            // Unkeyed poses cannot be reprojected after a change. When the whole table is unkeyed,
            // reuse its upload hash below and only add the geometry generations here.
            mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, g->version);
            if (!tables.instanceMotionIDs.empty())
                mInstanceHistoryHash = FNV1a64CombineBytes(mInstanceHistoryHash, &inst, sizeof(inst));
        }
        if (g->mesh.historyOffset != UINT32_MAX)
            mHistoryDraws.push_back({i, g->mesh.indices.count});
        else if (g->curve.historyOffset != UINT32_MAX)
            mHistoryDraws.push_back({i, g->curve.indices.count});
    }
    mHoldMotionHistory = bool(flag & GPUSceneUpdateFlagsBits::HoldMotionHistory);
    ResolveInstanceHistory(tables, res);
    uint64_t boundsHash = FNV1a64(kFNV1a64OffsetBasis, tables.volumes.size());
    for (auto const& volume : tables.volumes)
    {
        boundsHash = FNV1a64CombineBytes(boundsHash, &volume.boundsMin, sizeof(volume.boundsMin));
        boundsHash = FNV1a64CombineBytes(boundsHash, &volume.boundsMax, sizeof(volume.boundsMax));
        boundsHash = FNV1a64CombineBytes(boundsHash, &volume.localToWorld, sizeof(volume.localToWorld));
        auto liveTexture = [&](uint32_t index)
        { return index < mTexture3DSlots.size() && mTexture3DSlots[index].live; };
        CHECK_MSG(liveTexture(volume.densityTexture) &&
                      (volume.nextDensityTexture == UINT32_MAX || liveTexture(volume.nextDensityTexture)),
                  "Volume requires live GPUScene 3D density textures");
        for (int axis = 0; axis < 3; ++axis)
        {
            CHECK(std::isfinite(volume.boundsMin[axis]) && std::isfinite(volume.boundsMax[axis]) &&
                  volume.boundsMax[axis] > volume.boundsMin[axis]);
            CHECK(volume.albedo[axis] >= 0 && volume.albedo[axis] <= 1);
            CHECK(std::isfinite(volume.emissionColor[axis]) && volume.emissionColor[axis] >= 0);
        }
        CHECK(volume.maxDensity >= 0 && volume.densityScale >= 0 &&
              std::isfinite(volume.maxDensity * volume.densityScale));
        CHECK(std::abs(volume.anisotropy) < 1 && volume.frameBlend >= 0 && volume.frameBlend <= 1);
    }
    for (auto const& probe : tables.reflectionProbes)
        CHECK_MSG(probe.texture < mTextureCubeSlots.size() && mTextureCubeSlots[probe.texture].live,
                  "Reflection probe requires a live GPUScene cubemap texture");
    owner.mCommittedReflectionProbes.assign(tables.reflectionProbes.begin(), tables.reflectionProbes.end());
    res.reflectionHash = FNV1a64(tables.reflectionProbes);
    res.hasNormalizedReflections = std::ranges::any_of(tables.reflectionProbes,
        [](GSReflectionProbe const& probe) { return probe.maximumGain > 0; });
    res.reflectionProbes =
        UploadTable(mReflectionProbeBuffer, tables.reflectionProbes, res.reflectionHash,
                    owner.mLastUpdateResult.reflectionProbes, owner.mLastUpdateResult.reflectionHash);
    res.volumesHash = FNV1a64(tables.volumes);
    res.volumes = owner.mLastUpdateResult.volumes;
    if (res.volumesHash != owner.mLastUpdateResult.volumesHash || res.volumes.count != tables.volumes.size())
    {
        auto count = static_cast<uint32_t>(tables.volumes.size());
        auto [rows, offset] = mVolumeBuffer.Allocate(count);
        res.volumes = {offset, count};
        for (auto const& v : tables.volumes)
        {
            auto world = v.TextureToWorld();
            CHECK(glm::determinant(glm::mat3(world)) != 0);
            auto uvw = glm::transpose(glm::inverse(world));
            *rows++ = {uvw[0],         uvw[1],       uvw[2],           v.densityScale,       v.maxDensity,
                       v.albedo,       v.anisotropy, v.densityTexture, v.nextDensityTexture, v.frameBlend,
                       v.emissionColor, v.selfShadowing};
        }
    }
    res.materialsHash = FNV1a64(tables.materials);
    res.lightsHash = FNV1a64(tables.lights);
    // Moving local lights should not restart temporal reconstruction across the entire image.
    // Keep the full lightsHash for uploads, TLAS and light BVH updates.
    mSunMotionLightHash = FNV1a64Combine(kFNV1a64OffsetBasis, res.rasterMainLight);
    size_t areaIndex = 0;
    for (size_t i = 0; i < tables.lights.size(); ++i)
    {
        auto light = tables.lights[i];
        auto type = GSLightTypeCPU(light);
        if (type == kGSLightTypePoint || type == kGSLightTypeSpot ||
            type == kGSLightTypeDisk || type == kGSLightTypeRect)
        {
            light.position = light.direction = light.dpdu = light.dpdv = float3(0);
        }
        if (type == kGSLightTypeDisk || type == kGSLightTypeRect)
        {
            // Basis lengths and area-normalized power can drift by a few ULPs during rotation.
            // Compare against the last hashed values so slow, deliberate edits still accumulate.
            float3 current(light.params.x, light.params.y, light.power);
            if (areaIndex == mAreaLightHistory.size())
                mAreaLightHistory.push_back(current);
            auto& reference = mAreaLightHistory[areaIndex++];
            if (any(greaterThan(abs(current - reference), 1e-5f * abs(reference))))
                reference = current;
            light.params.x = reference.x;
            light.params.y = reference.y;
            light.power = reference.z;
        }
        if (res.rasterMainLight && i == res.rasterMainLight)
            light.position = light.direction = float3(0);
        mSunMotionLightHash = FNV1a64CombineBytes(mSunMotionLightHash, &light, sizeof(light));
    }
    mAreaLightHistory.resize(areaIndex);
    // Strict consumers still invalidate on any sun transform change.
    mLightHistoryHash = mSunMotionLightHash;
    if (res.rasterMainLight)
        mLightHistoryHash = FNV1a64CombineBytes(mLightHistoryHash, &tables.lights[res.rasterMainLight], sizeof(GSLight));
    res.materials = UploadTable(mMaterialBuffer, tables.materials, res.materialsHash,
                                owner.mLastUpdateResult.materials, owner.mLastUpdateResult.materialsHash);
    // The binding table is one contiguous snapshot. Pass its device address at recording time so
    // live material edits do not invalidate other views' graphs or require another paged lookup.
    auto const& previous = owner.mLastUpdateResult;
    if (previous.materialsHash == res.materialsHash && previous.materials.count == res.materials.count)
        res.rasterMaterialAddress = previous.rasterMaterialAddress;
    else
    {
        auto [bindings, offset] = mRasterMaterialBuffer.Allocate(res.materials.count);
        uint32_t next[kRasterProgramCount]{};
        for (uint32_t i = 0; i < res.materials.count; ++i)
        {
            uint32_t program = tables.materials[i].unlit ? kRasterUnlit : kRasterStandard;
            bindings[i] = {program, next[program]++};
        }
        if (bindings)
        {
            auto range = mRasterMaterialBuffer.Resolve(offset, res.materials.count);
            res.rasterMaterialAddress = range.buffer->GetBufferAddress() + range.offset;
        }
    }
    res.lights = UploadTable(mLightBuffer, tables.lights, res.lightsHash, owner.mLastUpdateResult.lights,
                             owner.mLastUpdateResult.lightsHash);
    mIncludeEmitters = flag & GPUSceneUpdateFlagsBits::LBVH_IncludeEmissiveClusters;
    UpdateRayTables(tables, res);
    if (tables.instanceMotionIDs.empty())
        mInstanceHistoryHash = FNV1a64Combine(mInstanceHistoryHash, res.instancesHash);
    mTLASDirty |= res.instancesHash != owner.mLastUpdateResult.instancesHash ||
        res.lightsHash != owner.mLastUpdateResult.lightsHash || boundsHash != mVolumeBoundsHash;
    mVolumeBoundsHash = boundsHash;
    owner.mLastUpdateResult = res;
    return res;
}

// Re-publish only the tables that depend on the active primitive order. Preserve pose and probe history.
void GPUScene::Details::UpdateRayTables(GPUSceneTables const& tables, UpdateResult& res)
{
    auto& assets = *owner.Assets().mImpl;
    Vector<GSEmissiveCluster> emissiveClusters(mAllocator);
    // Emissive Triangles in NEE
    if (mIncludeEmitters)
    {
        for (uint32_t instanceIndex = 0; instanceIndex < tables.instances.size(); ++instanceIndex)
        {
            GSInstance& inst = tables.instances[instanceIndex];
            if ((inst.type & kGSInstanceTypeMask) != kGSInstanceTypeMesh ||
                (inst.type & to_integer(GSInstanceFlagsBits::Dynamic)) != 0u ||
                inst.materialIndex >= tables.materials.size())
                continue;
            GSMaterial const& material = tables.materials[inst.materialIndex];
            float emissionWeight = (std::abs(material.emissiveFactor.x) + std::abs(material.emissiveFactor.y) +
                                    std::abs(material.emissiveFactor.z)) /
                3.0f;
            if (emissionWeight <= 0.0f)
                continue;
            Geometry* geometry = assets.ResolveGeometry({inst.resourceIndex, 0u});
            auto const& emitters = geometry->cut ? geometry->cut->emitters : geometry->emissiveMeshlets;
            auto const& mesh = geometry->cut ? geometry->cut->header : geometry->mesh;
            if (emitters.empty())
                continue;

            inst.emissiveClusterOffset = static_cast<uint32_t>(emissiveClusters.size());
            float3 scaleAbs = abs(inst.scale);
            float areaScale =
                std::max(scaleAbs.x * scaleAbs.y, std::max(scaleAbs.y * scaleAbs.z, scaleAbs.z * scaleAbs.x));
            // Use row lengths so we can take non uniform scale into account
            mat3 basisRows = transpose(mat3_cast(inst.rotation) * mat3(scale(inst.scale)));
            float3 extentScale{length(basisRows[0]), length(basisRows[1]), length(basisRows[2])};
            for (FEmissiveMeshlet const& emitter : emitters)
            {
                GSEmissiveCluster& cluster = emissiveClusters.emplace_back();
                cluster.instanceIndex = instanceIndex;
                cluster.meshletIndex = emitter.meshletIndex;
                cluster.aliasOffset = mesh.emissiveAliases.offset + emitter.aliasOffset * sizeof(GSAlias);
                cluster.triCount = emitter.triCount;
                cluster.flux = emissionWeight * emitter.area * areaScale * (2.0f * std::numbers::pi_v<float>);
                cluster.origin = inst.rotation * (emitter.center * inst.scale) + inst.transform;
                cluster.extent = emitter.radius * extentScale;
            }
        }
    }
    res.emissiveClustersHash = FNV1a64(Span<GSEmissiveCluster const>(emissiveClusters));
    res.emissiveClusters = UploadTable(mEmissiveClusterBuffer, Span<GSEmissiveCluster>(emissiveClusters),
                                       res.emissiveClustersHash, owner.mLastUpdateResult.emissiveClusters,
                                       owner.mLastUpdateResult.emissiveClustersHash);
    res.instancesHash = FNV1a64(tables.instances);
    res.instances = UploadTable(mInstanceBuffer, tables.instances, res.instancesHash,
                                owner.mLastUpdateResult.instances, owner.mLastUpdateResult.instancesHash);
    // Light BVH update
    if (owner.mLastUpdateResult.lightsHash == res.lightsHash &&
        owner.mLastUpdateResult.emissiveClustersHash == res.emissiveClustersHash)
        res.lightBVH = owner.mLastUpdateResult.lightBVH, mLightBVHNeedsRefit = false;
    else
    {
        mLightBVHNeedsRefit = emissiveClusters.empty();
        LightBVHOptions options{};
        LightBVHBuild bvh = BuildLightBVH(tables.lights, emissiveClusters, options, mAllocator);
#ifndef NDEBUG
        String validationError;
        CHECK_MSG(ValidateLightBVH(bvh, tables.lights, emissiveClusters, &validationError),
                  "Light BVH validation failed: {}", validationError);
#endif
        UpdateResult::LightBVH& lightBVH = res.lightBVH;
        lightBVH = {};
        lightBVH.valid = bvh.valid;
        lightBVH.analyticRoot = bvh.analyticRootNode;
        lightBVH.analyticCount = bvh.analyticLightIndexCount;
        mLightBVHRefitLevels = bvh.refitLevels;

        // Empty tables still replace/retire the previous snapshot.
        lightBVH.nodes = UploadTable(mLightBVHNodeBuffer, Span<GSLightBVHNode>(bvh.gpuNodes));
        if (bvh.distantRootNode != UINT32_MAX)
        {
            lightBVH.distantNodes.offset = lightBVH.nodes.offset + bvh.distantRootNode;
            lightBVH.distantNodes.count = bvh.distantNodeCount;
        }
        lightBVH.nodeIndices = UploadTable(mLightBVHNodeIndexBuffer, Span<uint32_t>(bvh.nodeIndices));
        {
            CHECK_MSG(bvh.lightBitmasks.size() <= UINT32_MAX, "GPUScene light masks exceed the virtual element address range");
            auto [maskPtr, maskOff] = mLightBVHBitmaskBuffer.Allocate(static_cast<uint32_t>(bvh.lightBitmasks.size()));
            for (size_t i = 0; i < bvh.lightBitmasks.size(); ++i)
            {
                uint64_t mask = bvh.lightBitmasks[i];
                maskPtr[i] = uint2(static_cast<uint32_t>(mask), static_cast<uint32_t>(mask >> 32));
            }
            lightBVH.bitmasks.offset = maskOff;
            lightBVH.bitmasks.count = static_cast<uint32_t>(bvh.lightBitmasks.size());
        }
        lightBVH.lightIndices = UploadTable(mLightBVHLightIndexBuffer, Span<uint32_t>(bvh.lightIndices));
        uint32_t first = bvh.finiteLightIndexCount, end = lightBVH.lightIndices.count;
        // The sky, when active, is always the first distant leaf. This range counts directionals only.
        if (first < end && bvh.lightIndices[first] == 0u) ++first;
        lightBVH.distantLightIndices = {lightBVH.lightIndices.offset + first, end - first};
        lightBVH.globalLightIndices = UploadTable(mLightBVHGlobalIndexBuffer, Span<uint32_t>(bvh.globalLightIndices));
    }

}

uint64_t GPUScene::UpdateUBO(RendererUBO& globals) const
{
    globals.volumes = mLastUpdateResult.volumes;
    globals.reflectionProbes = mLastUpdateResult.reflectionProbes;
    globals.probeVolumes = mLastUpdateResult.probeVolumes;
    globals.instances = mLastUpdateResult.instances;
    globals.previousPoses = mLastUpdateResult.previousPoses;
    globals.motionHistoryHeld = mImpl->mHoldMotionHistory;
    globals.materials = mLastUpdateResult.materials;
    globals.lights = mLastUpdateResult.lights;
    globals.rasterMainLight = mLastUpdateResult.rasterMainLight;
    globals.emissiveClusters = mLastUpdateResult.emissiveClusters;
    globals.lightBVHNodes = mLastUpdateResult.lightBVH.nodes;
    globals.lightBVHLightIndices = mLastUpdateResult.lightBVH.lightIndices;
    globals.firstLightBVHBitmask = mLastUpdateResult.lightBVH.bitmasks.offset;
    globals.lightBVHGlobalIndices = mLastUpdateResult.lightBVH.globalLightIndices;
    globals.lightBVHValid = mLastUpdateResult.lightBVH.valid;
    globals.lightBVHAnalyticRoot = mLastUpdateResult.lightBVH.analyticRoot;
    globals.lightBVHDistantNodes = mLastUpdateResult.lightBVH.distantNodes;
    globals.lightBVHDistantIndices = mLastUpdateResult.lightBVH.distantLightIndices;
    return Assets().UpdateAssetGlobals(globals);
}

uint64_t GPUScene::UpdateAssetGlobals(RendererUBO& globals) const
{
    std::lock_guard<Mutex> textureLock(mImpl->mUploadStateMutex);
    globals.textureCount = 0;
    globals.textureFeedback = 0;
    if (mImpl->currentTextureFrame >= 0)
    {
        auto const& frame = mImpl->textureFrames[mImpl->currentTextureFrame];
        uint64_t address = frame.buffer->GetBufferAddress();
        globals.textureAddressLo = uint32_t(address);
        globals.textureAddressHi = uint32_t(address >> 32);
        globals.textureCount = frame.count;
        globals.textureFrame = mImpl->textureSerial;
        globals.textureFeedback = frame.feedback;
        globals.textureDetailBias = textureStreaming.detailBias;
    }
    globals.ggxLutEIndex = mLUTGGXEIndex.index;
    globals.ggxLutEavgIndex = mLUTGGXEavgIndex.index;
    globals.ggxLutEIORIndex = mLUTGGXEIORIndex.index;
    globals.ggxLutEIORavgIndex = mLUTGGXEIORavgIndex.index;
    globals.ggxLutEIORInvIndex = mLUTGGXEIORInvIndex.index;
    globals.ggxLutEIORInvavgIndex = mLUTGGXEIORInvavgIndex.index;
    globals.sheenLtcIndex = mLUTSheenLTCIndex.index;
    globals.blueNoiseIndex = mBlueNoiseIndex.index;
    globals.envMapTextureIndex = HasEnvironmentMap() ? mEnvMapIndex.index : mFoundationDefaultTexture2DIndex.index;
    globals.envMapSkyIndex = mEnvMapSkyIndex.IsValid() && !mCommittedLights.empty() &&
                             (mCommittedLights[0].flags & to_integer(GSLightFlagsBits::EnvironmentMap))
        ? mEnvMapSkyIndex.index : globals.envMapTextureIndex;
    globals.envRadianceScale = mEnvRadianceScale;
    globals.envAverageColor = mEnvAverageColor;
    globals.envMapSpecularIndex =
        mEnvMapSpecularIndex.IsValid() ? mEnvMapSpecularIndex.index : mFoundationDefaultTextureCubeIndex.index;
    globals.envMapMarginalCDFIndex =
        mEnvMapMarginalCDFIndex.IsValid() ? mEnvMapMarginalCDFIndex.index : mFoundationDefaultTexture2DFloatIndex.index;
    globals.envMapConditionalCDFIndex = mEnvMapConditionalCDFIndex.IsValid()
        ? mEnvMapConditionalCDFIndex.index
        : mFoundationDefaultTexture2DFloatIndex.index;
    globals.envMapPrefilteredMips = HasEnvironmentMap() ? mEnvMapPrefilteredMips : 0u;
    globals.hasEnvMap = HasEnvironmentMap() ? 1u : 0u;
    for (size_t i = 0; i < 9; ++i)
        globals.envSHCoeffs[i] = mEnvSHCoeffs[i];
    return mImpl->textureResidencyRevision;
}

Span<const GPUScene::HistoryDraw> GPUScene::GetGeometryHistoryDraws() const
{
    return {mImpl->mHistoryDraws.data(), mImpl->mHistoryDraws.size()};
}

void GPUScene::InvalidateGeometryHistory(GeometryHandle handle)
{
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    auto* g = mImpl->ResolveGeometry(handle);
    CHECK(g && g->dynamic && mImpl->mDynamicIsUpdate);
    g->historyDiscontinuous = true;
}

uint64_t GPUScene::GetReprojectionHistoryKey(HistoryDomain domain) const
{
    auto lights = domain == HistoryDomain::Surface ? mImpl->mLightHistoryHash : mImpl->mSunMotionLightHash;
    auto probes = domain == HistoryDomain::RasterLighting ? mImpl->mSunMotionProbeHash : mLastUpdateResult.probeHash;
    return FNV1a64(mImpl->mInstanceHistoryHash, mLastUpdateResult.materialsHash, lights,
                   mLastUpdateResult.volumesHash, probes, mLastUpdateResult.reflectionHash,
                   mImpl->mDynamicHistoryRevision, mImpl->mLODRevision);
}

float GPUScene::UpdateSunConfidence(float3& previousSun) const
{
    float3 sun(0);
    if (mLastUpdateResult.rasterMainLight)
        sun = mCommittedLights[mLastUpdateResult.rasterMainLight].direction;
    // For small rotations the chord between unit directions approximates radians.
    float confidence = std::max(0.f, 1 - 100 * length(sun - previousSun));
    previousSun = sun;
    return confidence;
}

uint32_t GPUScene::UpdateSunHistoryLimit(float3& previousSun) const
{
    // N prior frames contribute N/(N+1) of a running mean. Limit that weight during motion.
    float c = UpdateSunConfidence(previousSun);
    if (c <= 0) return 0;
    if (c >= 1) return UINT32_MAX;
    return std::max(1u, uint32_t(std::round(c / (1 - c))));
}

void GPUScene::PrepareViewMotionHistory(RendererUBO& view, uint64_t& lastSample)
{
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    if (lastSample == mImpl->mSceneSample && !mImpl->mHoldMotionHistory)
        view.previousPoses = {};
    lastSample = mImpl->mSceneSample;
    if (mImpl->mPosesPending)
    {
        mImpl->mRenderedPoses.swap(mImpl->mPendingPoses);
        mImpl->mPosesPending = false;
    }
}

void GPUScene::PrepareGeometryHistory(Vector<HistoryCapture>& captures)
{
    std::lock_guard<Mutex> lock(mImpl->mUploadStateMutex);
    CHECK(!mImpl->mDynamicIsUpdate);
    captures.clear();
    for (uint32_t slot : mImpl->mDynamicGeometries)
    {
        auto& g = mImpl->mGeometry[slot];
        bool const curve = g.type == kGSInstanceTypeCurve;
        uint32_t const destination = curve ? g.curve.historyOffset : g.mesh.historyOffset;
        if (destination == UINT32_MAX)
            continue;
        if (mImpl->mHoldMotionHistory && !g.pendingStreams && !g.historyDiscontinuous && g.lastHistoryState != UINT32_MAX)
            continue;
        auto const vertices = curve ? g.curve.vertices : g.mesh.vertices;
        using Geometry = GPUScene::Details::Geometry;
        auto state = GSGeometryHistoryState::Invalid;
        if (g.HasCompletePose() && !g.historyDiscontinuous)
            state = (g.pendingStreams & (Geometry::Positions | Geometry::Leaves))
                ? GSGeometryHistoryState::Captured : GSGeometryHistoryState::Unchanged;
        if (state == GSGeometryHistoryState::Captured || to_integer(state) != g.lastHistoryState)
        {
            uint32_t const stride = curve ? sizeof(FCurveDOTSVertex) : sizeof(FDynamicVertex);
            captures.push_back({vertices.offset, vertices.count, stride, g.curve.leaves.offset,
                                g.curve.leaves.count, destination, state});
        }
        g.lastHistoryState = to_integer(state);
        g.initializedStreams |= g.pendingStreams;
        g.pendingStreams = 0;
        g.historyDiscontinuous = false;
    }
}
