#pragma once
#include "../Core/ShaderInterop.h"
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <cstddef>
#include <cstdint>
using Foundation::Math::float2;
using Foundation::Math::float3;
using Foundation::Math::float4;
#pragma pack(push, 1)
#endif

FND_GPU_CONST uint32_t kGSLightTypeMask = 0xFFu;
FND_GPU_CONST uint32_t kGSLightTypeEnvironment = 0u;
FND_GPU_CONST uint32_t kGSLightTypeDirectional = 1u;
FND_GPU_CONST uint32_t kGSLightTypePoint = 2u;
FND_GPU_CONST uint32_t kGSLightTypeSpot = 3u;
FND_GPU_CONST uint32_t kGSLightTypeDisk = 4u;
FND_GPU_CONST uint32_t kGSLightTypeRect = 5u;

FND_GPU_CONST uint32_t kMaterialShaderBlockPrincipled = 0u;
FND_GPU_CONST uint32_t kMaterialShaderBlockHair = 1u;
FND_GPU_CONST uint32_t kMaterialShaderBlockCount = 2u;

// KHR_texture_transform: offset + R(rotation in radians) * (scale * uv).
FND_GPU_PUBLIC struct GSUVTransform
{
    FND_GPU_PUBLIC float2 offset FND_GPU_DEFAULT(0);
    FND_GPU_PUBLIC float2 scale FND_GPU_DEFAULT(1);
    FND_GPU_PUBLIC float rotation FND_GPU_DEFAULT(0.0f);
#ifdef __cplusplus
    bool operator==(GSUVTransform const&) const = default;
#endif
};

// Mesh face culling for rasterization and path tracing.
FND_GPU_PUBLIC enum class GSCullMode : uint32_t
{
    Back = 0,
    None = 1,
    Front = 2
};

FND_GPU_PUBLIC enum class GSAlphaMode : uint32_t
{
    Stochastic = 0,
    Blended = 1,
    Additive = 2,
    Discard = 3
};

FND_GPU_PUBLIC struct GSMaterial
{
    FND_GPU_PUBLIC uint32_t baseColorTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t emissiveTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t metallicRoughnessTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t normalTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC float normalScale FND_GPU_DEFAULT(1.0f);
    FND_GPU_PUBLIC uint32_t transmissionTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t specularTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t specularColorTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t anisotropyTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t sheenColorTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t sheenRoughnessTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t clearcoatTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC uint32_t clearcoatRoughnessTexture FND_GPU_DEFAULT(UINT32_MAX);
    FND_GPU_PUBLIC float4 baseColorFactor;
    FND_GPU_PUBLIC float3 emissiveFactor;
    FND_GPU_PUBLIC float metallicFactor;
    FND_GPU_PUBLIC float roughnessFactor;
    FND_GPU_PUBLIC float transmissionFactor;
    FND_GPU_PUBLIC float ior;
    FND_GPU_PUBLIC float specularFactor;
    FND_GPU_PUBLIC float3 specularColorFactor;
    FND_GPU_PUBLIC float anisotropyStrength;
    FND_GPU_PUBLIC float anisotropyRotation;
    FND_GPU_PUBLIC float3 sheenColorFactor;
    FND_GPU_PUBLIC float sheenRoughnessFactor;
    FND_GPU_PUBLIC float clearcoatFactor;
    FND_GPU_PUBLIC float clearcoatRoughnessFactor;
    FND_GPU_PUBLIC float subsurfaceFactor;
    FND_GPU_PUBLIC float subsurfaceScale FND_GPU_DEFAULT(0.05f);
    FND_GPU_PUBLIC float3 subsurfaceColor FND_GPU_DEFAULT(1.0f);
    FND_GPU_PUBLIC float3 subsurfaceRadius FND_GPU_DEFAULT(float3(1.0f, 0.2f, 0.1f));
    FND_GPU_PUBLIC uint32_t shaderBlockID;
    FND_GPU_PUBLIC float hairBetaM FND_GPU_DEFAULT(0.25f);
    FND_GPU_PUBLIC float hairBetaN FND_GPU_DEFAULT(0.5f);
    FND_GPU_PUBLIC float hairAlpha FND_GPU_DEFAULT(2.0f); // Cuticle tilt in degrees.
    FND_GPU_PUBLIC GSUVTransform baseColorUV;
    FND_GPU_PUBLIC GSUVTransform emissiveUV;
    FND_GPU_PUBLIC GSUVTransform metallicRoughnessUV;
    FND_GPU_PUBLIC GSUVTransform normalUV;
    FND_GPU_PUBLIC GSUVTransform transmissionUV;
    FND_GPU_PUBLIC GSUVTransform specularUV;
    FND_GPU_PUBLIC GSUVTransform specularColorUV;
    FND_GPU_PUBLIC GSUVTransform anisotropyUV;
    FND_GPU_PUBLIC GSUVTransform sheenColorUV;
    FND_GPU_PUBLIC GSUVTransform sheenRoughnessUV;
    FND_GPU_PUBLIC GSUVTransform clearcoatUV;
    FND_GPU_PUBLIC GSUVTransform clearcoatRoughnessUV;
    FND_GPU_PUBLIC GSCullMode cullMode FND_GPU_DEFAULT(GSCullMode::Back);
    FND_GPU_PUBLIC GSAlphaMode alphaMode FND_GPU_DEFAULT(GSAlphaMode::Stochastic);
    FND_GPU_PUBLIC float alphaCutoff FND_GPU_DEFAULT(0.5f);
    FND_GPU_PUBLIC uint32_t unlit FND_GPU_DEFAULT(0u);
#ifdef __cplusplus
    bool HasAlpha(bool opaqueTexture) const
    {
        return baseColorFactor.w < 1.f || (baseColorTexture != UINT32_MAX && !opaqueTexture);
    }
    bool CanTransmit() const
    {
        return transmissionFactor > 0.f && (metallicFactor < 1.f || metallicRoughnessTexture != UINT32_MAX);
    }
    bool CanScatterSubsurface() const
    {
        // The hair block replaces the principled closure. Profile validity can depend on sampled textures.
        return shaderBlockID != kMaterialShaderBlockHair && subsurfaceFactor > 0.f;
    }
#endif
};

FND_GPU_PUBLIC struct GSLight
{
    FND_GPU_PUBLIC uint32_t flags; // Type in low byte; see GSLightFlagsBits.
    FND_GPU_PUBLIC float3 color; // Normalized RGB color.
    FND_GPU_PUBLIC float power; // Radiant power (type-dependent unit).
    FND_GPU_PUBLIC float3 position;
    FND_GPU_PUBLIC float3 direction;
    // Directional: x=angularDiameter. Point: x=radius. Spot: x=radius, y=innerCos, z=outerCos.
    // Disk: xy=radius. Environment: x=azimuthOffset, y=averageRadiance (0 for solid color).
    FND_GPU_PUBLIC float4 params;
    FND_GPU_PUBLIC float3 dpdu; // Rect: half-extent along u.
    FND_GPU_PUBLIC float3 dpdv; // Rect: half-extent along v.
};
#ifdef __cplusplus
#pragma pack(pop)
static_assert(sizeof(GSUVTransform) == 20);
static_assert(sizeof(GSMaterial) == 448);
inline constexpr size_t kMaterialBakeBytes = offsetof(GSMaterial, alphaMode); // Raster routing does not affect GI.
static_assert(sizeof(GSLight) == 84);
#endif
