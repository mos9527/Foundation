import ICommon;
import IFlags;
import IMath;
import IGPUScene;
import IBindless;
import IScreenSpace;
import ITransmission;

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
            FQVertex vertex = GSLoadPrimitive<FQVertex>(staticPages, dynamicPages, dynamic,
                mesh.vertices.offset + index * uint(sizeof(FQVertex)));
            uv += float2(vertex.uv) * weights[corner];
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

// Projected hits use the G-buffer mask. Offscreen hits use the originating pixel.
public bool SceneCandidateCovered(UBO globals, ByteAddressBuffer instances, ByteAddressBuffer materials,
                           ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages,
                           SamplerState materialSampler, uint instanceIndex, uint primitive,
                           float2 bary, float3 position, uint2 sourcePixel)
{
    if (instanceIndex >= globals.instances.count)
        return false;
    GSInstance instance = GSLoad<GSInstance>(instances, globals.instances.offset + instanceIndex);
    bool curve = GSInstanceType(instance) == 1u;
    GSMaterial material = GSLoad<GSMaterial>(materials, globals.materials.offset + instance.materialIndex);
    bool readTransmission = GSInstanceTransmits(instance)
        && (globals.dbgMaterialFlags & uint(MaterialFlagsBits.DbgDiffuseOnly)) == 0;
    float opacity = material.baseColorFactor.a;
    bool readAlpha = material.baseColorTexture != ~0u;
    if (opacity <= 0.0f) return false;
    if (opacity >= 1.0f && !readAlpha && !readTransmission) return true;
    bool readUV = readAlpha || (readTransmission && (material.transmissionTexture != ~0u || material.metallicRoughnessTexture != ~0u));
    float2 coverageOffset;
    float2 uv;
    if (curve)
        uv = SceneCurveUV(staticPages, dynamicPages, instance, primitive, bary, coverageOffset);
    else
        uv = SceneTriangleUV(staticPages, dynamicPages, instance, primitive, bary, readUV, coverageOffset);
    if (readAlpha)
        opacity *= gTextures2D[NonUniformResourceIndex(material.baseColorTexture)].SampleLevel(materialSampler, uv, 0).a;
    if (readTransmission)
        opacity = RasterCoverageOpacity(opacity, SampleMaterialTransmission(material, uv, materialSampler));
    if (opacity >= 1.0f)
        return true;
    float2 screenUV;
    float clipW;
    uint2 pixel = sourcePixel;
    if (ProjectScreenPosition(position, globals.view, globals.proj, screenUV, clipW))
    {
        pixel = uint2(screenUV * float2(globals.fbWidth, globals.fbHeight));
    }
    return RasterSurfaceCovered(globals, opacity, pixel, instanceIndex, coverageOffset);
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
    RayQuery<RAY_FLAG_NONE> query;
    // Geometry only: analytic-light AABBs (mask 0x02) must not become reflection surfaces.
    query.TraceRayInline(scene, RAY_FLAG_NONE, uint(GSRayMask::Geometry), ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            SceneCandidateCovered(globals, instances, materials, staticPages, dynamicPages,
                                  materialSampler, query.CandidateInstanceID(), query.CandidatePrimitiveIndex(),
                                  query.CandidateTriangleBarycentrics(),
                                  ray.Origin + ray.Direction * query.CandidateTriangleRayT(), sourcePixel))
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

public struct ScreenHit
{
    public uint2 pixel;
    public float2 uv;
    public float3 normal;
    public float pixelWorldSize;
    public float confidence;
};

public float PixelWorldSize(float clipW, UBO globals, uint2 extent)
{
    float focalPixels = 0.5f * max(abs(globals.proj[0][0]) * extent.x, abs(globals.proj[1][1]) * extent.y);
    return clipW / max(focalPixels, 1e-4f);
}

public bool ProjectVisibleSceneHit(SceneRayHit hit, float3 rayDirection, uint2 sourcePixel, UBO globals,
                                  Texture2D<uint> instanceID, Texture2D<float> depth, Texture2D<float4> normalMetallic,
                                  float relativeDepthTolerance, float screenFade, out ScreenHit screen)
{
    screen = {};
    uint2 extent = uint2(globals.fbWidth, globals.fbHeight);
    float clipW;
    if (!hit.valid || !ProjectScreenPosition(hit.position, globals.view, globals.proj, screen.uv, clipW))
        return false;
    screen.pixel = min(uint2(screen.uv * float2(extent)), extent - 1u);
    if (all(screen.pixel == sourcePixel) || instanceID.Load(int3(screen.pixel, 0)) != hit.instance)
        return false;
    float z = depth.Load(int3(screen.pixel, 0));
    if (z <= EPS)
        return false;
    screen.normal = unpackUnitOctahedralSnorm(normalMetallic.Load(int3(screen.pixel, 0)).xy * 2.0f - 1.0f);
    if (dot(screen.normal, -rayDirection) <= EPS)
        return false;

    float3 visible = ReconstructScreenPosition(screen.pixel, z, float2(extent), globals.inverseViewProj);
    float hitDepth = abs(mul(globals.view, float4(hit.position, 1.0f)).z);
    float visibleDepth = abs(mul(globals.view, float4(visible, 1.0f)).z);
    screen.pixelWorldSize = PixelWorldSize(clipW, globals, extent);
    float3 cameraToHit = -SurfaceToCamera(globals, hit.position);
    float tolerance = max(relativeDepthTolerance * hitDepth, 1e-4f) +
                      screen.pixelWorldSize / max(abs(dot(screen.normal, cameraToHit)), 0.1f);
    float error = abs(hitDepth - visibleDepth);
    if (error >= tolerance)
        return false;
    float2 edge = min(screen.uv, 1.0f - screen.uv);
    screen.confidence = screenFade > 0.0f ? saturate(min(edge.x, edge.y) / screenFade) : 1.0f;
    screen.confidence *= 1.0f - smoothstep(0.5f, 1.0f, error / tolerance);
    return true;
}
