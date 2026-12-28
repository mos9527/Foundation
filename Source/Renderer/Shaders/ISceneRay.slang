import IMaterialTexture;
import ICommon;
import IFlags;
import IMath;
import IGPUScene;
import IGPUMesh;
import IBindless;
import IScreenSpace;
import ITransmission;
import IRasterMaterial;

public struct SceneRayHit
{
    public bool valid;
    public uint instance;
    public uint primitive;
    public float2 barycentrics;
    public float distance;
    public float3 position;
};

float2 SceneTriangleUV(ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages,
                       GSInstance instance, uint primitive, float2 bary, bool readUV, out float2 coverageOffset)
{
    bool dynamic = GSInstanceIsDynamic(instance);
    GSMesh mesh = GSLoadPrimitive<GSMesh>(staticPages, dynamicPages, dynamic, instance.resourceOffset);
    float2 uv = float2(0.0f);
    coverageOffset = 0.0f;
    float3 weights = float3(1.0f - bary.x - bary.y, bary);
    for (uint corner = 0u; corner < 3u; ++corner)
    {
        uint index = GSLoadPrimitive<uint>(staticPages, dynamicPages, dynamic,
            mesh.indices.offset + (primitive * 3u + corner) * 4u);
        coverageOffset += CoverageVertexOffset(index) * weights[corner];
        if (readUV)
        {
            if (dynamic)
                uv += GSLoadMeshUV(dynamicPages, true, mesh.vertices.offset, index) * weights[corner];
            else
                uv += GSLoadMeshUV(staticPages, false, mesh.vertices.offset, index) * weights[corner];
        }
    }
    return uv;
}

float2 SceneCurveUV(ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages,
                    GSInstance inst, uint primitive, float2 bary, out float2 coverageOffset)
{
    bool dynamic = GSInstanceIsDynamic(inst);
    let curve = GSLoadPrimitive<GSCurveSet>(staticPages, dynamicPages, dynamic, inst.resourceOffset);
    let leaf = GSLoadPrimitive<FCurveLeaf>(staticPages, dynamicPages, dynamic,
        curve.leaves.offset + (primitive / 4u) * sizeof(FCurveLeaf));
    float2 uv = 0;
    coverageOffset = 0.0f;
    float3 weights = float3(1 - bary.x - bary.y, bary);
    for (uint i = 0; i < 3; ++i)
    {
        uint vertex = GSLoadPrimitive<uint>(staticPages, dynamicPages, dynamic,
            curve.indices.offset + (3 * primitive + i) * 4u);
        coverageOffset += CoverageVertexOffset(vertex) * weights[i];
        let point = GSLoadPrimitive<FCurveDOTSVertex>(staticPages, dynamicPages, dynamic,
            curve.vertices.offset + vertex * sizeof(FCurveDOTSVertex)).position;
        float3 axis = leaf.p1 - leaf.p0;
        float u = saturate(dot(point - leaf.p0, axis) / max(dot(axis, axis), 1e-12f));
        uv += weights[i] * float2(lerp(leaf.u0, leaf.u1, u), (vertex & 2u) == 0u ? 1.0f : 0.0f);
    }
    return uv;
}

float CandidateOcclusion(UBO globals, ByteAddressBuffer instances, ByteAddressBuffer materials,
                         ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages,
                         SamplerState materialSampler, uint instanceIndex, uint primitive,
                         float2 bary, float3 position, uint2 sourcePixel, bool shadow, bool cutoutOnly = false)
{
    if (instanceIndex >= globals.instances.count)
        return 0;
    GSInstance instance = GSLoad<GSInstance>(instances, globals.instances.offset + instanceIndex);
    if (cutoutOnly && instance.rasterQueue != RasterQueue::Opaque) return 0;
    bool curve = GSInstanceType(instance) == kGSInstanceTypeCurve;
    GSMaterial material = GSLoad<GSMaterial>(materials, globals.materials.offset + instance.materialIndex);
    if (instance.rasterQueue == RasterQueue::Transparency && material.alphaMode == GSAlphaMode::Additive)
        return 0;
    bool readTransmission = !cutoutOnly && GSInstanceTransmits(instance)
        && (globals.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0;
    float opacity = material.baseColorFactor.a;
    bool readAlpha = material.baseColorTexture != ~0u;
    bool continuous = shadow && instance.rasterQueue != RasterQueue::Opaque;
    if (!readAlpha)
    {
        opacity = RasterAlpha(material, opacity);
        if (opacity <= 0) return 0;
        if (!readTransmission && (continuous || opacity >= 1)) return saturate(opacity);
    }
    bool readUV = readAlpha || (readTransmission && (material.transmissionTexture != ~0u || material.metallicRoughnessTexture != ~0u));
    float2 coverageOffset = 0;
    float2 uv = 0;
    if (curve)
        uv = SceneCurveUV(staticPages, dynamicPages, instance, primitive, bary, coverageOffset);
    else
        uv = SceneTriangleUV(staticPages, dynamicPages, instance, primitive, bary, readUV, coverageOffset);
    if (readAlpha)
    {
        float a = MaterialSampleLevel(globals, material.baseColorTexture, material.baseColorUV, materialSampler, uv, 0).a;
        opacity = RasterAlpha(material, opacity * a);
    }
    if (readTransmission)
        opacity = RasterCoverageOpacity(opacity, SampleMaterialTransmission(globals, material, uv, materialSampler));
    if (continuous || opacity >= 1.0f) return saturate(opacity);
    // Only stochastic visibility needs to match the projected G-buffer sample.
    float2 screenUV;
    float clipW;
    uint2 pixel = sourcePixel;
    if (ProjectScreenPosition(position, globals.view, globals.proj, screenUV, clipW))
    {
        pixel = uint2(screenUV * float2(globals.fbWidth, globals.fbHeight));
    }
    return RasterSurfaceCovered(globals, opacity, pixel, instanceIndex, coverageOffset) ? 1 : 0;
}

public float RasterShadowVisibility(RaytracingAccelerationStructure scene, UBO globals,
                                    ByteAddressBuffer instances, ByteAddressBuffer materials,
                                    ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages, SamplerState sampler,
                                    uint2 pixel, RayDesc ray, bool cutoutOnly = false)
{
    float visibility = 1;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, uint(GSRayMask::Geometry), ray);
    while (q.Proceed())
    {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        visibility *= 1 - CandidateOcclusion(globals, instances, materials, staticPages, dynamicPages,
            sampler, q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(),
            ray.Origin + ray.Direction * q.CandidateTriangleRayT(), pixel, true, cutoutOnly);
        if (visibility <= 1e-4f) q.CommitNonOpaqueTriangleHit();
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0 : visibility;
}

public bool MakeRasterShadowRay(UBO globals, float3 p, float3 n, float3 wi, float distance, out RayDesc ray)
{
    float3 facing = dot(n, wi) >= 0 ? n : -n;
    ray.Origin = OffsetRay(p + facing * globals.rasterRTShadowBias, facing);
    ray.Direction = wi;
    ray.TMin = EPS_TMin;
    ray.TMax = distance;
    if (distance < INF)
    {
        // Aim from the biased origin to the actual emitter sample.
        float3 toEmitter = (p - ray.Origin) + distance * wi;
        float lengthToEmitter = length(toEmitter);
        if (lengthToEmitter <= 2 * EPS_TMin)
            return false;
        ray.Direction = toEmitter / lengthToEmitter;
        ray.TMax = lengthToEmitter - EPS_TMin;
    }
    return true;
}

public float RasterShadowVisibility(RaytracingAccelerationStructure scene, UBO globals,
                                    ByteAddressBuffer instances, ByteAddressBuffer materials,
                                    ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages, SamplerState sampler,
                                    uint2 pixel, float3 p, float3 n, float3 wi, float distance)
{
    RayDesc ray;
    if (!MakeRasterShadowRay(globals, p, n, wi, distance, ray)) return 1;
    return RasterShadowVisibility(scene, globals, instances, materials, staticPages, dynamicPages, sampler, pixel, ray);
}

public SceneRayHit TraceSceneClosest(RaytracingAccelerationStructure scene, RayDesc ray, UBO globals,
                                    ByteAddressBuffer instances, ByteAddressBuffer materials,
                                    ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages,
                                    SamplerState materialSampler, uint2 sourcePixel)
{
    SceneRayHit hit;
    hit.valid = false;
    hit.instance = ~0u;
    hit.primitive = ~0u;
    hit.barycentrics = float2(0.0f);
    hit.distance = ray.TMax;
    hit.position = float3(0.0f);
    RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES> query;
    // Geometry only: analytic-light AABBs (mask 0x02) must not become reflection surfaces.
    query.TraceRayInline(scene, RAY_FLAG_NONE, uint(GSRayMask::Geometry), ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            CandidateOcclusion(globals, instances, materials, staticPages, dynamicPages,
                                  materialSampler, query.CandidateInstanceID(), query.CandidatePrimitiveIndex(),
                                  query.CandidateTriangleBarycentrics(),
                                  ray.Origin + ray.Direction * query.CandidateTriangleRayT(), sourcePixel, false) > 0)
            query.CommitNonOpaqueTriangleHit();
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hit.valid = true;
        hit.instance = query.CommittedInstanceID();
        hit.primitive = query.CommittedPrimitiveIndex();
        hit.barycentrics = query.CommittedTriangleBarycentrics();
        hit.distance = query.CommittedRayT();
        hit.position = ray.Origin + ray.Direction * hit.distance;
    }
    return hit;
}
