import ICommon;
import IBindless;

struct MaterialBinding
{
    uint physical, width, height, first, last;
};
uint64_t TextureTableAddress(UBO g)
{
    return bit_cast<uint64_t>(uint2(g.textureAddressLo, g.textureAddressHi));
}
MaterialBinding ResolveMaterialTexture(UBO g, uint id)
{
    MaterialBinding t = {id, 0, 0, 0, 0};
    if (id < g.textureCount)
    {
        let table = Ptr<uint, Access.Read, AddressSpace.Device>(TextureTableAddress(g));
        uint i = id * 4;
        t.width = table[i + 1];
        if (t.width != 0)
        {
            t.physical = table[i];
            t.height = table[i + 2];
            uint range = table[i + 3];
            t.first = range & 0xffff;
            t.last = range >> 16;
        }
    }
    return t;
}

public uint MaterialFeedbackChannel(UBO g, uint2 pixel, bool primary)
{
    if (g.textureFeedback == 0) return 0;
    if (primary)
        return (((pixel.x & 3) + 4 * (pixel.y & 3)) == (g.textureFrame & 15)) ? 1 : 0;
    return ((pixel.x * 17u + pixel.y * 37u + g.textureFrame) & 63u) == 0 ? 2 : 0;
}

// Channel 3 is for explicit samples without a screen pixel, including probe and emissive-light queries.
void ReportFeedback(UBO g, uint id, float2 uv, uint channel, float mip)
{
    if (g.textureFeedback == 0 || channel == 0) return;
    if (channel == 3)
        channel = MaterialFeedbackChannel(g, uint2(frac(uv) * 8192.0), false);
    if (channel == 0) return;
    let table = Ptr<uint, Access.ReadWrite, AddressSpace.Device>(TextureTableAddress(g));
    InterlockedMin(table[(3 + channel) * g.textureCount + id], uint(max(0.0, floor(mip))));
}

float2x2 MaterialUVLinear(GSUVTransform mapping)
{
    float c = 1, s = 0;
    if (mapping.rotation != 0)
        sincos(mapping.rotation, s, c);
    return float2x2(c * mapping.scale.x, -s * mapping.scale.y,
                    s * mapping.scale.x,  c * mapping.scale.y);
}

public float4 MaterialSampleLevel(UBO g, uint id, GSUVTransform mapping, SamplerState s,
                                  float2 uv, float level, uint channel = 3)
{
    uv = mul(MaterialUVLinear(mapping), uv) + mapping.offset;
    let t = ResolveMaterialTexture(g, id);
    if (g.ptMaterialMip >= 0) level = float(g.ptMaterialMip);
    if (t.width != 0) ReportFeedback(g, id, uv, channel, level);
    return gTextures2D[NonUniformResourceIndex(t.physical)].SampleLevel(s, uv, max(0.0, level - float(t.first)));
}
// Principal axes of the UV footprint. The sampler's anisotropy limit bounds how much of the long
// axis can be covered by separate taps. Preserve native filtering for the actual texture operation.
float RequestedMip(UBO g, float2 dx, float2 dy, uint width, uint height)
{
    dx *= float2(width, height);
    dy *= float2(width, height);
    float xx = dot(dx, dx), yy = dot(dy, dy), xy = dot(dx, dy);
    float major2 = 0.5 * (xx + yy + sqrt(max(0.0, (xx - yy) * (xx - yy) + 4 * xy * xy)));
    float area = dx.x * dy.y - dx.y * dy.x;
    float minor2 = area * area / max(major2, 1e-12);
    float aniso = max(1.0, g.textureAnisotropy);
    return 0.5 * log2(max(1.0, max(minor2, major2 / (aniso * aniso))));
}

public float4 MaterialSampleGrad(UBO g, uint id, GSUVTransform mapping, SamplerState s,
                                 float2 uv, float2 dx, float2 dy, uint channel = 3)
{
    if (g.ptMaterialMip >= 0) return MaterialSampleLevel(g, id, mapping, s, uv, g.ptMaterialMip, channel);
    let linear = MaterialUVLinear(mapping);
    uv = mul(linear, uv) + mapping.offset;
    dx = mul(linear, dx);
    dy = mul(linear, dy);
    let t = ResolveMaterialTexture(g, id);
    if (t.width != 0 && channel != 0 && g.textureFeedback != 0)
        ReportFeedback(g, id, uv, channel, RequestedMip(g, dx, dy, t.width, t.height));
    return gTextures2D[NonUniformResourceIndex(t.physical)].SampleGrad(s, uv, dx, dy);
}
public float4 MaterialSample(UBO g, uint id, GSUVTransform mapping, SamplerState s, float2 uv, uint channel = 3)
{
    uv = mul(MaterialUVLinear(mapping), uv) + mapping.offset;
    let t = ResolveMaterialTexture(g, id);
    float2 dx = ddx(uv), dy = ddy(uv);
    if (t.width != 0 && channel != 0 && g.textureFeedback != 0)
        ReportFeedback(g, id, uv, channel, RequestedMip(g, dx, dy, t.width, t.height));
    return gTextures2D[NonUniformResourceIndex(t.physical)].Sample(s, uv);
}
public float3 MaterialMipColor(UBO g, uint id, GSUVTransform mapping, float2 dx, float2 dy, bool forceLevelZero)
{
    let linear = MaterialUVLinear(mapping);
    dx = mul(linear, dx);
    dy = mul(linear, dy);
    let t = ResolveMaterialTexture(g, id);
    uint width = t.width, height = t.height, last = t.last;
    if (width == 0)
    {
        uint levels;
        gTextures2D[NonUniformResourceIndex(id)].GetDimensions(0, width, height, levels);
        last = levels - 1;
    }
    float requested = forceLevelZero ? 0.0 : RequestedMip(g, dx, dy, width, height);
    requested = g.ptMaterialMip >= 0 ? float(g.ptMaterialMip) : requested + (t.width != 0 ? g.textureDetailBias : 0);
    requested = clamp(requested, 0.0, float(last));
    float value = g.textureMipDebug == 1 ? float(t.first) : requested;
    if (g.textureMipDebug == 2)
    {
        float missing = max(0.0, float(t.first) - floor(requested));
        return missing > 0 ? lerp(float3(1, 0.75, 0), float3(1, 0, 0), saturate((missing - 1) / 3)) : float3(0);
    }
    return VisualizeApproximateMipLevel(value);
}
