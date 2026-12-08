import ICommon;
import IGPUScene;
import IMath;
import IScreenSpace;

uniform UBO globalParams;
ByteAddressBuffer volumes;
ByteAddressBuffer probes;
Texture2D<float4> RT1;
Texture2D<float> depth;
Texture2D<float> ao;
RWTexture2D<float4> ambient;

struct PackedSH { uint words[14]; };

float3 SampleVolume(GSProbeVolume volume, float3 p, float3 n)
{
    uint3 size = uint3(volume.nx, volume.ny, volume.nz);
    // Samples are at cell centers. Clamp the outer half-cells to their nearest probe.
    float3 cell = clamp((p - volume.lower) / (volume.upper - volume.lower) * float3(size) - 0.5f,
                        0, float3(size - 1));
    uint3 base = min(uint3(cell), size - 2);
    float3 f = cell - float3(base);
    float basis[9];
    SHEvalBasis9(n, basis);
    float3 sum = 0;
    for (uint i = 0; i < 8; ++i)
    {
        uint3 corner = uint3(i, i >> 1, i >> 2) & 1;
        uint3 q = base + corner;
        float3 w = lerp(1 - f, f, float3(corner));
        uint index = q.x + size.x * (q.y + size.y * q.z);
        PackedSH sh = GSLoad<PackedSH>(probes, volume.probes.offset + index);
        float3 value = 0;
        [unroll] for (uint j = 0; j < 9; ++j)
        {
            uint a = sh.words[(3 * j) / 2], b = sh.words[(3 * j) / 2 + 1];
            uint3 bits = (j & 1) ? uint3(a >> 16, b, b >> 16) : uint3(a, a >> 16, b);
            value += basis[j] * f16tof32(bits & 65535u);
        }
        sum += value * w.x * w.y * w.z;
    }
    return max(sum, 0);
}

// RGB is preconvolved local irradiance / pi. Alpha carries the uncovered environment weight.
[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 pixel : SV_DispatchThreadID)
{
    uint2 extent = uint2(globalParams.fbWidth, globalParams.fbHeight);
    if (any(pixel >= extent)) return;
    float z = depth[pixel];
    float visibility = ao[pixel];
    if (z > EPS)
    {
        float3 p = ReconstructScreenPosition(pixel, z, float2(extent), globalParams.inverseViewProj);
        float3 n = unpackUnitOctahedralSnorm(RT1[pixel].xy * 2 - 1);
        for (uint i = 0; i < globalParams.probeVolumes.count; ++i)
        {
            GSProbeVolume v = GSLoad<GSProbeVolume>(volumes, globalParams.probeVolumes.offset + i);
            if (all(p >= v.lower) && all(p <= v.upper))
            {
                ambient[pixel] = float4(min(65504, visibility * SampleVolume(v, p, n)), 0);
                return;
            }
        }
    }
    ambient[pixel] = float4(0, 0, 0, visibility);
}
