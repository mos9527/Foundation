// Shared by the baker and the optional editor surface snapshot.
uint2 ProbeSurfaceKey(float3 p, float3 n, uint instance, float invCellSize)
{
    // Independent bucket and fingerprint. Separate instances and sides of a wall.
    uint3 cell = asuint(int3(floor(p * invCellSize)));
    uint3 normal = uint3(round((n + 1) * 15.5f));
    uint side = normal.x | (normal.y << 5) | (normal.z << 10);
    uint bucket = hash(uint4(cell, hash(instance) ^ side));
    uint tag = hash(uint4(cell.zyx, instance ^ hash(side))) | 1u;
    return uint2(bucket, tag);
}
