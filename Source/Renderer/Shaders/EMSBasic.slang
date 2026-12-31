import ICommon;
import IFlags;
import IRasterMeshlet;

uniform UBO globalParams;
ByteAddressBuffer instances, primitive, dynamicPrimitives;
StructuredBuffer<uint> inMeshletCounter;

#ifdef RASTER_QUEUE
StructuredBuffer<uint2> inMeshletIndices;
typedef V2F VertexOutput;
static const uint bucket = 0;
#else
StructuredBuffer<uint> inMeshletIndices;
StructuredBuffer<MeshletTaskWork> inTasks;
#ifdef RASTER_MASKED
typedef MaskedVertex VertexOutput;
static const uint bucket = 1;
#else
struct VertexOutput { float4 pos : SV_Position; };
static const uint bucket = 0;
#endif
#endif

struct PrimitiveOutput
{
    bool culled : SV_CullPrimitive;
    // On Radeon 780M even a single row of valid groups produced garbage SV_PrimitiveIDs.
    // Pass the same packed index as a flat per-primitive attribute instead.
    nointerpolation uint id : TEXCOORD4;
};

groupshared RasterMeshlet group;
groupshared uint triangleBase;
groupshared float3 clipXYW[kImplicitMeshletIndices];

[outputtopology("triangle")]
[numthreads(kMeshWorkGroupSize, 1, 1)]
void main(
    uint2 gid : SV_GroupID,
    uint tid : SV_GroupIndex,
    OutputVertices<VertexOutput, kImplicitMeshletIndices> verts,
    // Place the block after MaskedVertex (4 locations) or V2F (6). Slang treats
    // locations on individual struct fields as relative to the block's base.
#ifdef RASTER_QUEUE
    [[vk::location(6)]]
#else
    [[vk::location(4)]]
#endif
    OutputPrimitives<PrimitiveOutput, kMeshletMaxTriangles> primitives,
    OutputIndices<uint3, kMeshletMaxTriangles> triangles)
{
    uint drawID = dot(gid, uint2(1, kMeshIndirectPerDrawMeshlets));
    // RTX 5060 (621.14) workaround. A bare return for padded groups in the last draw
    // row produced stray triangles and invalid visibility IDs. Explicitly emit zero.
    // Vulkan permits a uniform return without setting counts when no outputs are written.
    // https://docs.vulkan.org/spec/latest/appendices/spirvenv.html#VUID-RuntimeSpirv-MeshEXT-07118
    // https://docs.vulkan.org/spec/latest/appendices/spirvenv.html#VUID-StandaloneSpirv-MeshEXT-07106
    // The D3D example also permits early return, but DXIL requires a single call site.
    // https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html#setmeshoutputcounts
    if (drawID >= min(inMeshletCounter[bucket], kMaxMeshletCount))
    {
        SetMeshOutputCounts(0, 0);
        return;
    }
    if (tid == 0)
    {
#ifdef RASTER_QUEUE
        group = LoadRasterMeshlet(globalParams, instances, primitive, dynamicPrimitives, inMeshletIndices[drawID]);
        triangleBase = group.meshletID * kMeshletMaxTriangles;
#else
        uint lane = inMeshletIndices[bucket * kMaxMeshletCount + drawID];
        group = LoadRasterMeshlet(globalParams, instances, primitive, dynamicPrimitives, RasterTaskIndices(inTasks, lane));
        triangleBase = lane * kMeshletMaxTriangles;
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    uint type = group.instance.type;
    bool cull = globalParams.rasterFaceCulling != 0 && GSInstanceType(group.instance) == kGSInstanceTypeMesh &&
                !(type & uint(GSInstanceFlagsBits.DoubleSided));
    SetMeshOutputCounts(group.vertexCount, group.triangleCount);
    for (uint i = tid; i < group.vertexCount; i += kMeshWorkGroupSize)
    {
        RasterVertexData v = RasterVertex(globalParams, group, i);
        if (cull) clipXYW[i] = v.pos.xyw;
#ifdef RASTER_QUEUE
        V2F forward = {v.pos, v.normal, v.tangent, v.bitangent, v.uv, group.instance.materialIndex, group.instanceID};
        verts[i] = forward;
#elif defined(RASTER_MASKED)
        MaskedVertex masked = {v.pos, v.uv, v.coverageOffset, group.instance.materialIndex, group.instanceID};
        verts[i] = masked;
#else
        VertexOutput solid = {v.pos};
        verts[i] = solid;
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint i = tid; i < group.triangleCount; i += kMeshWorkGroupSize)
    {
        uint3 corners = RasterCorners(group, i);
        bool culled = false;
        if (cull)
        {
            // CCW with a flipped Vulkan viewport. Keep the determinant homogeneous across the eye plane.
            float area = dot(clipXYW[corners.x], cross(clipXYW[corners.y], clipXYW[corners.z]));
            culled = (type & uint(GSInstanceFlagsBits.CullFront)) ? area > 0 : area <= 0;
        }
        primitives[i].culled = culled;
        primitives[i].id = triangleBase + i;
        triangles[i] = corners;
    }
}
