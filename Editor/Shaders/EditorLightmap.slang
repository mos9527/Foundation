import ICommon;
import IMath;
import IGPUScene;
import IMaterialTexture;

uniform UBO globalParams;
ByteAddressBuffer materials;
ByteAddressBuffer instances;
SamplerState textureSampler;

struct Corner
{
    float3 position;
    uint instance;
    float2 atlasUV, uv;
    float3 normal;
    uint padding;
    float4 tangent;
};

struct Texel
{
    uint dc;
    uint2 y, z, x;
    uint unlit;
};
StructuredBuffer<Corner> corners;
StructuredBuffer<Texel> lightmap;
struct Settings
{
    uint size, unlit, lightingOnly;
    float exposure;
};
[[vk::push_constant]] Settings settings;

struct Varying
{
    float4 position : SV_Position;
    float2 atlasUV : TEXCOORD0;
    float2 uv : TEXCOORD1;
    float3 normal : TEXCOORD2;
    float4 tangent : TEXCOORD3;
    nointerpolation uint instance : TEXCOORD4;
    nointerpolation uint material : TEXCOORD5;
};

[shader("vertex")]
Varying vertMain(uint vertex : SV_VertexID)
{
    Corner c = corners[vertex];
    Varying v;
    GSInstance inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + c.instance);
    float3 world = inst.rotation.rotate(c.position * inst.scale) + inst.transform;
    v.position = mul(globalParams.proj, mul(globalParams.view, float4(world,1)));
    v.atlasUV = c.atlasUV;
    v.uv = c.uv;
    v.instance = c.instance;
    v.material = inst.materialIndex;
    v.normal = inst.rotation.rotate(c.normal / inst.scale);
    v.tangent = float4(inst.rotation.rotate(c.tangent.xyz * inst.scale),
                       c.tangent.w * sign(inst.scale.x * inst.scale.y * inst.scale.z));
    return v;
}

float3 SharedExponent(uint c)
{
    return float3(c & 511u, (c>>9)&511u, (c>>18)&511u) * exp2(float(c>>27)-24);
}
float3 Band(uint2 b)
{
    return f16tof32(uint3(b.x&65535, b.x>>16, b.y&65535));
}
float3 ReadAtlas(int2 p, float3 n)
{
    p = clamp(p, 0, int(settings.size)-1);
    Texel t = lightmap[p.y*settings.size+p.x];
    if (settings.unlit != 0) return SharedExponent(t.unlit);
    return .28209479f * SharedExponent(t.dc) + .48860251f * (Band(t.x)*n.x + Band(t.y)*n.y + Band(t.z)*n.z);
}
float3 SampleAtlas(float2 uv, float3 n)
{
    float2 f = uv*settings.size - .5f;
    int2 p = int2(floor(f));
    f = frac(f);
    return max(0,lerp(lerp(ReadAtlas(p,n),ReadAtlas(p+int2(1,0),n),f.x),
                      lerp(ReadAtlas(p+int2(0,1),n),ReadAtlas(p+1,n),f.x),f.y));
}

struct Output
{
    float4 color : SV_Target0;
    uint instance : SV_Target1;
};
[shader("fragment")]
Output fragMain(Varying v)
{
    float3 n = normalize(v.normal);
    float3 albedo = 1, emission = 0;
    bool receiver = v.atlasUV.x >= 0;
    if (settings.unlit == 0 || !receiver)
    {
        GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.material);
        uint channel = MaterialFeedbackChannel(globalParams, uint2(v.position.xy), true);
        if (m.normalTexture != ~0u)
        {
            float2 xy = (2*MaterialSample(globalParams, m.normalTexture, textureSampler, v.uv, channel).xy-1)*m.normalScale;
            float3 t = v.tangent.xyz - n*dot(n,v.tangent.xyz);
            if (dot(t,t)>1e-10)
            {
                t = normalize(t);
                n = normalize(t*xy.x + cross(n,t)*sign(v.tangent.w)*xy.y + n*sqrt(saturate(1-dot(xy,xy))));
            }
        }
        if (!settings.lightingOnly || !receiver)
        {
            albedo = m.baseColorFactor.rgb;
            float metal = m.metallicFactor;
            if (m.baseColorTexture != ~0u)
                albedo *= MaterialSample(globalParams,m.baseColorTexture,textureSampler,v.uv,channel).rgb;
            if (m.metallicRoughnessTexture != ~0u)
                metal *= MaterialSample(globalParams,m.metallicRoughnessTexture,textureSampler,v.uv,channel).b;
            if (receiver) albedo *= 1 - saturate(metal);
            emission = m.emissiveFactor;
            if (m.emissiveTexture != ~0u)
                emission *= MaterialSample(globalParams,m.emissiveTexture,textureSampler,v.uv,channel).rgb;
        }
    }
    float3 irradiance = receiver ? SampleAtlas(v.atlasUV,n) : float3(1);
    float3 rgb = (irradiance * albedo + emission) * exp2(settings.exposure);
    rgb = rgb/(1+rgb);
    Output o;
    o.color = float4(select(rgb<=.0031308, 12.92*rgb, 1.055*pow(rgb,1/2.4)-.055),1);
    o.instance = v.instance;
    return o;
}
