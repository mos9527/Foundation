Texture2D<uint> frontInstance;
RWStructuredBuffer<uint> frontTiles;
groupshared uint occupied;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 pixel : SV_DispatchThreadID, uint2 tile : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint width, height;
    frontInstance.GetDimensions(width, height);
    if (lane == 0) occupied = 0;
    GroupMemoryBarrierWithGroupSync();
    if (all(pixel < uint2(width, height)) && frontInstance[pixel] != 0)
        InterlockedOr(occupied, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0) frontTiles[tile.y * ((width + 7) / 8) + tile.x] = occupied;
}
