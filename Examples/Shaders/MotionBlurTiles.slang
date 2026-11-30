Texture2D<float2> motionVectors;
RWTexture2D<float2> tileMotion;

groupshared float2 velocities[256];

// Store the largest screen-space displacement in each 16x16 tile, in pixels per pose sample.
[shader("compute")]
[numthreads(16, 16, 1)]
void main(uint2 pixel : SV_DispatchThreadID, uint2 tile : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint2 extent;
    motionVectors.GetDimensions(extent.x, extent.y);
    velocities[lane] = all(pixel < extent) ? motionVectors.Load(int3(pixel, 0)) * float2(extent) : 0.0;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = 128u; stride != 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            float2 a = velocities[lane], b = velocities[lane + stride];
            if (dot(b, b) > dot(a, a))
                velocities[lane] = b;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0u)
        tileMotion[tile] = velocities[0];
}
