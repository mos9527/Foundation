import IMaterialTexture;
import IGPUScene;
import IGPUMesh;
import IBindless;
import ITables;
import IFlags;
import ICommon;
import ILight;
import IAnalyticLight;
import IBSDF;
import IBSSRDF;
import IMaterial;
import IMath;
import IBxDF;
import IPTCamera;

#ifndef SHARC_UPDATE
#define SHARC_UPDATE 0
#endif
#ifndef PT_LIGHT_FEEDBACK
#define PT_LIGHT_FEEDBACK 0
#endif
#ifndef PT_VOLUMES
#define PT_VOLUMES 0
#endif

// SER coherence hint layout:
//   [7:6] hit class (miss, analytic light, triangle, curve)
//   [5:0] mixed material/light key
static const uint kSERCoherenceHintBits = 8u;

static const uint kRayTypeSurface = 0u;
static const uint kRayTypeShadow = 1u;
static const uint kRayTypeBSSRDFQuery = 2u;
static const uint32_t kLightInstanceBit = 1u << 23;


[[SpecializationConstant]] uint kCompileOptions;
static const bool traceCurves = (kCompileOptions & uint(PTCompileOptionsBits.NoCurves)) == 0u;
static const bool traceSubsurface = (kCompileOptions & uint(PTCompileOptionsBits.NoSubsurface)) == 0u;

uniform UBO globalParams;
// Scene
RaytracingAccelerationStructure TLAS;
ByteAddressBuffer gInstances;
// Primitives, either static or dynamic
ByteAddressBuffer gPrimBuffer;
ByteAddressBuffer gDynamicPrimBuffer;
ByteAddressBuffer gMaterials;
// Lights
// GPUScene sorts these by type (env, directional, ...see kGSLightType*)
// gLights[0] always exists and is the environment light.
ByteAddressBuffer gLights;
ByteAddressBuffer gEmissiveClusters;
#include "ILightBVH.slang"
#if PT_LIGHT_FEEDBACK
static const bool useGuide = (kCompileOptions & uint(PTCompileOptionsBits.NEEAT)) != 0u;
static const bool resampleNEE = (kCompileOptions & uint(PTCompileOptionsBits.ResampleNEE)) != 0u;
#include "NEE-AT.slang"
#endif

float PathLightPMF(LightSampleContext ctx, uint id, bool uniformLights)
{
#if PT_LIGHT_FEEDBACK
    return GuidedPMF(ctx, id, uniformLights);
#else
    return EvalLightSelectionPMF(ctx, id, uniformLights);
#endif
}
SamplerState gTexSampler;

#if !SHARC_UPDATE
// Path radiance accumulation buffers
RWTexture2D<float4> diffuse;            // Diffuse lobe radiance
RWTexture2D<float4> specular;           // Specular lobe radiance (incl. transmission)
RWTexture2D<float> depth;               // NDC depth
// Auxilary buffers
RWTexture2D<uint32_t> instanceIDBuffer;
#endif

// Hit state helpers
struct RayCone
{
    float width;
    float spreadSlope;
};

struct CameraRay
{
    RayDesc ray;
    RayCone rayCone;
};

struct HitState
{
    float3 position;
    float3 normal;
    float3 geometryNormal;
    float3 tangent;
    float3 bitangent;
    float2 uv;
    float2 uvDX;
    float2 uvDY;
};


float3 WorldToShadingLocal(HitState hit, float3 v)
{
    return float3(dot(v, hit.tangent), dot(v, hit.bitangent), dot(v, hit.normal));
}

float3 ShadingLocalToWorld(HitState hit, float3 v)
{
    return v.x * hit.tangent + v.y * hit.bitangent + v.z * hit.normal;
}

RayDesc SpawnSurfaceRay(HitState hit, float3 wi)
{
    float3 direction = normalize(ShadingLocalToWorld(hit, wi));
    float3 origin = OffsetRay(hit.position, FaceForward(hit.geometryNormal, direction));
    // OffsetRay already separates the ray from the surface. A second bias can skip thin walls.
    RayDesc ray = {origin, 0.0f, direction, INF};
    return ray;
}

void SetHitShadingNormal(inout HitState hit, float3 normal)
{
    float bitangentSign = dot(cross(hit.normal, hit.tangent), hit.bitangent) >= 0.0f ? 1.0f : -1.0f;
    if (LengthSquared(normal) <= 1e-8f)
        normal = hit.normal;
    hit.normal = normalize(normal);

    float3 tangent = hit.tangent - hit.normal * dot(hit.tangent, hit.normal);
    if (LengthSquared(tangent) <= 1e-8f)
    {
        float3 fallbackBitangent;
        CoordinateSystem(hit.normal, tangent, fallbackBitangent);
        hit.tangent = normalize(tangent);
        hit.bitangent = normalize(fallbackBitangent) * bitangentSign;
        return;
    }

    hit.tangent = normalize(tangent);
    hit.bitangent = normalize(cross(hit.normal, hit.tangent)) * bitangentSign;
}

void RotateHitTangentFrame(inout HitState hit, float2 direction)
{
    if (LengthSquared(direction) <= 1e-8f)
        direction = float2(1.0f, 0.0f);
    direction = normalize(direction);

    float3 tangent = hit.tangent;
    float3 bitangent = hit.bitangent;
    hit.tangent = normalize(direction.x * tangent + direction.y * bitangent);
    hit.bitangent = normalize(-direction.y * tangent + direction.x * bitangent);
}

uint GetInstanceBufferIndex(uint localInstanceIndex)
{
    return globalParams.instances.offset + localInstanceIndex;
}

uint GetMaterialBufferIndex(uint localMaterialIndex)
{
    return globalParams.materials.offset + localMaterialIndex;
}

bool IsLightInstance(uint instance)
{
    return (instance & kLightInstanceBit) != 0u;
}

uint GetLightIndex(uint lightInstance)
{
    return lightInstance & ~kLightInstanceBit;
}

GSInstance LoadSceneInstance(uint localInstanceIndex)
{
    return GSLoad<GSInstance>(gInstances, NonUniformResourceIndex(GetInstanceBufferIndex(localInstanceIndex)));
}

bool IsCurveInstance(uint instance)
{
    if (!traceCurves)
        return false;
    return GSInstanceType(LoadSceneInstance(instance)) == kGSInstanceTypeCurve;
}

GSMaterial LoadMaterial(uint localMaterialIndex)
{
    return GSLoad<GSMaterial>(gMaterials, NonUniformResourceIndex(GetMaterialBufferIndex(localMaterialIndex)));
}

GSLight LoadSceneLight(uint localLightIndex)
{
    return GSLoad<GSLight>(gLights, NonUniformResourceIndex(globalParams.lights.offset + localLightIndex));
}

void ApplyRayConeAnisotropy(inout HitState hit, GSInstance inst,
                            float3 p0, float3 p1, float3 p2,
                            float2 u0, float2 u1, float2 u2,
                            float3 rayDirection,
                            float rayConeWidth)
{
    float rayConeRadiusAtIntersection = rayConeWidth * 0.5f;
    float normalDotRay = dot(hit.geometryNormal, rayDirection);
    float3 majorDirection = rayDirection - normalDotRay * hit.geometryNormal;
    float3 minorDirection;
    if (LengthSquared(majorDirection) > 1e-8f)
    {
        majorDirection = normalize(majorDirection);
        minorDirection = normalize(cross(hit.geometryNormal, majorDirection));
    }
    else
    {
        CoordinateSystem(hit.geometryNormal, majorDirection, minorDirection);
    }

    float3 ellipseAxis0 = majorDirection * (rayConeRadiusAtIntersection / max(abs(normalDotRay), 1e-4f));
    float3 ellipseAxis1 = minorDirection * rayConeRadiusAtIntersection;

    // Transform points to world space
    float3 wp0 = inst.rotation.rotate(p0 * inst.scale) + inst.transform;
    float3 wp1 = inst.rotation.rotate(p1 * inst.scale) + inst.transform;
    float3 wp2 = inst.rotation.rotate(p2 * inst.scale) + inst.transform;
    
    float3 d = hit.position - wp0;
    float3 edge01 = wp1 - wp0;
    float3 edge02 = wp2 - wp0;
    float oneOverAreaTriangle = 1.0f / dot(hit.geometryNormal, cross(edge01, edge02));

    float3 edgeP;
    float u, v;
    
    edgeP = d + ellipseAxis0;
    u = dot(hit.geometryNormal, cross(edgeP, edge02)) * oneOverAreaTriangle;
    v = dot(hit.geometryNormal, cross(edge01, edgeP)) * oneOverAreaTriangle;
    hit.uvDX = (1.0f - u - v) * u0 + u * u1 + v * u2 - hit.uv;

    edgeP = d + ellipseAxis1;
    u = dot(hit.geometryNormal, cross(edgeP, edge02)) * oneOverAreaTriangle;
    v = dot(hit.geometryNormal, cross(edge01, edgeP)) * oneOverAreaTriangle;
    hit.uvDY = (1.0f - u - v) * u0 + u * u1 + v * u2 - hit.uv;
}

float4 SampleMaterialTexture(HitState hit, uint channel, uint textureIndex, GSUVTransform mapping)
{
    if ((kCompileOptions & uint32_t(PTCompileOptionsBits.ForceTextureLOD0)) != 0)
        return MaterialSampleLevel(globalParams, textureIndex, mapping, gTexSampler, hit.uv, 0, channel);
    return MaterialSampleGrad(globalParams, textureIndex, mapping, gTexSampler, hit.uv, hit.uvDX, hit.uvDY, channel);
}

HitState GetHitState(ByteAddressBuffer prims, uint meshOffset, uint primitive, float2 bary, GSInstance inst,
                     float3 rayOrigin, float3 rayDirection, float hitT,
                     float rayConeWidth)
{
    HitState hit;
    hit.uvDX = float2(0.0f);
    hit.uvDY = float2(0.0f);

    // Barycentric weights
    const float3 barycentrics = float3(1.0 - bary.x - bary.y, bary.x, bary.y);

    // Fetch triangle indices
    GSMesh mesh = GSLoadPrimitive<GSMesh>(prims, meshOffset);
    uint i0 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 0) * sizeof(uint32_t));
    uint i1 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 1) * sizeof(uint32_t));
    uint i2 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 2) * sizeof(uint32_t));

    // Fetch and decode vertices
    bool dynamic = GSInstanceIsDynamic(inst);
    FDynamicVertex vq0 = GSLoadMeshVertex(prims, dynamic, mesh.vertices.offset, i0, mesh.frame);
    FDynamicVertex vq1 = GSLoadMeshVertex(prims, dynamic, mesh.vertices.offset, i1, mesh.frame);
    FDynamicVertex vq2 = GSLoadMeshVertex(prims, dynamic, mesh.vertices.offset, i2, mesh.frame);
    float3 p0, p1, p2;
    float3 n0, n1, n2;
    float3 t0, t1, t2;
    float bi0, bi1, bi2;
    float2 u0, u1, u2;
    DecodeMeshVertex(vq0, p0, n0, t0, bi0, u0);
    DecodeMeshVertex(vq1, p1, n1, t1, bi1, u1);
    DecodeMeshVertex(vq2, p2, n2, t2, bi2, u2);

    // Reconstruct on the BLAS triangle, adding the base vertex and translation last.
    precise float3 edge01 = p1 - p0;
    precise float3 edge02 = p2 - p0;
    precise float3 objectPosition = p0 + (bary.x * edge01 + bary.y * edge02);
    precise float3 worldPosition = inst.rotation.rotate(objectPosition * inst.scale) + inst.transform;
    hit.position = worldPosition;

    // Interpolate vertex attributes (model space)
    const float3 normal         = normalize(n0 * barycentrics.x + n1 * barycentrics.y + n2 * barycentrics.z);
    const float3 tangent        = normalize(t0 * barycentrics.x + t1 * barycentrics.y + t2 * barycentrics.z);
    const float  bitangentSign  = bi0 * barycentrics.x + bi1 * barycentrics.y + bi2 * barycentrics.z;
    hit.uv                      = u0 * barycentrics.x + u1 * barycentrics.y + u2 * barycentrics.z;

    // Geometry normal from triangle edges
    const float3 geoNormal = normalize(cross(edge01, edge02));

    // TLAS uses R * S, so normals use R * inverse(S).
    float3 invScale = 1.0f / inst.scale;
    hit.normal         = normalize(inst.rotation.rotate(normal * invScale));
    hit.tangent        = normalize(inst.rotation.rotate(tangent * inst.scale));
    hit.geometryNormal = normalize(inst.rotation.rotate(geoNormal * invScale));
    float scaleSign = sign(inst.scale.x) * sign(inst.scale.y) * sign(inst.scale.z);
    hit.bitangent      = cross(hit.normal, hit.tangent) * (bitangentSign * scaleSign > 0.0f ? 1 : -1);
    SetHitShadingNormal(hit, hit.normal);
    
    if (rayConeWidth > 0.0f)
        ApplyRayConeAnisotropy(hit, inst, p0, p1, p2, u0, u1, u2, rayDirection, rayConeWidth);
    return hit;
}

HitState GetHitState(ByteAddressBuffer prims, uint meshOffset, uint primitive, float2 bary, GSInstance inst, float3 rayOrigin, float3 rayDirection, float hitT)
{
    return GetHitState(prims, meshOffset, primitive, bary, inst, rayOrigin, rayDirection, hitT, 0.0f);
}

HitState GetHitState(uint meshOffset, uint primitive, float2 bary, GSInstance inst, float3 rayOrigin, float3 rayDirection, float hitT, float rayConeWidth)
{
    if (GSInstanceIsDynamic(inst))
        return GetHitState(gDynamicPrimBuffer, meshOffset, primitive, bary, inst, rayOrigin, rayDirection, hitT, rayConeWidth);
    return GetHitState(gPrimBuffer, meshOffset, primitive, bary, inst, rayOrigin, rayDirection, hitT, rayConeWidth);
}
HitState GetHitState(uint meshOffset, uint primitive, float2 bary, GSInstance inst, float3 rayOrigin, float3 rayDirection, float hitT)
{
    return GetHitState(meshOffset, primitive, bary, inst, rayOrigin, rayDirection, hitT, 0.0f);
}

float2 GetHitUV(ByteAddressBuffer prims, bool dynamic, uint meshOffset, uint primitive, float2 bary)
{
    const float3 barycentrics = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
    GSMesh mesh = GSLoadPrimitive<GSMesh>(prims, meshOffset);
    uint i0 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 0) * sizeof(uint32_t));
    uint i1 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 1) * sizeof(uint32_t));
    uint i2 = GSLoadPrimitive<uint32_t>(prims, mesh.indices.offset + (primitive * 3 + 2) * sizeof(uint32_t));

    float2 u0 = GSLoadMeshUV(prims, dynamic, mesh.vertices.offset, i0);
    float2 u1 = GSLoadMeshUV(prims, dynamic, mesh.vertices.offset, i1);
    float2 u2 = GSLoadMeshUV(prims, dynamic, mesh.vertices.offset, i2);
    
    return u0 * barycentrics.x + u1 * barycentrics.y + u2 * barycentrics.z;
}

float2 GetHitUV(uint meshOffset, uint primitive, float2 bary, GSInstance inst)
{
    if (GSInstanceIsDynamic(inst))
        return GetHitUV(gDynamicPrimBuffer, true, meshOffset, primitive, bary);
    return GetHitUV(gPrimBuffer, false, meshOffset, primitive, bary);
}

// Infinite tapered-cone intersector (Inigo Quilez, MIT) with origin re-centering
// for numerical stability (Ray Tracing Gems II, ch. 34).
float4 IntersectInfiniteCone(float3 ro, float3 rd, float3 pa, float3 pb, float ra, float rb)
{
    float3 oa = ro - pa;
    float tOffset = -dot(rd, oa);
    float3 roOffset = tOffset * rd;
    oa = ro + roOffset - pa;

    float3 ba = pb - pa;
    float rr = ra - rb;
    float m0 = dot(ba, ba);
    float m1 = dot(ba, oa);
    float m2 = dot(ba, rd);
    float m3 = dot(rd, oa);
    float m5 = dot(oa, oa);
    float d2 = m0 - rr * rr;

    float k2 = d2 - m2 * m2;
    float k1 = d2 * m3 - m1 * m2 + m2 * rr * ra;
    float k0 = d2 * m5 - m1 * m1 + m1 * rr * ra * 2.0f - m0 * ra * ra;

    float h = k1 * k1 - k0 * k2;
    if (h < 0.0f)
        return float4(-1.0f, 0.0f, 0.0f, 0.0f);

    float t = (-sqrt(h) - k1) / k2;
    if (t + tOffset < 0.0f)
        return float4(-1.0f, 0.0f, 0.0f, 0.0f);

    float y = m1 - ra * rr + t * m2;
    float3 hitPoint = d2 * (oa + t * rd);
    float3 axisPoint = ba * y;
    float3 normal = normalize(hitPoint - axisPoint);
    return float4(t + tOffset, normal);
}

FCurveLeaf LoadCurveLeaf(GSCurveSet curve, uint primitive, bool isDynamic)
{
    uint leafIndex = primitive / 4u;
    return GSLoadPrimitive<FCurveLeaf>(gPrimBuffer, gDynamicPrimBuffer, isDynamic,
                                      curve.leaves.offset + leafIndex * sizeof(FCurveLeaf));
}

HitState GetCurveHitState(uint curveOffset, uint primitive, float2 /*triangleBary*/, GSInstance inst,
                          float3 rayOrigin, float3 rayDirection, float hitT)
{
    HitState hit;
    hit.uvDX = float2(0.0f);
    hit.uvDY = float2(0.0f);

    bool isDynamic = GSInstanceIsDynamic(inst);
    GSCurveSet curve = GSLoadPrimitive<GSCurveSet>(gPrimBuffer, gDynamicPrimBuffer, isDynamic, curveOffset);
    FCurveLeaf leaf = LoadCurveLeaf(curve, primitive, isDynamic);

    float3 objRo = inst.rotation.conjugate().rotate(rayOrigin - inst.transform) / inst.scale;
    float3 objRd = inst.rotation.conjugate().rotate(rayDirection) / inst.scale;
    if (LengthSquared(objRd) <= 1e-12f)
        objRd = float3(0.0f, 0.0f, 1.0f);

    float3 axis = leaf.p1 - leaf.p0;
    float axisLen2 = LengthSquared(axis);
    float3 tangent = axisLen2 > 1e-12f ? normalize(axis) : float3(0.0f, 1.0f, 0.0f);

    float4 coneHit = IntersectInfiniteCone(objRo, objRd, leaf.p0, leaf.p1, leaf.r0, leaf.r1);
    float3 localNormal;
    float localU;
    if (coneHit.x >= 0.0f)
    {
        localNormal = coneHit.yzw;
        float3 objHit = objRo + objRd * coneHit.x;
        localU = axisLen2 > 1e-12f ? saturate(dot(objHit - leaf.p0, axis) / axisLen2) : 0.0f;
    }
    else
    {
        // Degenerate / near-parallel fallback: project the triangle hit onto the segment.
        float3 worldHit = rayOrigin + rayDirection * hitT;
        float3 objHit = inst.rotation.conjugate().rotate(worldHit - inst.transform) / inst.scale;
        localU = axisLen2 > 1e-12f ? saturate(dot(objHit - leaf.p0, axis) / axisLen2) : 0.0f;
        float3 axisPoint = lerp(leaf.p0, leaf.p1, localU);
        float3 radial = objHit - axisPoint;
        if (LengthSquared(radial) <= 1e-12f)
        {
            float3 fallback;
            CoordinateSystem(tangent, localNormal, fallback);
        }
        else
            localNormal = normalize(radial);
    }

    float radius = lerp(leaf.r0, leaf.r1, localU);
    float3 axisPoint = lerp(leaf.p0, leaf.p1, localU);
    float3 objPosition = axisPoint + localNormal * max(radius, 0.0f);
    hit.position = inst.rotation.rotate(objPosition * inst.scale) + inst.transform;

    float3 viewLocal = -normalize(objRd);
    float3 facing = viewLocal - tangent * dot(viewLocal, tangent);
    float3 localBitangent;
    if (LengthSquared(facing) > 1e-12f)
    {
        facing = normalize(facing);
        localBitangent = normalize(cross(tangent, facing));
    }
    else
    {
        CoordinateSystem(tangent, facing, localBitangent);
    }
    if (dot(localNormal, facing) < 0.0f)
        localNormal = -localNormal;

    float h = clamp(dot(localNormal, localBitangent), -1.0f, 1.0f);
    hit.uv = float2(lerp(leaf.u0, leaf.u1, localU), 0.5f * (h + 1.0f));

    localBitangent = normalize(cross(localNormal, tangent));
    if (LengthSquared(localBitangent) <= 1e-12f)
        localBitangent = normalize(cross(facing, tangent));

    float3 invScale = 1.0f / inst.scale;
    hit.normal = normalize(inst.rotation.rotate(localNormal * invScale));
    hit.geometryNormal = hit.normal;
    hit.tangent = normalize(inst.rotation.rotate(tangent * inst.scale));
    hit.bitangent = normalize(inst.rotation.rotate(localBitangent * inst.scale));
    SetHitShadingNormal(hit, hit.normal);
    return hit;
}

static const uint32_t INSTANCE_NO_HIT = ~0u;

enum HitKind
{
    None = 0,
    Triangle = 1,
    Disk = 2,
    Rect = 3,
    Curve = 4,
    Point = 5,
    Spot = 6
};

struct HitPayload
{
    uint32_t instance;
    uint32_t primitive;
    float2 bary;
    float hitT;

    bool IsHit() { return instance != INSTANCE_NO_HIT; }
};

struct HitRecord
{
    HitKind kind;
    HitPayload raw;
    uint32_t lightIndex;
    float3 position;

    __init()
    {
        this.kind = HitKind::None;
        this.raw = {};
        this.lightIndex = ~0u;
        this.position = float3(0.0f);
    }
};

HitKind HitKindFromLight(GSLight light)
{
    uint32_t type = GSLightType(light);
    if (type == kGSLightTypePoint)
        return HitKind::Point;
    if (type == kGSLightTypeSpot)
        return HitKind::Spot;
    if (type == kGSLightTypeDisk)
        return HitKind::Disk;
    if (type == kGSLightTypeRect)
        return HitKind::Rect;
    return HitKind::None;
}

bool IsAnalyticLightHit(HitKind kind)
{
    return kind == HitKind::Point || kind == HitKind::Spot ||
        kind == HitKind::Disk || kind == HitKind::Rect;
}

bool IsMaterialSurfaceHit(HitKind kind)
{
    return kind == HitKind::Triangle || (traceCurves && kind == HitKind::Curve);
}

HitRecord MakeHitRecord(HitPayload payload, RayDesc ray)
{
    HitRecord hit = HitRecord();
    hit.raw = payload;
    if (!payload.IsHit())
        return hit;

    hit.position = ray.Origin + ray.Direction * payload.hitT;
    if (IsLightInstance(payload.instance))
    {
        hit.lightIndex = GetLightIndex(payload.instance);
        hit.kind = HitKindFromLight(LoadSceneLight(hit.lightIndex));
        return hit;
    }
    if (IsCurveInstance(payload.instance))
    {
        hit.kind = HitKind::Curve;
        return hit;
    }

    hit.kind = HitKind::Triangle;
    return hit;
}

bool IsPanoramicCamera()
{
    return globalParams.cameraProjection == uint32_t(CameraProjection::Panoramic);
}

float2 CameraNDC(float2 pixelSample)
{
    return PTCameraNDC(pixelSample, float2(globalParams.fbWidth, globalParams.fbHeight));
}

float3 GeneratePrimaryRayDirection(float2 pixelSample, bool referenceCamera)
{
    uint projection = referenceCamera ? globalParams.cameraProjection : uint(CameraProjection::Perspective);
    return PTPrimaryRayDirection(pixelSample, float2(globalParams.fbWidth, globalParams.fbHeight),
                                 globalParams.cameraTanHalfFov, globalParams.inverseView, projection);
}

float WorldToNDCDepth(float3 worldPosition)
{
    // Nonlinear lenses include directions outside the forward projection's depth range.
    if (!IsMatrixProjection(globalParams.cameraProjection))
        return globalParams.zNear / max(globalParams.zNear, length(worldPosition - globalParams.camPosition.xyz));
    float4 clipPosition = mul(mul(globalParams.proj, globalParams.view), float4(worldPosition, 1.0f));
    return saturate(clipPosition.z / clipPosition.w);
}

float2 SampleAnamorphicLens(float2 u)
{
    uint blades = globalParams.apertureBlades;
    float2 bokeh = blades < 3u
        ? SampleConcentricDisk(u)
        : SampleRegularPolygonLens(float(blades), globalParams.apertureRotation, u);

    bokeh.x *= 1.0f / max(globalParams.apertureRatio, EPS);
    return bokeh;
}

RayDesc MakeCameraRay(float3 direction, float2 lensSample)
{
    RayDesc ray;
    ray.Origin = globalParams.camPosition.xyz;
    ray.Direction = direction;
    ray.TMin = EPS_TMin;
    ray.TMax = INF;

    // Simple Physical Lens
    // https://www.pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models#fragment-Computepointonplaneoffocus-0
    // https://github.com/nvpro-samples/vk_gltf_renderer/blob/master/shaders/gltf_pathtrace.slang#L922
    if (any(lensSample != 0.0f))
    {
        float3 focalPoint = globalParams.focalDistance * ray.Direction;
        // Perspective focus distance is measured along the optical axis. Intersect the ray
        // with that plane so off-axis subjects at the same view depth stay in focus.
        if (globalParams.cameraProjection == uint(CameraProjection::Perspective))
            focalPoint /= max(dot(ray.Direction, globalParams.camDirection.xyz), EPS);
        float3 T = normalize(mul(globalParams.inverseView, float4(1, 0, 0, 0)).xyz);
        float3 B = normalize(mul(globalParams.inverseView, float4(0, 1, 0, 0)).xyz);
        float3 lensPoint = lensSample.x * T + lensSample.y * B;
        ray.Origin += lensPoint;
        ray.Direction = normalize(focalPoint - lensPoint);
    }

    return ray;
}

CameraRay GenerateCameraRay<S : ISampler>(uint2 pixel, inout S rng, bool referenceCamera, bool debugView)
{
    float2 pixelSample;
    if (!debugView && (kCompileOptions & uint32_t(PTCompileOptionsBits.TemporalReconstruction)) != 0u)
    {
        // Invert the clip-space translation to trace through the jittered projection's pixel center.
        float2 sampleOffset = globalParams.rasterJitterNDC * float2(-0.5f * globalParams.fbWidth, 0.5f * globalParams.fbHeight);
        pixelSample = float2(pixel) + 0.5f + sampleOffset;
    }
    else
        pixelSample = PTSampleCameraPixel(pixel, rng, debugView);
    CameraRay cameraRay;
    if (globalParams.cameraProjection == uint32_t(CameraProjection::Orthographic))
    {
        float2 halfExtent = globalParams.cameraTanHalfFov;
        float3 origin = float3(CameraNDC(pixelSample) * halfExtent, 0.0f);
        cameraRay.ray.Origin = mul(globalParams.inverseView, float4(origin, 1.0f)).xyz;
        cameraRay.ray.Direction = globalParams.camDirection.xyz;
        cameraRay.ray.TMin = globalParams.zNear;
        cameraRay.ray.TMax = globalParams.proj[2][3] / globalParams.proj[2][2];
        cameraRay.rayCone.width = (kCompileOptions & uint32_t(PTCompileOptionsBits.ForceTextureLOD0)) != 0
            ? 0.0f : 2.0f * halfExtent.y / globalParams.fbHeight;
        cameraRay.rayCone.spreadSlope = 0.0f;
        return cameraRay;
    }
    float2 lensSample = float2(0.0f);
    if (referenceCamera && !debugView && !IsPanoramicCamera() && globalParams.aperture > EPS)
        lensSample = SampleAnamorphicLens(rng.sample2D()) * globalParams.aperture;
    float3 p0 = GeneratePrimaryRayDirection(pixelSample, referenceCamera);
    cameraRay.ray = MakeCameraRay(p0, lensSample);
    cameraRay.rayCone.width = 0.0f;
    float3 p1 = GeneratePrimaryRayDirection(pixelSample + float2(1.0f, 0.0f), referenceCamera);
    cameraRay.rayCone.spreadSlope = 2.0f * length(p1 - p0) / max(length(p1 + p0), EPS);

    if ((kCompileOptions & uint32_t(PTCompileOptionsBits.ForceTextureLOD0)) != 0)
    {
        cameraRay.rayCone.spreadSlope = 0.0f;
    }
    return cameraRay;
}

// SER Helpers
uint SERHashCombine(uint hash, uint value)
{
    return hash * 31u + value;
}

uint GetSERMaterialFamily(GSMaterial material, bool isCurve)
{
    if (material.shaderBlockID == kMaterialShaderBlockHair)
        return 4u;

    if (traceSubsurface && !isCurve &&
        material.subsurfaceFactor > EPS &&
        material.subsurfaceScale > EPS &&
        MaxComponent(material.subsurfaceRadius) > EPS)
        return 3u;

    if (material.transmissionFactor > EPS || material.transmissionTexture != ~0u)
        return 2u;

    if (material.metallicFactor > 0.5f ||
        material.roughnessFactor < 0.25f ||
        material.specularFactor > 1.25f ||
        material.anisotropyStrength > EPS ||
        material.anisotropyTexture != ~0u ||
        material.clearcoatFactor > EPS ||
        material.clearcoatTexture != ~0u)
        return 1u;

    return 0u;
}

uint GetSERMaterialFeatureFlags(GSMaterial material)
{
    uint flags = 0u;
    if (material.baseColorTexture != ~0u ||
        material.metallicRoughnessTexture != ~0u ||
        material.transmissionTexture != ~0u ||
        material.specularTexture != ~0u ||
        material.specularColorTexture != ~0u ||
        material.clearcoatTexture != ~0u ||
        material.clearcoatRoughnessTexture != ~0u)
        flags |= 1u;
    if (material.normalTexture != ~0u)
        flags |= 2u;
    if (material.anisotropyStrength > EPS || material.anisotropyTexture != ~0u)
        flags |= 4u;
    if (MaxComponent(material.emissiveFactor) > EPS || material.emissiveTexture != ~0u)
        flags |= 8u;
    return flags;
}

uint BuildSERMaterialKey(uint materialIndex, GSMaterial material, bool isCurve, uint bounce)
{
    uint hash = 17u;
    hash = SERHashCombine(hash, material.shaderBlockID);
    hash = SERHashCombine(hash, GetSERMaterialFamily(material, isCurve));
    hash = SERHashCombine(hash, GetSERMaterialFeatureFlags(material));
    hash = SERHashCombine(hash, min(bounce, 3u));
    hash = SERHashCombine(hash, materialIndex);
    return hash & 0x3Fu;
}

uint BuildSERCoherenceHint(HitPayload payload, uint bounce)
{
    if (payload.instance == INSTANCE_NO_HIT)
        return 0u;

    uint instanceID = payload.instance;
    if (IsLightInstance(instanceID))
    {
        GSLight light = LoadSceneLight(GetLightIndex(instanceID));
        uint hash = SERHashCombine(17u, GSLightType(light));
        hash = SERHashCombine(hash, min(bounce, 3u));
        return (1u << 6) | (hash & 0x3Fu);
    }

    bool isCurve = IsCurveInstance(instanceID);
    uint materialIndex;
    if (isCurve)
    {
        GSInstance inst = LoadSceneInstance(instanceID);
        materialIndex = inst.materialIndex;
    }
    else
    {
        GSInstance inst = LoadSceneInstance(instanceID);
        materialIndex = inst.materialIndex;
    }

    GSMaterial material = LoadMaterial(materialIndex);
    uint hitClass = isCurve ? 3u : 2u;
    return (hitClass << 6) | BuildSERMaterialKey(materialIndex, material, isCurve, bounce);
}

// -- Light Sampling
bool TraceShadowRay<S : ISampler>(float3 origin, float3 direction, float tMax, inout S rng, float tMin = EPS_TMin)
{
    RayDesc ray = {origin, tMin, direction, tMax};

    RayQuery<RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_CULL_BACK_FACING_TRIANGLES> q;
    q.TraceRayInline(TLAS, RAY_FLAG_NONE, uint(GSRayMask::Geometry), ray);

    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            uint instance = q.CandidateInstanceID();
            if (IsLightInstance(instance))
                continue;
            if (IsCurveInstance(instance))
            {
                q.CommitNonOpaqueTriangleHit();
                continue;
            }

            uint primitive = q.CandidatePrimitiveIndex();
            float2 bary = q.CandidateTriangleBarycentrics();
            if (!EvaluateOpacityAlphaTest(instance, primitive, bary, rng))
                q.CommitNonOpaqueTriangleHit();
        }
    }
    return q.CommittedStatus() != 0;
}

InfiniteLight MakeEnvironmentLight(GSLight gl)
{
    bool mapped = GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.EnvironmentMap));
    return InfiniteLight(
        SampledSpectrum(gl.color * gl.power * (mapped ? globalParams.envRadianceScale : 1.f)),
        mapped,
        gl.params.x,
        globalParams.envMapTextureIndex,
        globalParams.envMapMarginalCDFIndex,
        globalParams.envMapConditionalCDFIndex
    );
}

LightLiSample SampleSceneLight(GSLight gl, LightSampleContext ctx, float2 u)
{
    if (GSLightType(gl) == kGSLightTypeEnvironment)
        return MakeEnvironmentLight(gl).Sample_Li(ctx, u);
    return SampleAnalyticLight(gl, ctx, u);
}

uint SampleAliasTable(uint byteOffset, uint count, float u, out float pdf)
{
    uint binIndex = min(uint(u * float(count)), count - 1u);
    float localU = u * float(count) - float(binIndex);
    GSAlias bin = GSLoadPrimitive<GSAlias>(gPrimBuffer, byteOffset + binIndex * sizeof(GSAlias));
    uint selected = localU >= bin.select ? min(bin.alias, count - 1u) : binIndex;
    pdf = GSLoadPrimitive<GSAlias>(gPrimBuffer, byteOffset + selected * sizeof(GSAlias)).prob;
    return selected;
}

void LoadEmissiveClusterTriangle(GSEmissiveCluster cluster, uint triangleIndex,
                                 out float3 p0, out float3 p1, out float3 p2,
                                 out float2 uv0, out float2 uv1, out float2 uv2)
{
    GSInstance inst = LoadSceneInstance(cluster.instanceIndex);
    GSMesh mesh = GSLoadPrimitive<GSMesh>(gPrimBuffer, inst.resourceOffset);
    FMeshlet meshlet =
        GSLoadPrimitive<FMeshlet>(gPrimBuffer, mesh.meshlets.offset + cluster.meshletIndex * sizeof(FMeshlet));
    uint triBase = mesh.meshletTriOffset + meshlet.triOffset + triangleIndex * sizeof(MIndex);
    MIndex tri = GSLoadPrimitive<MIndex>(gPrimBuffer, triBase);
    uint vtxBase = mesh.meshletVtxOffset + meshlet.vtxOffset * sizeof(uint32_t);
    uint i0 = GSLoadPrimitive<uint32_t>(gPrimBuffer, vtxBase + uint(tri.v0) * sizeof(uint32_t));
    uint i1 = GSLoadPrimitive<uint32_t>(gPrimBuffer, vtxBase + uint(tri.v1) * sizeof(uint32_t));
    uint i2 = GSLoadPrimitive<uint32_t>(gPrimBuffer, vtxBase + uint(tri.v2) * sizeof(uint32_t));
    float3 n, t;
    float sign;
    DecodeMeshVertex(GSLoadMeshVertex(gPrimBuffer, false, mesh.vertices.offset, i0, mesh.frame), p0, n, t, sign, uv0);
    DecodeMeshVertex(GSLoadMeshVertex(gPrimBuffer, false, mesh.vertices.offset, i1, mesh.frame), p1, n, t, sign, uv1);
    DecodeMeshVertex(GSLoadMeshVertex(gPrimBuffer, false, mesh.vertices.offset, i2, mesh.frame), p2, n, t, sign, uv2);
    p0 = inst.rotation.rotate(p0 * inst.scale) + inst.transform;
    p1 = inst.rotation.rotate(p1 * inst.scale) + inst.transform;
    p2 = inst.rotation.rotate(p2 * inst.scale) + inst.transform;
}

float3 EvaluateClusterEmission(uint instanceIndex, float2 uv, float3 wo)
{
    GSInstance inst = LoadSceneInstance(instanceIndex);
    GSMaterial material = LoadMaterial(inst.materialIndex);
    float3 emission = material.emissiveFactor;
    if (material.emissiveTexture != ~0u)
        emission *= MaterialSampleLevel(globalParams, material.emissiveTexture, material.emissiveUV, gTexSampler, uv, 0).rgb;
    float clearcoat = material.clearcoatFactor;
    if (material.clearcoatTexture != ~0u)
        clearcoat *= MaterialSampleLevel(globalParams, material.clearcoatTexture, material.clearcoatUV, gTexSampler, uv, 0).r;
    float clearcoatRoughness = material.clearcoatRoughnessFactor;
    if (material.clearcoatRoughnessTexture != ~0u)
        clearcoatRoughness *= MaterialSampleLevel(globalParams, material.clearcoatRoughnessTexture,
                                                  material.clearcoatRoughnessUV, gTexSampler, uv, 0).g;
    return emission * CoatEscape(saturate(clearcoat), saturate(clearcoatRoughness), wo,
                                 globalParams.ggxLutEIndex, globalParams.ggxLutEavgIndex,
                                 globalParams.energyCompensation != 0u);
}

LightLiSample SampleEmissiveCluster(uint clusterIndex, LightSampleContext ctx, float aliasU, float2 u, bool cullFaces)
{
    GSEmissiveCluster cluster = GetEmissiveCluster(clusterIndex);
    if (cluster.triCount == 0u)
        return LightLiSample();
    float trianglePMF;
    uint triangleIndex = SampleAliasTable(cluster.aliasOffset, cluster.triCount, aliasU, trianglePMF);
    if (trianglePMF <= 0.0f)
        return LightLiSample();

    float3 p0, p1, p2;
    float2 uv0, uv1, uv2;
    LoadEmissiveClusterTriangle(cluster, triangleIndex, p0, p1, p2, uv0, uv1, uv2);
    float sqrtU = sqrt(u.x);
    float b1 = sqrtU * (1.0f - u.y);
    float b2 = sqrtU * u.y;
    float2 uv = uv0 + b1 * (uv1 - uv0) + b2 * (uv2 - uv0);
    TriangleLight light = TriangleLight(float3(1.0f), p0, p1 - p0, p2 - p0, true);
    LightLiSample Li = light.Sample_Li(ctx, u);
    float3 wo = float3(0.0f, 0.0f, dot(light.normal, -Li.wi));
    // Direct light samples bypass traversal. The transformed edges already include mirrored scales.
    if (cullFaces)
    {
        uint flags = LoadSceneInstance(cluster.instanceIndex).type;
        if (!(flags & uint(GSInstanceFlagsBits.DoubleSided)) &&
            (wo.z > 0) == ((flags & uint(GSInstanceFlagsBits.CullFront)) != 0))
            return LightLiSample();
    }
    Li.Li = EvaluateClusterEmission(cluster.instanceIndex, uv, wo);
    Li.pdf *= trianglePMF;
    return Li;
}

LightLiSample SampleSceneLight(LightSampleContext ctx, float uc, float aliasU, float2 u, out uint lightIndex)
{
    float selectionPMF;
    bool uniformLights = (kCompileOptions & uint32_t(PTCompileOptionsBits.LightSamplerUniform)) != 0u;
#if PT_LIGHT_FEEDBACK
    if (!SampleGuided(ctx, uc, uniformLights, lightIndex, selectionPMF))
#else
    if (!SampleLightSelection(ctx, uc, lightIndex, selectionPMF, uniformLights))
#endif
        return LightLiSample();

    // Feedback can still contain a light from the previous scene revision.
    if (lightIndex == 1u && ExcludedSunCount() != 0u)
        return LightLiSample();
    bool isCluster = IsClusterSelection(lightIndex);
    LightLiSample Li;
    bool useShadow;
    if (isCluster)
    {
        Li = SampleEmissiveCluster(SelectionIndex(lightIndex), ctx, aliasU, u, true);
        useShadow = true;
    }
    else
    {
        GSLight gl = LoadSceneLight(lightIndex);
        Li = SampleSceneLight(gl, ctx, u);
        useShadow = GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.UseShadow));
    }
    if (Li.pdf > 0.0f)
    {
        SampledSpectrum radiance = Li.Li / (Li.pdf * selectionPMF);
        float mixPDF = Li.isDelta ? Li.pdf : (Li.pdf * selectionPMF);
        return LightLiSample(radiance, Li.wi, mixPDF, Li.isDelta, Li.dist, useShadow);
    }
    return LightLiSample();
}

#if PT_VOLUMES
#define FOG_USE_TLAS 1
#include "IFogVolume.slang"
#endif

bool SampleVisibleSceneLight<S : ISampler>(
    float3 position,
    float3 geometryNormal,
    LightSampleContext ctx,
    inout S rng,
    out LightLiSample Li,
    out uint lightID,
    uint skipVolume,
    bool primary = false,
    uint2 pixel = uint2(0),
    uint sampleIndex = 0)
{
#if PT_LIGHT_FEEDBACK
    bool guided = useGuide && primary;
    uint count = NEECandidateCount(guided);
    PCG nee = PCG(pixel, sampleIndex, 0x62ae71u);
    // Always advance the path sampler by four dimensions, even in split mode.
    float4 xi = float4(rng.sample(), rng.sample(), rng.sample2D());
    NEEReservoir reservoir = {};
    Li = LightLiSample();
    lightID = ~0u;
    [loop] for (uint i = 0; i < count; ++i)
    {
        if (i > 0 || (guided && globalParams.neeATIndependentRNG != 0))
            xi = float4(nee.sample(), nee.sample(), nee.sample2D());
        uint id;
        LightLiSample candidate = SampleSceneLight(ctx, xi.x, xi.y, xi.zw, id);
        if (candidate.pdf <= EPS) continue;
        if (count == 1 || reservoir.Consider(candidate.Li, dot(ctx.ns, candidate.wi), nee.sample()))
        {
            Li = candidate;
            lightID = id;
        }
    }
    if (count > 1 && reservoir.selected > 0) Li.Li *= reservoir.Correction(count);
#else
    Li = SampleSceneLight(ctx, rng.sample(), rng.sample(), rng.sample2D(), lightID);
#endif
    if (Li.pdf <= EPS)
        return false;

    bool surface = any(geometryNormal != 0.0f);
    float3 shadowOrigin = surface ? OffsetRay(position, FaceForward(geometryNormal, Li.wi)) : position;
    float shadowDistance = Li.dist;
    if (shadowDistance < INF)
        shadowDistance = max(EPS_TMin, shadowDistance - max(EPS_TMin, shadowDistance * 1e-4f));
    if (Li.useShadow && TraceShadowRay(shadowOrigin, Li.wi, shadowDistance, rng, surface ? 0.0f : EPS_TMin))
        return false;
#if PT_VOLUMES
    PCG tracking = PCG(float4(shadowOrigin, rng.sample()));
    uint samples = max(1u, globalParams.ptFogShadowSamples);
    float total = 0;
    for (uint i = 0; i < samples; ++i)
        total += FogTransmittance(shadowOrigin, Li.wi, Li.dist, skipVolume, tracking);
    Li.Li *= total / float(samples);
#endif

    return Li.pdf > EPS;
}

bool SampleVisibleSceneLight<S : ISampler>(float3 position, float3 geometryNormal, LightSampleContext ctx,
                                           inout S rng, out LightLiSample Li, uint skipVolume = ~0u)
{
    uint unused;
    return SampleVisibleSceneLight(position, geometryNormal, ctx, rng, Li, unused, skipVolume);
}

void BSDF_f(IBSDF bsdf, float3 wo, float3 wi, TransportMode mode,
            out float3 fDiffuse, out float3 fSpecular)
{
    bsdf.f(wo, wi, mode, fDiffuse, fSpecular);
}

SampledSpectrum BSDF_f(IBSDF bsdf, float3 wo, float3 wi, TransportMode mode)
{
    return bsdf.f(wo, wi, mode);
}

float BSDF_PDF(IBSDF bsdf, float3 wo, float3 wi, TransportMode mode, BxDFReflTransFlags flags)
{
    return bsdf.PDF(wo, wi, mode, flags);
}

BSDFSample BSDF_SampleF(IBSDF bsdf, float3 wo, float uc, float2 u, TransportMode mode,
                        BxDFReflTransFlags flags, out AOVCategory category)
{
    return bsdf.Sample_f(wo, uc, u, mode, flags, category);
}

struct PathRadiance
{
    float3 diffuse;
    float3 specular;

    __init()
    {
        this.diffuse = float3(0.0f);
        this.specular = float3(0.0f);
    }
};

bool ContinueAfterRussianRoulette<S : ISampler>(
    inout float3 beta, float etaScale, uint bounce, inout S rng)
{
    if (any(isnan(beta)) || any(isinf(beta)) || MaxComponent(beta) <= 0.0f)
        return false;
    if (bounce < 2u)
        return true;

    float survival = min(MaxComponent(beta * etaScale), 0.95f);
    if (survival <= 0.0f || rng.sample() >= survival)
        return false;
    beta /= survival;
    return true;
}

void AddRadiance(inout float3 L, float3 v, bool direct = false)
{
    if (any(isnan(v)) || any(isinf(v)))
        return;
    v = max(float3(0.0f), v);
    if (!direct) {
        // Firefly clamp
        // Accounts for samples with very, very low PDFs, such as indirect emission that went through
        // a transmissive object (caustic refraction) or reflected off another specular surface (caustic reflection).
        // A low clamp value helps to reduce variance, albeit at the cost of accuracy (adding bias!)
        // Note that this is _not_ meant for _numerical errors_, which should not present themselves in the first place.
        float maxComp = MaxComponent(v);
        float clampEnergy = exp10(globalParams.ptFireflyClamp);
        if (maxComp > clampEnergy)
            v *= clampEnergy / maxComp;
    }
    L += v;
}

void AddRadianceByCategory(
    inout PathRadiance radiance,
    float3 contrib,
    uint bounce,
    AOVCategory firstBounceCategory,
                           AOVCategory currentCategory,
    bool direct)
{
    AOVCategory category = bounce == 0 ? currentCategory : firstBounceCategory;
    if (category == AOVCategory::Diffuse)
        AddRadiance(radiance.diffuse, contrib, direct);
    else
        AddRadiance(radiance.specular, contrib, direct);
}

float AddLocalDirectLighting<S : ISampler>(
    HitState hit,
    IBSDF bsdf,
    float3 wo,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    inout S rng,
    LightSampleContext ctx,
    inout PathRadiance radiance,
    uint slot = ~0u,
    uint2 pixel = uint2(0),
    uint sampleIndex = 0,
    uint subSample = 0)
{
    LightLiSample Li;
    uint lightID;
    if (!SampleVisibleSceneLight(hit.position, hit.geometryNormal, ctx, rng, Li, lightID, ~0u, bounce == 0,
                                 pixel, sampleIndex))
        return 0.0f;

    float3 wi = WorldToShadingLocal(hit, Li.wi);
    float bsdfPdf = BSDF_PDF(bsdf, wo, wi, TransportMode::Radiance, BxDFReflTransFlags::All);
    // The last vertex has no continuation ray competing with the NEE sample.
    float mis = Li.isDelta || bounce == globalParams.ptMaxBounces ? 1.0f : PowerHeuristic(1, Li.pdf, 1, bsdfPdf);

    if (bounce == 0)
    {
        float3 fD, fS;
        BSDF_f(bsdf, wo, wi, TransportMode::Radiance, fD, fS);
        float3 scale = beta * AbsCosTheta(wi) * Li.Li * mis;
        AddRadiance(radiance.diffuse, fD * scale, true);
        AddRadiance(radiance.specular, fS * scale, true);
#if PT_LIGHT_FEEDBACK
        if (useGuide) RecordFeedback(slot, lightID, (fD + fS) * scale, subSample);
#endif
    }
    else
    {
        float3 f = BSDF_f(bsdf, wo, wi, TransportMode::Radiance) * AbsCosTheta(wi);
        AddRadianceByCategory(radiance, beta * f * Li.Li * mis,
                              bounce, firstBounceCategory, AOVCategory::Diffuse, false);
    }
    return Li.dist;
}

void AddDiffuseDirectLighting<S : ISampler>(
    HitState hit,
    float3 f,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    AOVCategory currentCategory,
    inout S rng,
    LightSampleContext ctx,
    inout PathRadiance radiance)
{
    LightLiSample Li;
    if (!SampleVisibleSceneLight(hit.position, hit.geometryNormal, ctx, rng, Li))
        return;

    float3 wi = WorldToShadingLocal(hit, Li.wi);
    float diffusePdf = CosineHemispherePDF(AbsCosTheta(wi));
    float mis = Li.isDelta || bounce == globalParams.ptMaxBounces ? 1.0f : PowerHeuristic(1, Li.pdf, 1, diffusePdf);
    float3 contrib = beta * f * AbsCosTheta(wi) * Li.Li * mis;
    AddRadianceByCategory(radiance, contrib, bounce, firstBounceCategory, currentCategory, true);
}

void AddSurfaceEmissive(
    IMaterial material,
    float3 wo,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    inout PathRadiance radiance)
{
    AddRadianceByCategory(radiance, beta * material.Le(wo),
                          bounce, firstBounceCategory, AOVCategory::Diffuse, bounce == 0);
}

bool AddEmissiveClusterHitEmission(
    HitPayload payload,
    HitState hitState,
    float3 rayDirection,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    float lastSamplePDF,
    LightSampleContext lastLightCtx,
    inout PathRadiance radiance)
{
    GSInstance inst = LoadSceneInstance(payload.instance);
    if (inst.emissiveClusterOffset == ~0u || GSInstanceIsDynamic(inst) || GSInstanceType(inst) != kGSInstanceTypeMesh)
        return false;
    GSMesh mesh = GSLoadPrimitive<GSMesh>(gPrimBuffer, inst.resourceOffset);
    if (payload.primitive >= mesh.emissivePrimitiveMap.count)
        return false;
    uint packed = GSLoadPrimitive<uint32_t>(gPrimBuffer, mesh.emissivePrimitiveMap.offset + payload.primitive * sizeof(uint32_t));
    if (packed == ~0u)
        return false;
    uint meshletOrdinal = packed >> 8u;
    uint localTriangle = packed & 0xffu;
    uint clusterIndex = inst.emissiveClusterOffset + meshletOrdinal;
    if (clusterIndex >= globalParams.emissiveClusters.count)
        return false;
    GSEmissiveCluster cluster = GetEmissiveCluster(clusterIndex);
    if (localTriangle >= cluster.triCount || cluster.flux <= 0.0f)
        return false;

    float3 emissionWo = float3(0.0f, 0.0f, dot(hitState.geometryNormal, -rayDirection));
    if (bounce == 0u || lastSamplePDF <= EPS)
    {
        float3 emission = EvaluateClusterEmission(payload.instance, hitState.uv, emissionWo);
        AddRadianceByCategory(radiance, beta * emission, bounce, firstBounceCategory,
                              AOVCategory::Diffuse, bounce == 0u);
        return true;
    }

    float trianglePMF =
        GSLoadPrimitive<GSAlias>(gPrimBuffer, cluster.aliasOffset + localTriangle * sizeof(GSAlias)).prob;
    float3 p0, p1, p2;
    float2 uv0, uv1, uv2;
    LoadEmissiveClusterTriangle(cluster, localTriangle, p0, p1, p2, uv0, uv1, uv2);
    TriangleLight light = TriangleLight(float3(1.0f), p0, p1 - p0, p2 - p0, true);
    float lightPDF = PathLightPMF(
        lastLightCtx, kLightSelectionClusterBit | clusterIndex,
        (kCompileOptions & uint32_t(PTCompileOptionsBits.LightSamplerUniform)) != 0u);
    lightPDF *= trianglePMF * light.PDF_Li(lastLightCtx, rayDirection, true);
    float mis = PowerHeuristic(1, lastSamplePDF, 1, lightPDF);
    emissionWo = float3(0.0f, 0.0f, dot(light.normal, -rayDirection));
    float3 emission = EvaluateClusterEmission(payload.instance, hitState.uv, emissionWo);
    AddRadianceByCategory(radiance, beta * emission * mis,
                          bounce, firstBounceCategory, AOVCategory::Diffuse, bounce == 0u);
    return true;
}

void WritePrimaryInstanceID(uint2 pix, uint32_t instanceID)
{
#if !SHARC_UPDATE
    instanceIDBuffer[pix] = instanceID;
#endif
}

bool AddAnalyticLightHitEmission(
    HitRecord hit,
    float3 rayDirection,
    float3 view,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    float lastSamplePDF,
    LightSampleContext lastLightCtx,
    inout PathRadiance radiance,
    out float3 hitPoint)
{
    hitPoint = hit.position;
    if (!IsAnalyticLightHit(hit.kind))
        return false;

    GSLight gl = LoadSceneLight(hit.lightIndex);

    SampledSpectrum Lemit = SampledSpectrum(gl.color * gl.power);
    SampledSpectrum Le = SampledSpectrum(0.0f);
    float pdfLi = 0.0f;
    bool needsMIS = bounce > 0u && lastSamplePDF > EPS;

    if (hit.kind == HitKind::Point)
    {
        PointLight light = PointLight(Lemit, gl.position, gl.params.x);
        float3 normal = normalize(hitPoint - gl.position);
        Le = light.L(hitPoint, normal, float3(0), view);
        if (needsMIS)
            pdfLi = light.PDF_Li(lastLightCtx, rayDirection, true);
    }
    else if (hit.kind == HitKind::Spot)
    {
        SpotLight light = SpotLight(Lemit, gl.position, gl.direction,
            acos(gl.params.z), acos(gl.params.y), gl.params.x);
        float3 normal = normalize(hitPoint - gl.position);
        Le = light.L(hitPoint, normal, float3(0), view);
        if (needsMIS)
            pdfLi = light.PDF_Li(lastLightCtx, rayDirection, true);
    }
    else if (hit.kind == HitKind::Disk)
    {
        DiskLight light = DiskLight(Lemit, gl.position, gl.dpdu, gl.dpdv, gl.params.xy,
                                    GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.TwoSided)));
        float3 normal = normalize(cross(gl.dpdu, gl.dpdv));
        Le = light.L(hitPoint, normal, float3(0), view);
        if (needsMIS)
            pdfLi = light.PDF_Li(lastLightCtx, rayDirection, true);
    }
    else if (hit.kind == HitKind::Rect)
    {
        RectLight light =
            RectLight(Lemit, gl.position, gl.dpdu, gl.dpdv, GSLightHasFlag(gl, uint32_t(GSLightFlagsBits.TwoSided)));
        float3 normal = normalize(cross(gl.dpdu, gl.dpdv));
        Le = light.L(hitPoint, normal, float3(0), view);
        if (needsMIS)
            pdfLi = light.PDF_Li(lastLightCtx, rayDirection, true);
    }

    bool allowPrimary = globalParams.ptPrimaryLightVisibility != 0u;
    if ((bounce > 0 || allowPrimary) && any(Le > 0.0f))
    {
        float mis = 1.0f;
        if (needsMIS)
        {
            float pLightSelection = PathLightPMF(
                lastLightCtx, hit.lightIndex,
                (kCompileOptions & uint32_t(PTCompileOptionsBits.LightSamplerUniform)) != 0u);
            // Match the power heuristic on the NEE side for every proposal.
            mis = PowerHeuristic(1, lastSamplePDF, 1, pLightSelection * pdfLi);
        }
        float3 contrib = beta * Le * mis;
        bool direct = bounce == 0;
        AddRadianceByCategory(radiance, contrib, bounce, firstBounceCategory, AOVCategory::Specular, direct);
    }

    return true;
}

float3 EvaluateInfiniteMissRadiance(float3 wi, InfiniteLight env)
{
    float3 Le = env.Le(wi);
    for (uint lightIndex = 1u + ExcludedSunCount(); lightIndex < globalParams.lights.count; ++lightIndex)
    {
        GSLight gl = LoadSceneLight(lightIndex);
        if (GSLightType(gl) != kGSLightTypeDirectional)
            break;

        DistantLight light = DistantLight(SampledSpectrum(gl.color * gl.power), gl.direction, gl.params.x);
        Le += light.Le(wi);
    }
    return Le;
}

void AddInfiniteMiss(
    float3 view,
    float3 beta,
    uint bounce,
    AOVCategory firstBounceCategory,
    float lastSamplePDF,
    LightSampleContext lastLightCtx,
    inout PathRadiance radiance)
{
    float3 wi = -view;
    InfiniteLight env = MakeEnvironmentLight(LoadSceneLight(0u));
    float3 Le = env.Le(wi);
    bool primary = bounce == 0u;
    bool needsMIS = !primary && lastSamplePDF > EPS;

    if (any(Le > 0.0f))
    {
        float mis = 1.0f;
        if (needsMIS)
        {
            float pdf = PathLightPMF(
                lastLightCtx, 0u,
                (kCompileOptions & uint32_t(PTCompileOptionsBits.LightSamplerUniform)) != 0u) *
                env.PDF_Li(lastLightCtx, wi, true);
            mis = PowerHeuristic(1, lastSamplePDF, 1, pdf);
        }
        AddRadianceByCategory(radiance, beta * Le * mis, bounce, firstBounceCategory, AOVCategory::Specular, primary);
    }

    if (primary && globalParams.ptPrimaryLightVisibility == 0u)
        return;

    for (uint lightIndex = 1u + ExcludedSunCount(); lightIndex < globalParams.lights.count; ++lightIndex)
    {
        GSLight gl = LoadSceneLight(lightIndex);
        if (GSLightType(gl) != kGSLightTypeDirectional)
            break;

        DistantLight light = DistantLight(SampledSpectrum(gl.color * gl.power), gl.direction, gl.params.x);
        Le = light.Le(wi);
        if (!any(Le > 0.0f))
            continue;

        float mis = 1.0f;
        if (needsMIS)
        {
            float pdf = PathLightPMF(
                lastLightCtx, lightIndex,
                (kCompileOptions & uint32_t(PTCompileOptionsBits.LightSamplerUniform)) != 0u) *
                light.PDF_Li(lastLightCtx, wi, true);
            mis = PowerHeuristic(1, lastSamplePDF, 1, pdf);
        }
        AddRadianceByCategory(radiance, beta * Le * mis, bounce, firstBounceCategory, AOVCategory::Specular, primary);
    }
}

bool EvaluateLightIntersection(uint lightType, float3 ro, float3 rd, float rayTMin, float rayTMax, out float hitT, out float2 localPosition)
{
    hitT = 0.0f;
    localPosition = float2(0.0f);
    if (lightType == kGSLightTypePoint || lightType == kGSLightTypeSpot)
    {
        float a = dot(rd, rd);
        float b = dot(ro, rd);
        float c = dot(ro, ro) - 1.0f;
        float discriminant = b * b - a * c;
        if (a <= 1e-12f || discriminant < 0.0f)
            return false;

        float root = sqrt(discriminant);
        float t = (-b - root) / a;
        if (t < rayTMin || t > rayTMax)
        {
            t = (-b + root) / a;
            if (t < rayTMin || t > rayTMax)
                return false;
        }

        float3 p = ro + rd * t;
        hitT = t;
        localPosition = p.xy;
        return true;
    }

    if (abs(rd.z) < 1e-7f)
        return false;

    float t = -ro.z / rd.z;
    if (t < rayTMin || t > rayTMax)
        return false;

    float2 p = (ro + rd * t).xy;
    if (lightType == kGSLightTypeDisk)
    {
        if (dot(p, p) > 1.0f) return false;
    }
    else if (lightType == kGSLightTypeRect)
    {
        if (any(abs(p) > 1.0f)) return false;
    }
    else return false;

    hitT = t;
    localPosition = p;
    return true;
}

bool EvaluateOpacityAlphaTest<S : ISampler>(uint instance, uint primitive, float2 bary, inout S rng,
                                            bool cameraRay = false, uint2 pixel = uint2(0u), uint sampleIndex = 0u)
{
    if (IsLightInstance(instance)) return false;
    GSInstance inst = LoadSceneInstance(instance);
    GSMaterial material = LoadMaterial(inst.materialIndex);

    float opacity = material.baseColorFactor.a;
    if (material.baseColorTexture != ~0u)
    {
        float2 uv = GetHitUV(inst.resourceOffset, primitive, bary, inst);
        opacity *= MaterialSampleLevel(globalParams, material.baseColorTexture, material.baseColorUV, gTexSampler, uv, 0,
            cameraRay ? MaterialFeedbackChannel(globalParams, pixel, true) : 3).a;
    }
    if (opacity >= 1.0f) return false;
    if (opacity <= 0.0f) return true;
    if (cameraRay)
        return !BlueNoiseCovered(opacity, globalParams.blueNoiseIndex, pixel, sampleIndex, hash(uint2(instance, primitive)));
    return rng.sample() < 1.0f - opacity;
}

