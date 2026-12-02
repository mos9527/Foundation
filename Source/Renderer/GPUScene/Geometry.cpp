#include "Details.hpp"
#include <cstring>

static void FreelistPush(Vector<uint32_t>& freelist, uint32_t slot) { freelist.push_back(slot); }

size_t GPUScene::CalculateMeshPrimitiveSize(FSerializedMesh const& src)
{
    uint64_t lod0Size = src.lods.empty() ? 0 : src.lods[0].indices.decodedSize;
    return sizeof(GSMesh) + src.vertices.decodedSize + lod0Size + src.dagGroups.decodedSize +
        src.dagMeshlets.decodedSize + src.dagMeshletVtx.decodedSize + src.dagMeshletTri.decodedSize +
        src.emissiveMeshlets.decodedSize + src.emissiveAliases.decodedSize + src.emissivePrimitiveMap.decodedSize;
}

size_t GPUScene::CalculateCurvePrimitiveSize(FSerializedCurve const& src)
{
    return sizeof(GSCurveSet) + src.vertices.decodedSize + src.indices.decodedSize + src.leaves.decodedSize;
}

void GPUScene::Details::FlushDirectGeometryUpload()
{
    if (!mDirectGeometryUpload)
        return;
    std::lock_guard<Mutex> lock(mUploadStateMutex);
    mPrimitive->Flush();
}

GPUScene::Result GPUScene::Details::ReserveMesh(FSerializedMesh const& src, GSMesh& outData, uint32_t& outOffset)
{
    if (src.lods.empty() || !src.bounds.IsValid())
        return Result::InvalidInput;
    auto const& lod0 = src.lods[0];
    const size_t size = GPUScene::CalculateMeshPrimitiveSize(src);
    constexpr size_t kAlign = 4;
    uint64_t base = mPrimitive->Allocate(size, kAlign);
    if (base == UINT32_MAX)
    {
        LOG(GPUScene, LogError, "Primitive buffer overflow for serialized mesh. Need {} bytes, {} used of {}", size,
            mPrimitive->GetUsedBytes(), mPrimitive->Capacity());
        return Result::OutOfMemory;
    }
    outOffset = static_cast<uint32_t>(base);

    // Compute the shader header / absolute sub-offsets. The byte layout here MUST match
    // StageMesh, which derives local offsets from the header.
    outData = GSMesh{};
    uint32_t cursor = 0;
    auto Skip = [&](size_t bytes)
    {
        uint32_t off = cursor;
        cursor += static_cast<uint32_t>(bytes);
        return off;
    };
    Skip(sizeof(GSMesh));
    outData.vertices.count = src.vertexCount;
    outData.vertices.offset = outOffset + Skip(static_cast<size_t>(src.vertices.decodedSize));
    outData.indices.count = lod0.indexCount;
    outData.indices.offset = outOffset + Skip(static_cast<size_t>(lod0.indices.decodedSize));
    outData.groups.count = src.dagGroups.count;
    outData.groups.offset = outOffset + Skip(static_cast<size_t>(src.dagGroups.decodedSize));
    outData.meshlets.count = src.dagMeshlets.count;
    outData.meshlets.offset = outOffset + Skip(static_cast<size_t>(src.dagMeshlets.decodedSize));
    outData.meshletVtxOffset = outOffset + Skip(static_cast<size_t>(src.dagMeshletVtx.decodedSize));
    outData.meshletGlobalIndex = mMeshletGlobalCounter;
    mMeshletGlobalCounter += outData.meshlets.count;
    outData.emissiveMeshlets.count = src.emissiveMeshlets.count;
    outData.emissiveMeshlets.offset = outOffset + Skip(static_cast<size_t>(src.emissiveMeshlets.decodedSize));
    outData.emissiveAliases.count = src.emissiveAliases.count;
    outData.emissiveAliases.offset = outOffset + Skip(static_cast<size_t>(src.emissiveAliases.decodedSize));
    outData.emissivePrimitiveMap.count = src.emissivePrimitiveMap.count;
    outData.emissivePrimitiveMap.offset =
        outOffset + Skip(static_cast<size_t>(src.emissivePrimitiveMap.decodedSize));
    outData.meshletTriOffset = outOffset + Skip(static_cast<size_t>(src.dagMeshletTri.decodedSize));
    outData.boundsCenter = (src.bounds.min + src.bounds.max) * 0.5f;
    outData.boundsExtent = (src.bounds.max - src.bounds.min) * 0.5f;
    CHECK_MSG(cursor == size, "Mesh layout mismatch: expected {} got {}", size, cursor);
    return Result::InProgress;
}

size_t GPUScene::Details::StageMesh(ImmediateUpload::UploadBatch* batch, FSerializedMesh const& src, GSMesh const& header,
                               uint32_t offset, Vector<BlobCopyTask>& outWrites)
{
    const size_t size = GPUScene::CalculateMeshPrimitiveSize(src);
    auto dst = mPrimitive->Resolve(offset, size);
    char* ptr = nullptr;
    if (mDirectGeometryUpload)
    {
        ptr = dst.buffer->Map<char>() + dst.offset;
    }
    else
    {
        if (batch->ptr + size > batch->end)
            return 0;
        ptr = batch->Upload(dst.buffer, size, dst.offset);
        CHECK(ptr != nullptr);
    }
    // The header is a trivial copy, written inline; only payloads need threaded decode.
    std::memcpy(ptr, &header, sizeof(GSMesh));
    auto AppendBlobWrite = [&](FBlobRef const& blob, uint32_t absOffset)
    { outWrites.push_back({blob, ptr + (absOffset - offset), static_cast<size_t>(blob.decodedSize)}); };
    auto const& lod0 = src.lods[0];
    AppendBlobWrite(src.vertices, header.vertices.offset);
    AppendBlobWrite(lod0.indices, header.indices.offset);
    AppendBlobWrite(src.dagGroups, header.groups.offset);
    AppendBlobWrite(src.dagMeshlets, header.meshlets.offset);
    AppendBlobWrite(src.dagMeshletVtx, header.meshletVtxOffset);
    AppendBlobWrite(src.dagMeshletTri, header.meshletTriOffset);
    AppendBlobWrite(src.emissiveMeshlets, header.emissiveMeshlets.offset);
    AppendBlobWrite(src.emissiveAliases, header.emissiveAliases.offset);
    AppendBlobWrite(src.emissivePrimitiveMap, header.emissivePrimitiveMap.offset);
    return size;
}

GPUScene::Result GPUScene::Details::ReserveCurve(FSerializedCurve const& src, GSCurveSet& outData, uint32_t& outOffset)
{
    static_assert(sizeof(FCurveDOTSVertex) == 8);
    static_assert(sizeof(FCurveLeaf) == 40);

    if (src.vertices.decodedSize == 0 || src.indices.count == 0 || src.leaves.count == 0)
        return Result::InvalidInput;
    CHECK_MSG(src.vertices.stride == sizeof(FCurveDOTSVertex), "Serialized curve vertex stride mismatch");
    CHECK_MSG(src.indices.stride == sizeof(uint32_t), "Serialized curve index stride mismatch");
    CHECK_MSG(src.leaves.stride == sizeof(FCurveLeaf), "Serialized curve leaf stride mismatch");
    CHECK_MSG(src.vertices.decodedSize == sizeof(FCurveDOTSVertex) * src.vertices.count,
              "Serialized curve vertex blob size mismatch");
    CHECK_MSG(src.indices.decodedSize == sizeof(uint32_t) * src.indices.count,
              "Serialized curve index blob size mismatch");
    CHECK_MSG(src.leaves.decodedSize == sizeof(FCurveLeaf) * src.leaves.count,
              "Serialized curve leaf blob size mismatch");
    CHECK_MSG(src.indices.count % 3 == 0, "Serialized curve index count must be a multiple of 3");
    CHECK_MSG(src.indices.count == src.leaves.count * 12,
              "Serialized curve DOTS expects 12 indices per leaf; got {} indices for {} leaves", src.indices.count,
              src.leaves.count);

    const size_t size = GPUScene::CalculateCurvePrimitiveSize(src);
    constexpr size_t kAlign = 4;
    uint64_t base = mPrimitive->Allocate(size, kAlign);
    if (base == UINT32_MAX)
    {
        LOG(GPUScene, LogError, "Primitive buffer overflow for serialized curve. Need {} bytes, {} used of {}", size,
            mPrimitive->GetUsedBytes(), mPrimitive->Capacity());
        return Result::OutOfMemory;
    }
    outOffset = static_cast<uint32_t>(base);

    outData = GSCurveSet{};
    uint32_t cursor = 0;
    auto Skip = [&](size_t bytes)
    {
        uint32_t off = cursor;
        cursor += static_cast<uint32_t>(bytes);
        return off;
    };
    Skip(sizeof(GSCurveSet));
    outData.vertices.count = static_cast<uint32_t>(src.vertices.count);
    outData.vertices.offset = outOffset + Skip(static_cast<size_t>(src.vertices.decodedSize));
    outData.indices.count = static_cast<uint32_t>(src.indices.count);
    outData.indices.offset = outOffset + Skip(static_cast<size_t>(src.indices.decodedSize));
    outData.leaves.count = static_cast<uint32_t>(src.leaves.count);
    outData.leaves.offset = outOffset + Skip(static_cast<size_t>(src.leaves.decodedSize));
    CHECK_MSG(cursor == size, "Curve layout mismatch: expected {} got {}", size, cursor);
    return Result::InProgress;
}

size_t GPUScene::Details::StageCurve(ImmediateUpload::UploadBatch* batch, FSerializedCurve const& src,
                                GSCurveSet const& header, uint32_t offset, Vector<BlobCopyTask>& outWrites)
{
    const size_t size = GPUScene::CalculateCurvePrimitiveSize(src);
    auto dst = mPrimitive->Resolve(offset, size);
    char* ptr = nullptr;
    if (mDirectGeometryUpload)
    {
        ptr = dst.buffer->Map<char>() + dst.offset;
    }
    else
    {
        if (batch->ptr + size > batch->end)
            return 0;
        ptr = batch->Upload(dst.buffer, size, dst.offset);
        CHECK(ptr != nullptr);
    }
    std::memcpy(ptr, &header, sizeof(GSCurveSet));
    auto AppendBlobWrite = [&](FBlobRef const& blob, char* dstPtr)
    { outWrites.push_back({blob, dstPtr, static_cast<size_t>(blob.decodedSize)}); };
    AppendBlobWrite(src.vertices, ptr + (header.vertices.offset - offset));
    AppendBlobWrite(src.indices, ptr + (header.indices.offset - offset));
    AppendBlobWrite(src.leaves, ptr + (header.leaves.offset - offset));
    return size;
}

static FSerializedBounds BuildMeshBounds(FImportedMesh const& mesh)
{
    if (mesh.vertices.empty())
        return {};

    FSerializedBounds bounds = FSerializedBounds::Empty();
    for (FVertex const& vertex : mesh.vertices)
        bounds += vertex.position;
    return bounds;
}

static Pair<FSerializedMesh, Vector<unsigned char>> SerializedFromMesh(FImportedMesh const& mesh, Allocator* alloc)
{
    CHECK_MSG(mesh.IsQuantized(), "Mesh input is not quantized");

    FSerializedMesh desc(alloc);
    desc.bounds = BuildMeshBounds(mesh);
    desc.vertexCount = static_cast<uint32_t>(mesh.verticesQuantized.size());

    Vector<unsigned char> payload(alloc);
    MemoryBlobSerializer serializer(payload);

    desc.vertices = serializer.AppendArray(mesh.verticesQuantized);

    desc.lods.reserve(mesh.lods.size());
    for (auto const& lod : mesh.lods)
    {
        FSerializedMeshLOD& lodDesc = desc.lods.emplace_back();
        lodDesc.indexCount = static_cast<uint32_t>(lod.indices.size());
        lodDesc.indices = serializer.AppendArray(lod.indices);
    }

    desc.dagGroups = serializer.AppendArray(mesh.dag.groups);
    desc.dagMeshlets = serializer.AppendArray(mesh.dag.meshlets);
    desc.dagMeshletTri = serializer.AppendArray(mesh.dag.meshletTri);
    desc.dagMeshletVtx = serializer.AppendArray(mesh.dag.meshletVtx);
    desc.emissiveMeshlets = serializer.AppendArray(mesh.dag.emissiveMeshlets);
    desc.emissiveAliases = serializer.AppendArray(mesh.dag.emissiveAliases);
    desc.emissivePrimitiveMap = serializer.AppendArray(mesh.dag.emissivePrimitiveMap);

    return {desc, std::move(payload)};
}

GPUScene::Result GPUScene::Details::Upload(FBlobDeserializer* blobs, FSerializedMesh const& source,
                                      GeometryHandle& outHandle)
{
    CHECK(blobs != nullptr);
    PendingGeometryUpload pending;
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        GSMesh header{};
        uint32_t offset = 0;
        Result r = ReserveMesh(source, header, offset);
        if (r != Result::InProgress)
            return r;
        uint32_t slot = FreelistPop(mGeometry, mGeometryFreelist);
        if (slot == UINT32_MAX)
            return Result::OutOfMemory;
        Geometry& g = mGeometry[slot];
        uint32_t version = g.version;
        g = Geometry{};
        g.version = version;
        g.type = kGSInstanceTypeMesh;
        g.blas = UINT32_MAX;
        g.offset = offset;
        g.mesh = header;
        CHECK_MSG(blobs->ReadArray(source.emissiveMeshlets, g.emissiveMeshlets, mAllocator),
                  "Failed to decode emissive meshlet metadata");
        uint64_t expectedAliasOffset = 0u;
        for (FEmissiveMeshlet const& emitter : g.emissiveMeshlets)
        {
            CHECK_MSG(emitter.meshletIndex < source.dagMeshlets.count, "Emissive meshlet index out of range");
            CHECK_MSG(emitter.triCount <= kMeshletMaxTriangles, "Emissive meshlet triangle count out of range");
            CHECK_MSG(emitter.aliasOffset == expectedAliasOffset, "Emissive meshlet aliases are not contiguous");
            CHECK_MSG(static_cast<uint64_t>(emitter.aliasOffset) + emitter.triCount <= source.emissiveAliases.count,
                      "Emissive meshlet alias range out of bounds");
            expectedAliasOffset += emitter.triCount;
        }
        CHECK_MSG(expectedAliasOffset == source.emissiveAliases.count, "Emissive alias count mismatch");
        CHECK_MSG(source.emissiveMeshlets.count == 0u
                      ? source.emissivePrimitiveMap.count == 0u
                      : source.emissivePrimitiveMap.count == source.lods[0].indexCount / 3u,
                  "Emissive primitive map does not match emissive meshlets");
        g.state = ResourceState::Queued;
        g.live = true;
        outHandle = {slot, version};
        pending = {.handle = outHandle,
                   .blobs = *blobs,
                   .mesh = &source,
                   .curve = nullptr,
                   .footprint = mDirectGeometryUpload ? 1 : GPUScene::CalculateMeshPrimitiveSize(source)};
    }
    EnqueueUpload(mUploadGeometryQueue, std::move(pending));
    return Result::InProgress;
}

GPUScene::Result GPUScene::Details::Upload(FBlobDeserializer* blobs, FSerializedCurve const& source,
                                      GeometryHandle& outHandle)
{
    CHECK(blobs != nullptr);
    PendingGeometryUpload pending;
    {
        std::lock_guard<Mutex> lock(mUploadStateMutex);
        GSCurveSet header{};
        uint32_t offset = 0;
        Result r = ReserveCurve(source, header, offset);
        if (r != Result::InProgress)
            return r;
        uint32_t slot = FreelistPop(mGeometry, mGeometryFreelist);
        if (slot == UINT32_MAX)
            return Result::OutOfMemory;
        Geometry& g = mGeometry[slot];
        uint32_t version = g.version;
        g = Geometry{};
        g.version = version;
        g.type = kGSInstanceTypeCurve;
        g.blas = UINT32_MAX;
        g.offset = offset;
        g.curve = header;
        g.state = ResourceState::Queued;
        g.live = true;
        outHandle = {slot, version};
        const size_t footprint = GPUScene::CalculateCurvePrimitiveSize(source);
        pending = {.handle = outHandle,
                   .blobs = *blobs,
                   .mesh = nullptr,
                   .curve = &source,
                   .footprint = mDirectGeometryUpload ? 1 : footprint};
    }
    EnqueueUpload(mUploadGeometryQueue, std::move(pending));
    return Result::InProgress;
}

GPUScene::Result GPUScene::Details::Upload(FImportedMesh const& source, GeometryHandle& outHandle)
{
    CHECK_MSG(source.IsQuantized(), "FImportedMesh upload requires quantized vertices");
    CHECK_MSG(!source.lods.empty() && !source.dag.meshlets.empty(),
              "FImportedMesh upload requires clustered LOD0 geometry");
    CHECK_MSG(source.dag.emissivePrimitiveMap.size() == source.lods[0].indices.size() / 3u,
              "FImportedMesh upload requires emissive meshlet metadata");
    if (source.vertices.empty())
        return Result::InvalidInput;

    auto [adaptor, payload] = SerializedFromMesh(source, mAllocator);
    FBlobDeserializer blobs(Span<const unsigned char>(payload.data(), payload.size()));
    Result r = Upload(&blobs, adaptor, outHandle);
    if (r != Result::InProgress)
        return r;
    Join();
    return Result::Ready;
}

GPUScene::Result GPUScene::Details::Query(GeometryHandle handle) const
{
    Geometry const* g = ResolveGeometry(handle);
    if (!g)
        return Result::InvalidHandle;
    switch (g->state)
    {
    case ResourceState::Ready:
        return Result::Ready;
    case ResourceState::Failed:
        return Result::DecodeFailed;
    default:
        return Result::InProgress;
    }
}

GPUScene::Result GPUScene::Details::Allocate(uint32_t vertexCount, uint32_t indexCount, GeometryHandle& outHandle,
                                        bool isGpu, GPUScene::GeometryHistory history)
{
    if (vertexCount == 0 || indexCount == 0 || (indexCount % 3u) != 0u)
        return Result::InvalidInput;

    uint64_t const vtxBytes64 = static_cast<uint64_t>(vertexCount) * sizeof(FQVertex);
    uint64_t const idxBytes64 = static_cast<uint64_t>(indexCount) * sizeof(uint32_t);
    uint64_t const footprint64 = sizeof(GSMesh) + vtxBytes64 + idxBytes64;
    bool const tracked = history == GPUScene::GeometryHistory::KeepPositionHistory;
    uint64_t const historyBytes = tracked ? sizeof(uint32_t) + uint64_t(vertexCount) * 8u : 0;
    uint64_t const stride64 = AlignUp(footprint64 + historyBytes, 16ull);
    if (vtxBytes64 > UINT32_MAX || idxBytes64 > UINT32_MAX || stride64 > UINT32_MAX)
        return Result::InvalidInput;

    uint32_t const vtxBytes = static_cast<uint32_t>(vtxBytes64);
    uint32_t const stride = static_cast<uint32_t>(stride64);

    std::lock_guard<Mutex> lock(mUploadStateMutex);
    GeometryHandle handle{};
    Geometry* gp = nullptr;
    {
        uint64_t base = mDynamicPrimitive->Allocate(stride, 16);
        if (base == UINT32_MAX)
        {
            LOG(GPUScene, LogError, "Dynamic geometry overflow. Need {} bytes, {} used of {}", stride,
                mDynamicPrimitive->GetUsedBytes(), mDynamicPrimitive->Capacity());
            return Result::OutOfMemory;
        }
        uint32_t slot = FreelistPop(mGeometry, mGeometryFreelist);
        if (slot == UINT32_MAX)
        {
            mDynamicPrimitive->Free(base);
            return Result::OutOfMemory;
        }
        Geometry& g = mGeometry[slot];
        uint32_t const version = g.version;
        g = Geometry{}; // releases any retained handles from a recycled slot
        g.version = version;
        g.type = kGSInstanceTypeMesh;
        g.dynamic = true;
        g.isGpu = isGpu;
        g.blas = UINT32_MAX;
        g.offset = static_cast<uint32_t>(base);
        g.dynamicVtxBytes = vtxBytes;
        g.mesh = GSMesh{};
        g.mesh.vertices.count = vertexCount;
        g.mesh.indices.count = indexCount;
        g.live = true;
        g.uploadHeader = true;
        g.state = ResourceState::Ready;
        handle = {slot, version};
        gp = &g;
        mDynamicGeometries.push_back(slot);
    }
    Geometry& g = *gp;

    if (tracked)
        g.mesh.historyOffset = g.offset + static_cast<uint32_t>(footprint64);
    g.mesh.vertices.offset = g.offset + sizeof(GSMesh);
    g.mesh.indices.offset = g.mesh.vertices.offset + g.dynamicVtxBytes;
    AllocateDynamicBLAS(g);
    outHandle = handle;
    return Result::Ready;
}

GPUScene::Result GPUScene::Details::Allocate(uint32_t vertexCount, uint32_t indexCount, uint32_t leafCount,
                                        GeometryHandle& outHandle, bool isGpu, GPUScene::GeometryHistory history)
{
    uint64_t const expectedIndexCount = static_cast<uint64_t>(leafCount) * 12u;
    if (vertexCount == 0 || leafCount == 0 || expectedIndexCount > UINT32_MAX ||
        indexCount != static_cast<uint32_t>(expectedIndexCount))
        return Result::InvalidInput;

    uint64_t const vtxBytes64 = static_cast<uint64_t>(vertexCount) * sizeof(FCurveDOTSVertex);
    uint64_t const idxBytes64 = static_cast<uint64_t>(indexCount) * sizeof(uint32_t);
    uint64_t const leafBytes64 = static_cast<uint64_t>(leafCount) * sizeof(FCurveLeaf);
    uint64_t const footprint64 = sizeof(GSCurveSet) + vtxBytes64 + idxBytes64 + leafBytes64;
    bool const tracked = history == GPUScene::GeometryHistory::KeepPositionHistory;
    uint64_t const historyBytes = tracked ? sizeof(uint32_t) + vtxBytes64 + leafBytes64 : 0;
    uint64_t const stride64 = AlignUp(footprint64 + historyBytes, 16ull);
    if (vtxBytes64 > UINT32_MAX || idxBytes64 > UINT32_MAX || leafBytes64 > UINT32_MAX || stride64 > UINT32_MAX)
        return Result::InvalidInput;

    std::lock_guard<Mutex> lock(mUploadStateMutex);
    GeometryHandle handle{};
    Geometry* gp = nullptr;
    {
        uint64_t base = mDynamicPrimitive->Allocate(static_cast<uint32_t>(stride64), 16);
        if (base == UINT32_MAX)
            return Result::OutOfMemory;
        uint32_t slot = FreelistPop(mGeometry, mGeometryFreelist);
        if (slot == UINT32_MAX)
        {
            mDynamicPrimitive->Free(base);
            return Result::OutOfMemory;
        }
        Geometry& g = mGeometry[slot];
        uint32_t const version = g.version;
        g = Geometry{};
        g.version = version;
        g.type = kGSInstanceTypeCurve;
        g.dynamic = true;
        g.isGpu = isGpu;
        g.blas = UINT32_MAX;
        g.offset = static_cast<uint32_t>(base);
        g.dynamicVtxBytes = static_cast<uint32_t>(vtxBytes64);
        g.curve.vertices.count = vertexCount;
        g.curve.indices.count = indexCount;
        g.curve.leaves.count = leafCount;
        g.live = true;
        g.uploadHeader = true;
        g.state = ResourceState::Ready;
        handle = {slot, version};
        gp = &g;
        mDynamicGeometries.push_back(slot);
    }
    Geometry& g = *gp;
    if (tracked)
        g.curve.historyOffset = g.offset + static_cast<uint32_t>(footprint64);
    g.curve.vertices.offset = g.offset + sizeof(GSCurveSet);
    g.curve.indices.offset = g.curve.vertices.offset + g.dynamicVtxBytes;
    g.curve.leaves.offset = g.curve.indices.offset + static_cast<uint32_t>(idxBytes64);
    AllocateDynamicBLAS(g);
    outHandle = handle;
    return Result::Ready;
}

GPUScene::Details::Geometry* GPUScene::Details::ResolveGeometry(GeometryHandle handle)
{
    if (!handle.IsValid() || handle.index >= mGeometry.size())
        return nullptr;
    Geometry& g = mGeometry[handle.index];
    if (!g.live || (handle.version != 0 && g.version != handle.version))
        return nullptr;
    return &g;
}

GPUScene::Details::Geometry const* GPUScene::Details::ResolveGeometry(GeometryHandle handle) const
{
    return const_cast<Details*>(this)->ResolveGeometry(handle);
}

void GPUScene::Details::FreeGeometry(uint32_t slot)
{
    mTLASDirty = true;
    CHECK(slot < mGeometry.size());
    Geometry& g = mGeometry[slot];
    if (!g.live)
        return;
    if (g.dynamic)
    {
        if (mDynamicPrimitive)
            mDynamicPrimitive->Free(g.offset);
        if (g.blas < mBLASes.size())
        {
            mBLASes[g.blas].Reset();
            FreelistPush(mBLASFreelist, g.blas);
        }
        g.dynamicBLASBuffer.Reset();
        g.dynamicBLASScratch.Reset();
        for (size_t i = 0; i < mDynamicGeometries.size(); ++i)
            if (mDynamicGeometries[i] == slot)
            {
                mDynamicGeometries[i] = mDynamicGeometries.back();
                mDynamicGeometries.pop_back();
                break;
            }
    }
    else
    {
        mPrimitive->Free(g.offset);
        if (g.type == kGSInstanceTypeCurve)
        {
            if (g.blas < mCurveBLASes.size())
            {
                mCurveBLASes[g.blas].Reset();
                FreelistPush(mCurveBLASFreelist, g.blas);
            }
        }
        else if (g.blas < mBLASes.size())
        {
            mBLASes[g.blas].Reset();
            FreelistPush(mBLASFreelist, g.blas);
        }
    }
    g.live = false;
    g.dynamic = false;
    g.state = ResourceState::Queued;
    ++g.version;
    FreelistPush(mGeometryFreelist, slot);
}
