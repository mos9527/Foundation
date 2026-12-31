import ICommon;
import IGPUScene;
import IRasterMeshlet;
#include "MaterialBins.h"

uniform UBO globalParams;
Texture2D<uint> visibility;
StructuredBuffer<MeshletTaskWork> inTasks;
ByteAddressBuffer instances;
struct Bindings { uint64_t address; };
[[vk::push_constant]] Bindings bindings;
RWStructuredBuffer<uint> counts;
RWStructuredBuffer<MaterialTile> tiles;
[[vk::image_format("rgba8")]] RWTexture2D<float4> baseColorRoughness;
[[vk::image_format("rgb10_a2")]] RWTexture2D<float4> normalMetallic;
RWTexture2D<float4> emission;
RWTexture2D<uint> instanceID;
#ifdef MATERIAL_CHECK
RWTexture2D<uint> writes;
#endif

// The lane mask is in local pixel order, independent of subgroup width and subgroup lane order.
groupshared uint masks[2 * kRasterProgramCount];

[shader("compute")]
[numthreads(kMaterialTileSize, kMaterialTileSize, 1)]
void main(uint2 pixel : SV_DispatchThreadID, uint2 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    bool inside = all(pixel < extent);
    uint id = 0;
    if (inside) id = visibility.Load(int3(pixel, 0));
    if (lane < 2 * kRasterProgramCount) masks[lane] = 0;
    GroupMemoryBarrierWithGroupSync();

    if (id)
    {
        uint key = (id & (kVisibilityBackFace - 1)) - 1;
        uint instance = RasterTaskIndices(inTasks, key / kMeshletMaxTriangles).y;
#ifdef VBD_STAGE
        if (instance - globalParams.instances.offset >= globalParams.instances.count)
        {
            if (WaveIsFirstLane())
                printf("[VBD] INVALID stage=%u instance=%u first=%u count=%u\n",
                       uint(VBD_STAGE), instance, globalParams.instances.offset, globalParams.instances.count);
            instance = globalParams.instances.offset;
        }
#endif
        uint index = GSLoad<GSInstance>(instances, instance).materialIndex;
        // SceneTables permits geometry without a material. Keep it pickable even with a null table.
        uint program = kRasterStandard;
        if (index < globalParams.materials.count)
            program = Ptr<GSRasterMaterial, Access.Read, AddressSpace.Device>(bindings.address)[index].programID;
        InterlockedOr(masks[2 * program + lane / 32], 1u << (lane % 32));
    }
    else if (inside)
    {
        // No program visits background, including the holes inside a partly covered tile.
        baseColorRoughness[pixel] = 0;
        normalMetallic[pixel] = 0;
        emission[pixel] = 0;
        instanceID[pixel] = ~0u;
    }
#ifdef MATERIAL_CHECK
    if (inside) writes[pixel] = 0;
#endif
    GroupMemoryBarrierWithGroupSync();

    // One producer per (tile, program). Each program has room for every tile in the image.
    if (lane >= kRasterProgramCount) return;
    uint lo = masks[2 * lane], hi = masks[2 * lane + 1];
    if (!(lo | hi)) return;
    uint slot;
    InterlockedAdd(counts[lane], 1u, slot);
    uint2 grid = (extent + kMaterialTileSize - 1) / kMaterialTileSize;
    MaterialTile tile = {group.x | (group.y << 16), lo, hi};
    tiles[lane * grid.x * grid.y + slot] = tile;
}
