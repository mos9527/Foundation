import IGPUMesh;
import ICommon;
#include "DynamicFoliage.h"

ByteAddressBuffer dynamicPrimitives;
[[vk::push_constant]] FoliagePush pc;

[shader("compute")]
[numthreads(64, 1, 1)]
void main(uint face : SV_DispatchThreadID)
{
    if (face >= kFoliageFaces)
        return;
    uint part = face / 4;
    uint side = face % 4;
    float wave = pc.strength * sin(5.1 * pc.time);
    float3 stem = normalize(float3(0.09 + 0.23 * wave, 1, -0.18 + 0.12 * wave));
    float3 root = 0;
    float3 axis = stem;
    float length = 0.48;
    float width = 0.008;
    float thickness = width;
    float twist = 0;
    if (part != 0)
    {
        bool terminal = part == 2 * kLeafPairs + 1;
        float station = terminal ? 1.0 : (1.0 + (part - 1) / 2) / (kLeafPairs + 1.0);
        float outward = (part & 1) ? 1.0 : -1.0;
        float flutter = pc.strength * sin(9.0 * pc.time + part * 1.73);
        root = stem * (length * station);
        axis = normalize(stem * (terminal ? 1.0 : 0.55) +
                         float3(terminal ? 0.0 : outward, 0, 0.22 * flutter - 0.18));
        length = 0.24 - 0.07 * station;
        width = length * 0.31;
        thickness = width * 0.22;
        twist = outward * (0.35 + 0.57 * flutter);
    }
    float3 across = normalize(cross(float3(0, 0, 1), axis));
    across = across * cos(twist) + cross(axis, across) * sin(twist);
    float3 ridge = cross(axis, across);
    float3 rim[4] = {width * across, thickness * ridge, -width * across, -thickness * ridge};
    float3 left = rim[side], right = rim[(side + 1) % 4];
    float3 shoulder = root + axis * (0.43 * length);
    float3 normal = normalize(cross(right - left, axis));
    float3 tangent = normalize(left - right);

    let mesh = GSGPUMeshOpen(dynamicPrimitives, pc.meshOffset);
    uint v = face * kVerticesPerFace;
    GSGPUMeshWrite(mesh.vertices, v,     PackDynamicVertex(root,                 normal, tangent, -1.0, float2(0.5, 0.0)));
    GSGPUMeshWrite(mesh.vertices, v + 1, PackDynamicVertex(shoulder + right,     normal, tangent, -1.0, float2(0.0, 0.43)));
    GSGPUMeshWrite(mesh.vertices, v + 2, PackDynamicVertex(shoulder + left,      normal, tangent, -1.0, float2(1.0, 0.43)));
    GSGPUMeshWrite(mesh.vertices, v + 3, PackDynamicVertex(root + axis * length, normal, tangent, -1.0, float2(0.5, 1.0)));
    if (pc.writeIndices != 0)
    {
        uint first = face * kIndicesPerFace;
        uint indices[6] = {v, v + 1, v + 2, v + 2, v + 1, v + 3};
        for (uint i = 0; i < kIndicesPerFace; ++i)
            GSGPUMeshWrite(mesh.indices, first + i, indices[i]);
    }
}
