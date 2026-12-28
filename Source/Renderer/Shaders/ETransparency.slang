import ICommon;
import IFlags;
import IMath;
import IGPUScene;
import IMaterialTexture;
import IRasterMaterial;
import IScreenSpace;
import IBindless;
import ITables;
import IBxDF;
import IBSDF;
import ILight;
import IAnalyticLight;
#if OIT_RT
import ISceneRay;
RaytracingAccelerationStructure scene;
#endif

uniform UBO globalParams;
ByteAddressBuffer instances, primitive, dynamicPrimitives, materials, lights;
SamplerState materialSampler;
Texture2D<float> sceneDepth;
#include "IFroxelGrid.slang"
#if OIT_FOG
#include "IFroxelFog.slang"
#endif
struct Draw { FroxelGrid grid, fog; uint localLights, display, capacity, gridShading; };
[[vk::push_constant]] Draw pc;

float4 ReadMap(uint index, GSUVTransform mapping, float2 uv, uint channel)
{
    if (index == ~0u) return 1;
    // Match the alpha mip at both resolutions. The low-res draw sees larger derivatives.
    float2 scale = 1;
#if OIT_SPLAT || defined(OIT_REDUCED)
    scale = float2(pc.grid.width,pc.grid.height) / float2(globalParams.fbWidth,globalParams.fbHeight);
#endif
    if (globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceTextureLOD0))
        return MaterialSampleLevel(globalParams, index, mapping, materialSampler, uv, 0, channel);
    return MaterialSampleGrad(globalParams, index, mapping, materialSampler, uv, ddx(uv)*scale.x, ddy(uv)*scale.y, channel);
}

float4 ReadBase(GSMaterial m, float2 uv, uint channel)
{
    float4 base = m.baseColorFactor * ReadMap(m.baseColorTexture, m.baseColorUV, uv, channel);
    base.a = RasterAlpha(m, base.a);
    if (base.a <= 0) discard;
    return base;
}

float OpticalDepth(float alpha)
{
    return alpha >= 1 ? 32.f : (alpha < 1e-4f ? alpha : -log(1-alpha));
}

#if OIT_SPLAT || OIT_GRID
StructuredBuffer<uint> depthWarp;
uint Cell(uint2 tile, float z, out uint layer, out float t)
{
    FroxelGrid grid = pc.grid;
    t = FroxelLayer(grid,z) / grid.slices;
    // Remap both draws through exactly the same occupied-bin prefix.
    float v = saturate(t) * kOITDepthBins;
    uint bin = min(kOITDepthBins - 1, uint(v));
    float u = lerp(float(depthWarp[bin]), float(depthWarp[bin+1]), v - bin);
    layer = min(grid.slices-1, uint(grid.slices * u / depthWarp[kOITDepthBins]));
    return (layer * grid.height + tile.y) * grid.width + tile.x;
}
#endif

void ReadInterface(V2F v, GSMaterial m, float2 screen, uint channel, bool needSurface, inout float4 base,
                   out bool diffuseOnly, out float2 mr, out float3 p, out float3 view, out float3 n,
                   out float transmission, out float ior)
{
    diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    if (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgWhiteBaseColor)) base.rgb = 1;
    mr = float2(1, 0);
    p = view = n = 0;
    if (needSurface)
    {
        if (!diffuseOnly)
            mr = saturate(float2(m.roughnessFactor, m.metallicFactor) *
                          ReadMap(m.metallicRoughnessTexture, m.metallicRoughnessUV, v.uv, channel).gb);
        float2 uv = screen / float2(globalParams.fbWidth, globalParams.fbHeight);
        float4 world = mul(globalParams.inverseViewProj, float4(uv * float2(2,-2) + float2(-1,1), v.pos.z, 1));
        p = world.xyz / world.w;
        view = SurfaceToCamera(globalParams, p);
        n = normalize(v.normal);
        if (m.normalTexture != ~0u)
        {
            float2 xy = (ReadMap(m.normalTexture, m.normalUV, v.uv, channel).xy * 2 - 1) * m.normalScale;
            n = normalize(xy.x*v.tangent + xy.y*v.bitangent + n*sqrt(saturate(1-dot(xy,xy))));
        }
        if (dot(view,n) < 0) n = -n;
    }
    transmission = 0;
#ifdef TRANSMISSION
    if (!diffuseOnly)
        transmission = saturate(m.transmissionFactor * ReadMap(m.transmissionTexture, m.transmissionUV, v.uv, channel).r);
#endif
    ior = m.ior >= 1 ? m.ior : 1.5f;
}

#ifdef OIT_FRONT
struct FrontGuides
{
    uint instance : SV_Target0;
    uint primitiveID : SV_Target1;
    float4 baseRoughness : SV_Target2;
    float4 normalMetallicTransmission : SV_Target3;
    float2 iorCoverage : SV_Target4;
};

// No earlydepthstencil here. Ineligible fragments and holes must leave the private D32 untouched.
[shader("fragment")]
FrontGuides fragMain(V2F v, uint triangle : SV_PrimitiveID)
{
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.materialIndex);
    if (m.unlit) discard;
    float4 base = ReadBase(m, v.uv, 0);
    bool diffuseOnly;
    float2 mr;
    float3 p, view, n;
    float transmission, ior;
    ReadInterface(v, m, v.pos.xy, 0, true, base, diffuseOnly, mr, p, view, n, transmission, ior);
    FrontGuides result;
    result.instance = v.instanceID - globalParams.instances.offset + 1;
    result.primitiveID = triangle;
    result.baseRoughness = float4(base.rgb, mr.x);
    result.normalMetallicTransmission = float4(packUnitOctahedralSnorm(n), mr.y, transmission);
    result.iorCoverage = float2(ior, saturate(base.a));
    return result;
}
#elif defined(OIT_PICK)
[shader("fragment")]
uint fragMain(V2F v) : SV_Target0
{
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.materialIndex);
    ReadBase(m, v.uv, 0);
    return v.instanceID - globalParams.instances.offset;
}
#elif OIT_SPLAT
RWStructuredBuffer<uint> opticalDepth;

[shader("fragment")]
float fragMain(V2F v) : SV_Target0
{
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.materialIndex);
    if (m.alphaMode == GSAlphaMode::Additive) discard;
    float alpha = saturate(ReadBase(m, v.uv, 0).a);
    uint2 tile = uint2(v.pos.xy);
    float2 tileSize = float2(globalParams.fbWidth,globalParams.fbHeight) / float2(pc.grid.width,pc.grid.height);
    if (pc.gridShading)
    {
        // Match the manual depth test in the grid-resolution shading pass.
        if (v.pos.z < sceneDepth[uint2(v.pos.xy * tileSize)]) discard;
    }
    else
    {
        uint2 start = uint2(tile * tileSize);
        uint2 end = min(uint2(ceil((tile+1)*tileSize)),uint2(globalParams.fbWidth,globalParams.fbHeight));
        // A center depth would punch holes at foreground silhouettes. Reject
        // only when the entire tile is closer than the nearest possible fragment.
        float nearDepth = v.pos.z + .5f * (abs(ddx(v.pos.z)) + abs(ddy(v.pos.z)));
        bool visible = false;
        for (uint y = start.y; !visible && y < end.y; ++y)
            for (uint x = start.x; x < end.x; ++x)
                if (nearDepth >= sceneDepth[uint2(x,y)]) { visible = true; break; }
        if (!visible) discard;
    }
    uint layer; float t;
    uint index = Cell(tile, FroxelViewDepth(v.pos.z), layer, t);
    uint delta = max(1u, uint(round(OpticalDepth(alpha) * 65536.f)));
    uint expected = 0;
    for (;;)
    {
        uint original;
        uint next = min(32u << 16, expected + delta);
        InterlockedCompareExchange(opticalDepth[index], expected, next, original);
        if (original == expected || original >= (32u << 16)) break;
        expected = original;
    }
    return 0;
}
#else
#define RASTER_LAYER
#ifdef RASTER_PROBES
#include "ProbeLighting.h"
#endif
#include "RasterEnvironment.h"
#define gLights lights
#define LIGHT_BVH_ANALYTIC_ONLY
#include "ILightBVH.slang"
#undef gLights

#ifdef TRANSMISSION
Texture2D<float4> opaqueDiffuse, opaqueSpecular;

// Thin screen-space interface. Reject offscreen and foreground samples before reading the opaque AOVs.
uint2 TransmissionTap(uint2 pixel, float3 p, float3 view, float3 n, float ior, float depth, float z)
{
    float3 dir = refract(-view, n, 1.0f / ior);
    float gap = FroxelViewDepth(sceneDepth[pixel]) - z;
    float travel = min(max(0, gap), .04f * z);
    float2 uv;
    float w;
    if (!ProjectScreenPosition(p + travel * dir, globalParams.view, globalParams.proj, uv, w)) return pixel;
    uint2 tap = uint2(uv * float2(globalParams.fbWidth, globalParams.fbHeight));
    return sceneDepth[tap] < depth ? tap : pixel;
}
#endif

void LayerLight(uint id, float weight, float2 u, uint2 pixel, LightSampleContext ctx, BasicPBRBSDF bsdf,
                quat toLocal, float3 wo, inout float3 d, inout float3 s)
{
    GSLight light = RasterLightForView(GetLight(id), id, ctx.p(), globalParams.dbgViewFlags);
    uint type = GSLightType(light);
    if ((type == kGSLightTypePoint || type == kGSLightTypeSpot) &&
        MaxComponent(light.color * light.power) < globalParams.rasterMinLightTileIncidentEnergy *
                                                  LengthSquared(light.position - ctx.p()))
        return;
    LightLiSample sample = SampleAnalyticLight(light, ctx, u);
    float3 wi = toLocal.rotate(sample.wi);
    if (sample.pdf <= 0 || wi.z <= 0) return;
#if OIT_RT
    if (GSLightHasFlag(light, uint(GSLightFlagsBits.UseShadow)))
        weight *= RasterShadowVisibility(scene, globalParams, instances, materials, primitive, dynamicPrimitives,
                                         materialSampler, pixel, ctx.p(), ctx.ns, sample.wi, sample.dist);
    if (weight <= 0) return;
#endif
    float3 fd, fs;
    bsdf.f(wo, wi, TransportMode.Radiance, fd, fs);
    float3 irradiance = sample.Li * (wi.z * weight / sample.pdf);
    d += fd * irradiance;
    s += fs * irradiance;
}

#if OIT_GRID
StructuredBuffer<uint> visibility;
#endif
struct Layers
{
    float4 diffuse : SV_Target0;
    float4 specular : SV_Target1;
#ifdef OIT_ADDITIVE
    float4 additive : SV_Target2;
#endif
};
#ifdef OIT_MATCH
Texture2D<uint> frontInstance, frontPrimitive;
Texture2D<float> frontDepth;
RWStructuredBuffer<uint> frontMatches;
#endif
#ifdef OIT_CAPTURE
RWStructuredBuffer<uint4> fragments;
#endif

[shader("fragment")]
[earlydepthstencil]
Layers fragMain(V2F v, uint triangle : SV_PrimitiveID)
{
    float2 screen = v.pos.xy;
#ifdef TRANSMISSION
    if (v.pos.z <= sceneDepth[uint2(screen)]) discard;
#endif
#if OIT_GRID
    float2 tileSize = float2(globalParams.fbWidth,globalParams.fbHeight)/float2(pc.grid.width,pc.grid.height);
#ifdef OIT_REDUCED
    uint2 tile = uint2(v.pos.xy);
    screen *= tileSize;
    float tileDepth = v.pos.z;
    if (tileDepth <= sceneDepth[uint2(screen)]) discard;
#else
    uint2 tile = min(uint2(v.pos.xy/tileSize),uint2(pc.grid.width,pc.grid.height)-1);
    // Device depth is affine across the triangle. Query the same point as
    // the low-res splat to avoid attenuating a sloping pane by itself.
    float2 dz = float2(ddx(v.pos.z),ddy(v.pos.z));
    float tileDepth = v.pos.z + dot(dz,(tile+.5f)*tileSize-v.pos.xy);
#endif
#endif
    uint2 pixel = uint2(screen);
    uint channel = MaterialFeedbackChannel(globalParams, pixel, true);
    GSMaterial m = GSLoad<GSMaterial>(materials, globalParams.materials.offset + v.materialIndex);
    float4 base = ReadBase(m, v.uv, channel);
    float alpha = saturate(base.a);
#ifdef TRANSMISSION
    bool additive = false;
    bool needSurface = true; // Refraction still needs the normal and metallic even when unlit.
#else
    bool additive = m.alphaMode == GSAlphaMode::Additive;
    bool needSurface = !m.unlit;
#endif
    bool diffuseOnly;
    float2 mr;
    float3 p, view, n;
    float transmission, ior;
    ReadInterface(v, m, screen, channel, needSurface, base, diffuseOnly, mr, p, view, n, transmission, ior);
#ifdef OIT_MATCH
    if (!m.unlit && frontInstance[pixel] == v.instanceID - globalParams.instances.offset + 1 &&
        frontPrimitive[pixel] == triangle && abs(asint(frontDepth[pixel]) - asint(v.pos.z)) <= 2)
        InterlockedAdd(frontMatches[pixel.y * uint(globalParams.fbWidth) + pixel.x], 1u);
#endif
    float3 d = m.emissiveFactor * ReadMap(m.emissiveTexture, m.emissiveUV, v.uv, channel).rgb, s = 0;
    float3 fresnel = 0;
    if (m.unlit)
    {
        d += base.rgb * (1 - transmission * (1 - mr.y));
    }
    else
    {
        float3 mirror = reflect(-view, n);
        float4 local = float4(0, 0, 0, 1);
        float2 live = 0;
#ifdef RASTER_PROBES
        local = EvaluateProbeSurface(p, n, mirror, float4(base.rgb, mr.x), mr.y, 1, live);
#endif
        GSLight env = GetLight(0);
        float3 ambient = local.rgb;
        if (local.a > 0) ambient += local.a * RasterSkyIrradiance(env, n);
        d += base.rgb * (1 - mr.y) * (1 - transmission) * ambient;
        if (!diffuseOnly)
        {
            float3 f0 = lerp(float3(F0FromIor(ior)), base.rgb, mr.y);
            float2 lut = SampleGGXLutE(globalParams.ggxLutEIndex, saturate(dot(n,view)), mr.x);
            fresnel = saturate(f0 * lut.x + lut.y);
            if (ior == 1 && mr.y == 0) fresnel = 0;
            s = RasterReflection(env, p, mirror, mr.x, live, 1 + min(local.a, 0)) * fresnel;
        }
        BasicPBRBSDF bsdf = BasicPBRBSDF(base.rgb, mr.y, mr.x, transmission, diffuseOnly, ior);
        quat toLocal = quatRotateToZ(n);
        float3 wo = toLocal.rotate(view);
        LightSampleContext ctx = LightSampleContext(p, n);
        PCG rng = PCG(pixel, globalParams.rasterCoverageFrame, v.materialIndex);
        for (uint j = 0; j < globalParams.lightBVHDistantIndices.count; ++j)
        {
            uint id = GSLoad<uint>(lightBVHLightIndices, globalParams.lightBVHDistantIndices.offset + j);
            LayerLight(id, 1, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s);
        }
        if (pc.localLights <= 2)
        {
            for (uint j = 0; j < pc.localLights; ++j)
            {
                uint id = GSLoad<uint>(lightBVHLightIndices, globalParams.lightBVHLightIndices.offset + j);
                LayerLight(id, 1, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s);
            }
        }
        else
        {
            uint id;
            float pmf;
            if (SampleFiniteLightSelection(globalParams.lightBVHAnalyticRoot, ctx, rng.sample(), id, pmf))
                LayerLight(id, 1.0f / pmf, rng.sample2D(), pixel, ctx, bsdf, toLocal, wo, d, s);
        }
    }
    float z = FroxelViewDepth(v.pos.z);
    float3 through = transmission * (1 - mr.y) * (1 - fresnel) * saturate(base.rgb);
#if OIT_FOG
    float4 fog = FogAtDepth(pc.fog,FroxelUV(screen),z);
    d = (additive ? 0 : (1 - through) * fog.rgb) + fog.a*d;
    s *= fog.a;
#endif
#ifdef TRANSMISSION
    uint2 tap = TransmissionTap(pixel, p, view, n, ior, v.pos.z, z);
    d += through * opaqueDiffuse[tap].rgb;
    s += through * opaqueSpecular[tap].rgb;
#endif
#ifdef OIT_CAPTURE
    uint slot;
    InterlockedAdd(fragments[0].x,1,slot);
    if (slot < pc.capacity)
    {
        fragments[1+2*slot] = uint4(pixel.y*uint(globalParams.fbWidth)+pixel.x,asuint(z),v.materialIndex,triangle);
        fragments[2+2*slot] = asuint(float4(d+s,additive ? -alpha : alpha));
    }
#endif
    Layers output;
#if OIT_GRID
    uint layer; float t;
    uint prefix = visibility[Cell(tile,tileDepth > 0 ? FroxelViewDepth(tileDepth) : z,layer,t)];
    float V = exp(-float(prefix & 0x7fffffffu) / 65536.f);
    if (pc.display)
    {
        s = 0;
        if (pc.display == 1) d = float3(t,float(layer+1)/pc.grid.slices,0);
        if (pc.display == 2) d = V;
        if (pc.display == 3) d = (prefix >> 31) ? float3(1,0,0) : 0;
        if (pc.display == 4) d = alpha * V < 1e-6f ? float3(1,0,1) : 0;
    }
    float w = max(alpha * V, 1e-6f);
    float tau = OpticalDepth(alpha);
#ifdef OIT_ADDITIVE
    // The exclusive scan attenuates additive light, but it must not change normalization.
    output.additive = float4(additive ? alpha * V * (d+s) : 0, 0);
    if (additive) w = tau = 0;
#endif
    output.diffuse = float4(w*d,w);
    output.specular = float4(w*s,tau);
#else
    // One back-to-front stream. Only ordinary alpha attenuates earlier draws.
    output.diffuse = float4(alpha*d, additive ? 0 : alpha);
    output.specular = float4(alpha*s, additive ? 0 : alpha);
#endif
    return output;
}
#endif
