// The optical-depth splat and both shading paths share
// geometry, material opacity and sidedness. Only explicit Blend meshes enter.
import ICommon;
import IFlags;
import IMath;
import IGPUScene;
import IGPUMesh;
import IMaterialTexture;
import IBindless;
import IBxDF;
import IBSDF;
import ILight;
import IAnalyticLight;
#if OIT_RT
import ISceneRay;
RaytracingAccelerationStructure scene;
#endif

uniform UBO globalParams;
ByteAddressBuffer instances, staticPrimitives, dynamicPrimitives, materials, lights;
SamplerState materialSampler;
Texture2D<float> sceneDepth;
#include "IFroxelGrid.slang"
#if OIT_FOG
#include "IFroxelFog.slang"
#endif
struct Draw { FroxelGrid grid, fog; uint instance, display, capacity, gridShading; };
[[vk::push_constant]] Draw pc;

struct Vertex
{
    float4 pos : SV_Position;
    float3 world : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float4 tangent : TEXCOORD2;
    float2 uv : TEXCOORD3;
    nointerpolation uint material : TEXCOORD4;
#ifdef OIT_CAPTURE
    nointerpolation uint triangle : TEXCOORD5;
#endif
};

[shader("vertex")]
Vertex vertMain(uint vertexID : SV_VertexID)
{
    GSInstance inst = GSLoad<GSInstance>(instances, globalParams.instances.offset + pc.instance);
    GSGPUMeshView mesh;
    if (GSInstanceIsDynamic(inst))
        mesh = GSGPUMeshOpen(dynamicPrimitives, inst.resourceOffset);
    else
        mesh = GSGPUMeshOpen(staticPrimitives, inst.resourceOffset);
    uint index = GSGPUMeshRead(mesh.indices, vertexID);
    Vertex v;
    float3 p, n, t;
    float handedness;
    FQDecode(GSGPUMeshRead(mesh.vertices, index), p, n, t, handedness, v.uv);
    v.world = inst.rotation.rotate(p * inst.scale) + inst.transform;
    v.pos = mul(globalParams.proj, mul(globalParams.view, float4(v.world, 1)));
    v.normal = normalize(inst.rotation.rotate(n / inst.scale));
    v.tangent = float4(normalize(inst.rotation.rotate(t * inst.scale)), handedness * sign(inst.scale.x*inst.scale.y*inst.scale.z));
    v.material = inst.materialIndex;
#ifdef OIT_CAPTURE
    v.triangle = vertexID / 3;
#endif
    return v;
}

float4 ReadMap(uint index, GSUVTransform mapping, float2 uv)
{
    if (index == ~0u) return 1;
    // Match the alpha mip at both resolutions. The low-res draw sees larger derivatives.
    float2 scale = 1;
#if OIT_SPLAT || defined(OIT_REDUCED)
    scale = float2(pc.grid.width,pc.grid.height) / float2(globalParams.fbWidth,globalParams.fbHeight);
#endif
    if (globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceTextureLOD0))
        return MaterialSampleLevel(globalParams, index, mapping, materialSampler, uv, 0);
    return MaterialSampleGrad(globalParams, index, mapping, materialSampler, uv, ddx(uv)*scale.x, ddy(uv)*scale.y);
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
    float v = min(511.99997f, t * 512);
    uint bin = uint(v);
    float u = lerp(float(depthWarp[bin]), float(depthWarp[bin+1]), frac(v));
    layer = min(grid.slices-1, uint(grid.slices * u / depthWarp[512]));
    return (layer * grid.height + tile.y) * grid.width + tile.x;
}
#endif

#if OIT_SPLAT
RWStructuredBuffer<uint> opticalDepth;

[shader("fragment")]
float fragMain(Vertex v) : SV_Target0
{
    GSMaterial m = GSLoad<GSMaterial>(materials,globalParams.materials.offset+v.material);
    float alpha = saturate(m.baseColorFactor.a * ReadMap(m.baseColorTexture, m.baseColorUV, v.uv).a);
    if (alpha == 0) discard;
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
#if OIT_GRID
StructuredBuffer<uint> visibility;
#endif
struct Layers { float4 diffuse : SV_Target0; float4 specular : SV_Target1; };
#ifdef OIT_CAPTURE
RWStructuredBuffer<uint4> fragments;
#endif

[shader("fragment")]
[earlydepthstencil]
Layers fragMain(Vertex v)
{
    float2 screen = v.pos.xy;
#if OIT_GRID
    float2 tileSize = float2(globalParams.fbWidth,globalParams.fbHeight)/float2(pc.grid.width,pc.grid.height);
#ifdef OIT_REDUCED
    uint2 tile = uint2(v.pos.xy);
    screen *= tileSize;
    float tileDepth = v.pos.z;
    if (tileDepth < sceneDepth[uint2(screen)]) discard;
#else
    uint2 tile = min(uint2(v.pos.xy/tileSize),uint2(pc.grid.width,pc.grid.height)-1);
    // Device depth is affine across the triangle. Query the same point as
    // the low-res splat to avoid attenuating a sloping pane by itself.
    float2 dz = float2(ddx(v.pos.z),ddy(v.pos.z));
    float tileDepth = v.pos.z + dot(dz,(tile+.5f)*tileSize-v.pos.xy);
#endif
#endif
    uint2 pixel = uint2(screen);
    GSMaterial m = GSLoad<GSMaterial>(materials,globalParams.materials.offset+v.material);
    float4 base = m.baseColorFactor * ReadMap(m.baseColorTexture, m.baseColorUV, v.uv);
    float alpha = saturate(base.a);
    if (alpha == 0) discard;
    float2 mr = float2(m.roughnessFactor,m.metallicFactor) *
                ReadMap(m.metallicRoughnessTexture, m.metallicRoughnessUV, v.uv).gb;
    bool diffuseOnly = (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) != 0;
    if (globalParams.dbgMaterialFlags & uint(MaterialFlagsBits.DbgWhiteBaseColor)) base.rgb = 1;
    if (diffuseOnly) mr = float2(1,0);
    float3 view = SurfaceToCamera(globalParams,v.world);
    float3 n = normalize(v.normal);
    if (m.normalTexture != ~0u)
    {
        float2 xy = (ReadMap(m.normalTexture, m.normalUV, v.uv).xy*2-1)*m.normalScale;
        float3 t = normalize(v.tangent.xyz - n * dot(n,v.tangent.xyz));
        n = normalize(xy.x*t + xy.y*cross(n,t)*v.tangent.w + n*sqrt(saturate(1-dot(xy,xy))));
    }
    if (dot(view,n)<0) n = -n;
    float3 d = m.emissiveFactor * ReadMap(m.emissiveTexture, m.emissiveUV, v.uv).rgb, s = 0;
    BasicPBRBSDF bsdf = BasicPBRBSDF(base.rgb,mr.y,mr.x,0,diffuseOnly);
    quat toLocal = quatRotateToZ(n);
    float3 wo = toLocal.rotate(view);
    LightSampleContext ctx = LightSampleContext(v.world,n);
    for (uint i = 0; i < globalParams.lights.count; ++i)
    {
        GSLight emitter = GSLoad<GSLight>(lights,globalParams.lights.offset+i);
        if (GSLightType(emitter) == kGSLightTypeEnvironment)
        {
            float3 sky = emitter.color * emitter.power;
            if (globalParams.hasEnvMap && GSLightHasFlag(emitter,uint(GSLightFlagsBits.EnvironmentMap)))
                sky *= max(0,globalParams.envSHCoeffs[0]*.28209479f);
            d += sky * base.rgb * (1-mr.y);
            continue;
        }
#if OIT_RT
        emitter = RasterLightForView(emitter, i, v.world, globalParams.dbgViewFlags);
#else
        if (globalParams.dbgViewFlags & uint(ViewFlagsBits.ForceRasterHardShadows))
            emitter = PunctualLight(emitter,v.world);
#endif
        // Stable sample per emitter, independent of submission order.
        LightLiSample sample = SampleAnalyticLight(emitter,ctx,frac(i*float2(.75487767f,.5698403f)));
        float3 wi = toLocal.rotate(sample.wi);
        if (sample.pdf <= 0 || wi.z <= 0) continue;
#if OIT_RT
        if (GSLightHasFlag(emitter,uint(GSLightFlagsBits.UseShadow)) && sample.dist > 2*EPS_TMin)
        {
            RayDesc ray = {OffsetRay(v.world+n*globalParams.rasterRTShadowBias,n),EPS_TMin,sample.wi,sample.dist-EPS_TMin};
            if (TraceSceneClosest(scene,ray,globalParams,instances,materials,staticPrimitives,dynamicPrimitives,
                                  materialSampler,pixel).valid) continue;
        }
#endif
        float3 fd, fs;
        bsdf.f(wo,wi,TransportMode.Radiance,fd,fs);
        float3 irradiance = sample.Li * (wi.z/sample.pdf);
        d += fd * irradiance;
        s += fs * irradiance;
    }
    float z = FroxelViewDepth(v.pos.z);
#if OIT_FOG
    float4 fog = FogAtDepth(pc.fog,FroxelUV(screen),z);
    d = fog.rgb + fog.a*d;
    s *= fog.a;
#endif
#ifdef OIT_CAPTURE
    uint slot;
    InterlockedAdd(fragments[0].x,1,slot);
    if (slot < pc.capacity)
    {
        fragments[1+2*slot] = uint4(pixel.y*uint(globalParams.fbWidth)+pixel.x,asuint(z),v.material,v.triangle);
        fragments[2+2*slot] = asuint(float4(d+s,alpha));
    }
#endif
    float w = alpha, tau = alpha;
#if OIT_GRID
    uint layer; float t;
    uint prefix = visibility[Cell(tile,tileDepth > 0 ? FroxelViewDepth(tileDepth) : z,layer,t)];
    float V = exp(-float(prefix & 0x7fffffffu) / 65536.f);
    w = max(alpha * V, 1e-6f);
    tau = OpticalDepth(alpha);
    if (pc.display)
    {
        s = 0;
        if (pc.display == 1) d = float3(t,float(layer+1)/pc.grid.slices,0);
        if (pc.display == 2) d = V;
        if (pc.display == 3) d = (prefix >> 31) ? float3(1,0,0) : 0;
        if (pc.display == 4) d = alpha * V < 1e-6f ? float3(1,0,1) : 0;
    }
#endif
    Layers output;
    output.diffuse = float4(w*d,w);
    output.specular = float4(w*s,tau);
    return output;
}
#endif
