import ICommon;
import IFlags;
import IGPUScene;
import IGPUMesh;

// Only the standalone visibility probe defines VBD_STAGE. Its fixed scene has one
// meshlet per instance. Report invalid input before the next device pointer load.
// A task is append-only across both Hi-Z stages. Its lane identifies the actual LOD meshlet
// (or implicit range) even after the next cull overwrites the compacted draw list.
public uint2 RasterTaskIndices(StructuredBuffer<MeshletTaskWork> tasks, uint lane)
{
#ifdef VBD_STAGE
    if (lane / kMeshWorkGroupSize >= kMaxMeshletTaskWorkCount)
    {
        if (WaveIsFirstLane()) printf("[VBD] INVALID stage=%u lane=%u\n", uint(VBD_STAGE), lane);
        return 0;
    }
#endif
    MeshletTaskWork task = tasks[lane / kMeshWorkGroupSize];
#ifdef VBD_STAGE
    if (lane % kMeshWorkGroupSize >= task.numMeshlets)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u lane=%u instance=%u first=%u count=%u\n",
                   uint(VBD_STAGE), lane, task.instanceID, task.firstMeshlet, task.numMeshlets);
        return 0;
    }
#endif
    return uint2(task.firstMeshlet + lane % kMeshWorkGroupSize, task.instanceID);
}

public struct RasterMeshlet
{
    public GSInstance instance;
    public FPositionFrame frame;
    public uint64_t vertexBase, indexBase, triangleBase, uv1Base, leafBase;
    public uint vertexCount, triangleCount;
#ifdef VBD_STAGE
    // The index stream addresses the whole mesh. vertexCount only counts meshlet-local corners.
    public uint meshVertexCount;
#endif
    public float4 lightmapST;
    public uint meshletID, instanceID;
};

public RasterMeshlet LoadRasterMeshlet(UBO view, ByteAddressBuffer instances, ByteAddressBuffer primitive,
                                       ByteAddressBuffer dynamicPrimitives, uint2 indices)
{
#ifdef VBD_STAGE
    if (indices.y - view.instances.offset >= view.instances.count)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u first=%u count=%u\n",
                   uint(VBD_STAGE), indices.y, view.instances.offset, view.instances.count);
        indices = uint2(0, view.instances.offset);
    }
#endif
    RasterMeshlet m;
    m.lightmapST = 0;
    m.triangleBase = m.uv1Base = m.leafBase = 0;
    m.instanceID = indices.y;
    m.instance = GSLoad<GSInstance>(instances, indices.y);
    bool dynamic = GSInstanceIsDynamic(m.instance);
    bool curve = GSInstanceType(m.instance) == kGSInstanceTypeCurve;
    GSMesh mesh = {};
    if (curve)
    {
        GSCurveSet c = GSLoadPrimitive<GSCurveSet>(primitive, dynamicPrimitives, dynamic, m.instance.resourceOffset);
        mesh.indices = c.indices;
        mesh.vertices = c.vertices;
        if (dynamic)
            m.leafBase = GSResolvePrimitiveAddress(dynamicPrimitives, c.leaves.offset);
        else
            m.leafBase = GSResolvePrimitiveAddress(primitive, c.leaves.offset);
    }
    else
    {
        GSLightmapBinding binding = RasterMeshBinding(view, m.instance, indices.y);
        m.lightmapST = binding.scaleOffset;
        mesh = GSLoadPrimitive<GSMesh>(primitive, dynamicPrimitives, dynamic && binding.scaleOffset.x == 0,
                                       binding.primitiveOffset);
    }
    m.frame = mesh.frame;
#ifdef VBD_STAGE
    m.meshVertexCount = mesh.vertices.count;
    if (!dynamic && !curve && indices.x >= mesh.meshlets.count)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u meshlet=%u count=%u\n",
                   uint(VBD_STAGE), indices.y, indices.x, mesh.meshlets.count);
        indices.x = 0;
    }
#endif
    uint indexOffset;
    m.meshletID = mesh.meshletGlobalIndex + indices.x;
    if (dynamic || curve)
    {
        uint first = indices.x * kImplicitMeshletIndices;
        indexOffset = mesh.indices.offset + first * sizeof(uint);
        m.vertexCount = min(kImplicitMeshletIndices, mesh.indices.count - first);
        m.triangleCount = m.vertexCount / 3;
    }
    else
    {
        FMeshlet desc = GSLoadPrimitive<FMeshlet>(primitive, mesh.meshlets.offset + indices.x * sizeof(FMeshlet));
#ifdef VBD_STAGE
        if (desc.vtxCount > kImplicitMeshletIndices || desc.triCount > kMeshletMaxTriangles)
        {
            if (WaveIsFirstLane())
                printf("[VBD] INVALID stage=%u instance=%u meshlet=%u vertices=%u triangles=%u\n",
                       uint(VBD_STAGE), indices.y, indices.x, desc.vtxCount, desc.triCount);
            desc.vtxCount = desc.triCount = 0;
        }
#endif
        indexOffset = mesh.meshletVtxOffset + desc.vtxOffset * sizeof(uint);
        m.triangleBase = GSResolvePrimitiveAddress(primitive, mesh.meshletTriOffset + desc.triOffset);
        m.vertexCount = desc.vtxCount;
        m.triangleCount = desc.triCount;
    }
    // Each stream allocation is physically contiguous, including across page boundaries.
    // Resolve the page table once for the whole meshlet or visible triangle.
    if (dynamic && m.lightmapST.x == 0)
    {
        m.vertexBase = GSResolvePrimitiveAddress(dynamicPrimitives, mesh.vertices.offset);
        m.indexBase = GSResolvePrimitiveAddress(dynamicPrimitives, indexOffset);
    }
    else
    {
        m.vertexBase = GSResolvePrimitiveAddress(primitive, mesh.vertices.offset);
        m.indexBase = GSResolvePrimitiveAddress(primitive, indexOffset);
        if (m.lightmapST.x > 0)
            m.uv1Base = GSResolvePrimitiveAddress(primitive, mesh.uv1Offset);
    }
    return m;
}

public uint3 RasterCorners(RasterMeshlet m, uint triangle)
{
#ifdef VBD_STAGE
    if (triangle >= m.triangleCount)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u meshlet=%u triangle=%u count=%u\n",
                   uint(VBD_STAGE), m.instanceID, m.meshletID, triangle, m.triangleCount);
        return 0;
    }
#endif
    if (GSInstanceIsDynamic(m.instance) || GSInstanceType(m.instance) == kGSInstanceTypeCurve)
        return triangle * 3 + uint3(0, 1, 2);
    MIndex tri = Ptr<MIndex, Access.Read, AddressSpace.Device>(m.triangleBase)[triangle];
#ifdef VBD_STAGE
    if (any(uint3(tri.v0, tri.v1, tri.v2) >= m.vertexCount))
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u meshlet=%u triangle=%u corners=%u,%u,%u count=%u\n",
                   uint(VBD_STAGE), m.instanceID, m.meshletID, triangle, uint(tri.v0), uint(tri.v1), uint(tri.v2), m.vertexCount);
        return 0;
    }
#endif
    return uint3(tri.v0, tri.v1, tri.v2);
}

public struct RasterVertexData
{
    public float4 pos;
    public float3 normal, tangent, bitangent;
    public float2 uv, lightmapUV, coverageOffset;
};

// The visibility variants consume only clip position and (for masked draws) coverage inputs.
// Resolve and forward shading use the same decode and vertex transform before interpolation.
public RasterVertexData RasterVertex(UBO view, RasterMeshlet m, uint corner)
{
    GSInstance inst = m.instance;
    float3 position, normal, tangent, bitangent;
    float handedness;
    float2 uv;
#ifdef VBD_STAGE
    if (corner >= m.vertexCount)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u meshlet=%u corner=%u count=%u\n",
                   uint(VBD_STAGE), m.instanceID, m.meshletID, corner, m.vertexCount);
        RasterVertexData empty = {};
        return empty;
    }
#endif
    uint index = Ptr<uint, Access.Read, AddressSpace.Device>(m.indexBase)[corner];
#ifdef VBD_STAGE
    if (index >= m.meshVertexCount)
    {
        if (WaveIsFirstLane())
            printf("[VBD] INVALID stage=%u instance=%u meshlet=%u corner=%u index=0x%x limit=%u ib=0x%lx vb=0x%lx\n",
                   uint(VBD_STAGE), m.instanceID, m.meshletID, corner, index, m.meshVertexCount, m.indexBase, m.vertexBase);
        RasterVertexData empty = {};
        return empty;
    }
#if VBD_STAGE == 1
    if (view.frameNumber == 0 && m.instanceID - view.instances.offset < 2 && corner == 0)
        printf("[VBD] mesh instance=%u meshlet=%u index=%u limit=%u ib=0x%lx vb=0x%lx\n",
               m.instanceID, m.meshletID, index, m.meshVertexCount, m.indexBase, m.vertexBase);
#endif
#endif
    if (GSInstanceType(inst) == kGSInstanceTypeCurve)
    {
        position = float3(Ptr<FCurveDOTSVertex, Access.Read, AddressSpace.Device>(m.vertexBase)[index].position);
        FCurveLeaf leaf = Ptr<FCurveLeaf, Access.Read, AddressSpace.Device>(m.leafBase)[index / 8u];
        GSDecodeCurveVertex(index, position, leaf, normal, tangent, bitangent, uv);
        handedness = sign(dot(cross(normal, tangent), bitangent));
    }
    else
    {
        bool dynamicPages = GSInstanceIsDynamic(inst) && m.lightmapST.x == 0;
        FDynamicVertex v;
        if (dynamicPages)
            v = Ptr<FDynamicVertex, Access.Read, AddressSpace.Device>(m.vertexBase)[index];
        else
            v = ExpandStaticVertex(m.frame, Ptr<FQVertex, Access.Read, AddressSpace.Device>(m.vertexBase)[index]);
        DecodeMeshVertex(v, position, normal, tangent, handedness, uv);
    }
    position = inst.rotation.rotate(position * inst.scale) + inst.transform;
    normal = normalize(inst.rotation.rotate(normal / inst.scale));
    tangent = normalize(inst.rotation.rotate(tangent * inst.scale));
    handedness *= sign(inst.scale.x) * sign(inst.scale.y) * sign(inst.scale.z);
    RasterVertexData v;
    v.pos = mul(mul(view.proj, view.view), float4(position, 1));
    v.normal = normal;
    v.tangent = tangent;
    v.bitangent = cross(normal, tangent) * handedness;
#ifndef RASTER_QUEUE
    // For opaque swept curves the radial frame follows both scaled surface derivatives.
    if (GSInstanceType(inst) == kGSInstanceTypeCurve)
        v.bitangent = normalize(inst.rotation.rotate(bitangent * inst.scale));
#endif
    v.uv = uv;
    v.lightmapUV = -1;
    if (m.lightmapST.x > 0)
    {
        uint uv1 = Ptr<uint, Access.Read, AddressSpace.Device>(m.uv1Base)[index];
        v.lightmapUV = FQDecodeUV1(uv1) * m.lightmapST.xy + m.lightmapST.zw;
    }
    v.coverageOffset = CoverageVertexOffset(index);
    return v;
}

// Solve sum(b_i * (clip_i.xy - ndc * clip_i.w)) = 0 with sum(b_i) = 1.
// No division by vertex w, so clipping through the eye plane also works. Differentiate
// the same triangle's rational interpolant even if all four lanes hit different surfaces.
public float3 RasterBarycentrics(uint2 pixel, float2 extent, float4 a, float4 b, float4 c,
                                  out float3 dx, out float3 dy)
{
    float2 step = float2(2, -2) / extent;
    float2 ndc = (float2(pixel) + 0.5f) * step + float2(-1, 1);
    float3 w = float3(a.w, b.w, c.w);
    float3 x = float3(a.x, b.x, c.x) - ndc.x * w;
    float3 y = float3(a.y, b.y, c.y) - ndc.y * w;
    float3 n = cross(x, y);
    float det = dot(n, 1.0f);
    float3 bary = float3(1, 0, 0);
    dx = dy = 0;
    if (abs(det) > 1e-20f)
    {
        float inv = rcp(det);
        bary = n * inv;
        float3 nx = cross(y, w) * step.x;
        float3 ny = cross(w, x) * step.y;
        dx = (nx - bary * dot(nx, 1.0f)) * inv;
        dy = (ny - bary * dot(ny, 1.0f)) * inv;
    }
    return bary;
}

public struct MaskedVertex
{
    public float4 pos : SV_Position;
    public float2 uv : TEXCOORD0;
    public float2 coverageOffset : TEXCOORD1;
    public nointerpolation uint materialIndex : TEXCOORD2;
    public nointerpolation uint instanceID : TEXCOORD3;
};
