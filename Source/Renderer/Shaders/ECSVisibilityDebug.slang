import ICommon;
import IRasterMeshlet;
import IMath;
import glsl;

uniform UBO globalParams;
ByteAddressBuffer instances, primitive, dynamicPrimitives;
StructuredBuffer<MeshletTaskWork> inTasks;
Texture2D<uint> visibility;
[[vk::image_format("rgba8")]] RWTexture2D<float4> debugOutput;
RWTexture2D<uint> instanceID;

float3 IDColor(uint id)
{
    return 0.06f + 0.94f * unpackUnorm4x8(hash(id)).rgb;
}

// Match the editor's visibilityViews. Only barycentrics need the vertex streams.
float3 DebugColor(uint2 pixel, uint2 extent, uint word, uint2 indices, uint instance, uint triangle)
{
    switch (globalParams.visibilityDebug)
    {
    case 0: // Color the actual triangle. Task allocation order can change between frames.
        return IDColor(hash(instance) ^ (indices.x * kMeshletMaxTriangles + triangle));
    case 1:
        return IDColor(instance);
    case 2:
    {
        RasterMeshlet mesh = LoadRasterMeshlet(globalParams, instances, primitive, dynamicPrimitives, indices);
        uint3 corners = RasterCorners(mesh, triangle);
        float4 a = RasterVertex(globalParams, mesh, corners.x).pos;
        float4 b = RasterVertex(globalParams, mesh, corners.y).pos;
        float4 c = RasterVertex(globalParams, mesh, corners.z).pos;
        float3 dx, dy;
        return RasterBarycentrics(pixel, extent, a, b, c, dx, dy);
    }
    case 3:
        return (word & kVisibilityBackFace) ? float3(1, .18f, .025f) : float3(.025f, .8f, .65f);
    default:
        return float(word >> kVisibilityReactiveShift) / 3.0f;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    uint word = visibility.Load(int3(pixel, 0));
    uint instance = ~0u;
    float3 color = 0;
    if (word)
    {
        uint key = (word & (kVisibilityBackFace - 1)) - 1;
        uint2 indices = RasterTaskIndices(inTasks, key / kMeshletMaxTriangles);
#ifdef VBD_STAGE
        if (globalParams.frameNumber == 0 && all(pixel == extent / 2))
            printf("[VBD] visibility channel=%u word=0x%x instance=%u meshlet=%u triangle=%u\n",
                   globalParams.visibilityDebug, word, indices.y, indices.x, key % kMeshletMaxTriangles);
#endif
        instance = indices.y - globalParams.instances.offset;
        color = DebugColor(pixel, extent, word, indices, instance, key % kMeshletMaxTriangles);
    }
    debugOutput[pixel] = float4(color, 1);
    instanceID[pixel] = instance;
}
