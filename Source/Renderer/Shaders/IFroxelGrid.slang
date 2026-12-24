#include "Froxel.h"
import ICommon;
import IFlags;

bool FroxelOrtho()
{
    return globalParams.cameraProjection == uint(CameraProjection::Orthographic);
}

float FroxelEdge(FroxelGrid grid, float edge)
{
    if (FroxelOrtho()) return globalParams.zNear + lerp(grid.startDistance, grid.range, edge / grid.slices);
    if (edge >= grid.slices) return grid.range;
    return grid.startDistance + (exp2(edge / grid.depthScale) - 1) / grid.depthFactor;
}

float FroxelLayer(FroxelGrid grid, float z)
{
    if (FroxelOrtho())
        return saturate((z - globalParams.zNear - grid.startDistance) / (grid.range - grid.startDistance)) * grid.slices;
    float d = clamp(z, grid.startDistance, grid.range) - grid.startDistance;
    return z >= grid.range ? grid.slices : grid.depthScale * log2(1 + d * grid.depthFactor);
}

float FroxelViewDepth(float depth)
{
    float4x4 p = globalParams.proj;
    return depth == 0 ? 1e30f : (p[2][3] - depth * p[3][3]) / (p[2][2] - depth * p[3][2]);
}

float2 FroxelUV(float2 pixel)
{
    return pixel / float2(globalParams.fbWidth, globalParams.fbHeight) -
           globalParams.rasterJitterNDC * float2(.5f, -.5f);
}

// origin + axis * z parameterizes the ray by positive axial distance, not arc length.
struct FroxelRay { float3 origin, axis; };

FroxelRay GridRay(float2 uv)
{
    float2 ndc = uv * float2(2,-2) + float2(-1,1) + globalParams.rasterJitterNDC;
    // Reconstruct the direction in view space to avoid subtracting nearby
    // world positions at a tiny near distance in a large scene.
    float4x4 proj = globalParams.proj;
    float2 offset = FroxelOrtho() ? -float2(proj[0][3], proj[1][3]) : float2(proj[0][2], proj[1][2]);
    float2 xy = (ndc + offset) / float2(proj[0][0], proj[1][1]);
    FroxelRay ray;
    ray.origin = mul(globalParams.inverseView, float4(FroxelOrtho() ? xy : float2(0), 0, 1)).xyz;
    ray.axis = mul(globalParams.inverseView, float4(FroxelOrtho() ? float2(0) : xy, -1, 0)).xyz;
    return ray;
}

float4 AppendFog(float4 prefix, float4 cell, float ds)
{
    float tau = cell.a * ds;
    float tr = exp(-tau);
    float weight = tau < 1e-3f ? ds * (1 - .5f * tau) : (1 - tr) / cell.a;
    return float4(prefix.rgb + prefix.a * weight * cell.rgb, prefix.a * tr);
}

float4 FroxelSlab(uint3 id, uint3 extent)
{
    // Unit source function in two disjoint, homogeneous slabs.
    float density = (id.z >= extent.z/4 && id.z < extent.z/2) || id.z >= 3*extent.z/4 ? .25f : 0.f;
    return float4(.25f,.5f,1,1) * density;
}
