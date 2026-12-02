#pragma once
#include <Math/Math.hpp>
using namespace Foundation::Math;
// Light Flags
inline constexpr uint32_t kGSLightTypeMask = 0xFFu;
inline constexpr uint32_t kGSLightTypeEnvironment = 0u;
inline constexpr uint32_t kGSLightTypeDirectional = 1u;
inline constexpr uint32_t kGSLightTypePoint = 2u;
inline constexpr uint32_t kGSLightTypeSpot = 3u;
inline constexpr uint32_t kGSLightTypeDisk = 4u;
inline constexpr uint32_t kGSLightTypeRect = 5u;

#pragma pack(push, 1)
// XXX: Uber. Super, even. Surely this works for all our needs...
struct GSMaterial
{
    uint32_t baseColorTexture = UINT32_MAX;
    uint32_t emissiveTexture = UINT32_MAX;
    uint32_t metallicRoughnessTexture = UINT32_MAX;
    uint32_t normalTexture = UINT32_MAX;
    float normalScale = 1.0f;
    uint32_t transmissionTexture = UINT32_MAX;
    uint32_t specularTexture = UINT32_MAX;
    uint32_t specularColorTexture = UINT32_MAX;
    uint32_t anisotropyTexture = UINT32_MAX;
    uint32_t sheenColorTexture = UINT32_MAX;
    uint32_t sheenRoughnessTexture = UINT32_MAX;
    uint32_t clearcoatTexture = UINT32_MAX;
    uint32_t clearcoatRoughnessTexture = UINT32_MAX;
    float4 baseColorFactor;
    float3 emissiveFactor;
    float metallicFactor;
    float roughnessFactor;
    float transmissionFactor;
    float ior;
    float specularFactor;
    float3 specularColorFactor;
    float anisotropyStrength;
    float anisotropyRotation;
    float3 sheenColorFactor;
    float sheenRoughnessFactor;
    float clearcoatFactor;
    float clearcoatRoughnessFactor;
    float subsurfaceFactor;
    float subsurfaceScale = 0.05f;
    float3 subsurfaceColor{1.0f};
    float3 subsurfaceRadius{1.0f, 0.2f, 0.1f};
    uint32_t shaderBlockID;
    float hairBetaM = 0.25f;
    float hairBetaN = 0.5f;
    float hairAlpha = 2.0f; // Cuticle tilt in degrees.
};
struct GSLight
{
    uint32_t flags; // type in low byte; see GSLightFlagsBits
    float3 color; // Normalized RGB color
    float power; // Radiant power (type-dependent unit)
    float3 position;
    float3 direction;
    // Directional: x=angularDiameter. Point: x=radius. Spot: x=radius, y=innerCos, z=outerCos. w is unused.
    // Disk: xy=radius. Environment: x=azimuthOffset, y=averageRadiance, 0 when solid color
    float4 params;
    float3 dpdu; // tangent u-axis (Rect: half-extent u)
    float3 dpdv; // tangent v-axis (Rect: half-extent v)
};
#pragma pack(pop)
