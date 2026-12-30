#pragma once

#ifdef __cplusplus
inline constexpr float kPTDenoisingRange = 500000.0f;
inline constexpr float kPTGlassMaterialID = 1.0f;
#include <Core/Enums.hpp>
#define SHARED_ENUM_BEGIN(T, INT_T) \
enum class T : INT_T; \
inline constexpr INT_T to_integer(T e) { return static_cast<INT_T>(e); } \
enum class T : INT_T {
#define SHARED_ENUM_END() };
#define SHARED_BITMASK_ENUM_BEGIN(T, INT_T) BITMASK_ENUM_BEGIN(T, INT_T)
#define SHARED_BITMASK_ENUM_END() BITMASK_ENUM_END()
#else
public static const float kPTDenoisingRange = 500000.0f;
public static const float kPTGlassMaterialID = 1.0f;
#define SHARED_ENUM_BEGIN(T, INT_T) public enum class T : INT_T {
#define SHARED_ENUM_END() };
#define SHARED_BITMASK_ENUM_BEGIN(T, INT_T) public enum class T##Bits : INT_T {
#define SHARED_BITMASK_ENUM_END() };
#endif

SHARED_ENUM_BEGIN(GSRayMask, uint32_t)
    Mesh = 0x01,
    Light = 0x02,
    Curve = 0x04,
    Volume = 0x08,
    Geometry = 0x05,
    SurfacesAndLights = 0x07
SHARED_ENUM_END()

SHARED_ENUM_BEGIN(PTSampler, uint32_t)
    PCG = 0u,
    Sobol = 1u
SHARED_ENUM_END()

SHARED_ENUM_BEGIN(LightSampler, uint32_t)
    BVH = 0u,
    Uniform = 1u
SHARED_ENUM_END()

SHARED_ENUM_BEGIN(PTLightingSampling, uint32_t)
    Full,
    Checkerboard,
    CheckerboardHalfHeight,
    Quarter
SHARED_ENUM_END()

#ifdef __cplusplus
#define PT_SHARED_FN inline constexpr
#else
#define PT_SHARED_FN public
#endif
PT_SHARED_FN bool PTUsesCheckerboard(PTLightingSampling mode)
{
    return mode == PTLightingSampling::Checkerboard || mode == PTLightingSampling::CheckerboardHalfHeight;
}
PT_SHARED_FN uint32_t PTLightingStepX(PTLightingSampling mode)
{
    return mode == PTLightingSampling::Quarter ? 2u : 1u;
}
PT_SHARED_FN uint32_t PTLightingStepY(PTLightingSampling mode)
{
    return mode == PTLightingSampling::Quarter || mode == PTLightingSampling::CheckerboardHalfHeight ? 2u : 1u;
}
#undef PT_SHARED_FN

SHARED_ENUM_BEGIN(CameraProjection, uint32_t)
    Perspective = 0u,
    Panoramic = 1u,
    Panini = 2u,
    Fisheye = 3u,
    Orthographic = 4u,
    FisheyeEquisolid = 5u
SHARED_ENUM_END()

#ifdef __cplusplus
inline constexpr
#else
public
#endif
bool IsMatrixProjection(uint32_t projection)
{
    return projection == uint32_t(CameraProjection::Perspective) ||
           projection == uint32_t(CameraProjection::Orthographic);
}

SHARED_BITMASK_ENUM_BEGIN(ViewFlags, uint32_t)
    Overdraw = 1u << 0,
    Meshlet = 1u << 1,
    BaseColor = 1u << 2,
    Normal = 1u << 3,
    Position = 1u << 5,
    TextureLOD = 1u << 7,
    AOVDiffuse = 1u << 8,
    AOVSpecular = 1u << 9,
    AOVSampleCount = 1u << 10,
    SHARCGrid = 1u << 11,
    SHARCOccupancy = 1u << 12,
    SHARCRadiance = 1u << 13,
    LightTiles = 1u << 14,
    EnableRasterRTShadows = 1u << 16,
    EnableRasterAmbientOcclusion = 1u << 17,
    EnableRasterRTScreenReflections = 1u << 18,
    EnableRasterRTScreenIndirect = 1u << 19,
    ForceRasterHardShadows = 1u << 20,
    RasterLightmap = 1u << 21,
    LightmapIndirectOnly = 1u << 22,
    LightmapUnlit = 1u << 23,
    ForceTextureLOD0 = 1u << 24,
    LightmapLightingOnly = 1u << 25,
    RasterSunOnlyShadows = 1u << 26,
    VisibilityBuffer = 1u << 27
SHARED_BITMASK_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(MaterialFlags, uint32_t)
    DbgWhiteBaseColor = 1u << 0,
    DbgDiffuseOnly = 1u << 1
SHARED_BITMASK_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(CullFlags, uint32_t)
    Frustum = 1u << 0,
    Occlusion = 1u << 1,
    Backface = 1u << 2,
    StageEarly = 1u << 16,
    StageLate = 1u << 17
SHARED_BITMASK_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(RasterDirectOptions, uint32_t)
    SampleMask = 7u,
    Uniform = 1u << 3,
    NEEAT = 1u << 4,
    STBN = 1u << 5,
    ResampleNEE = 1u << 6,
    HardShadows = 1u << 7
SHARED_BITMASK_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(PTCompileOptions, uint32_t)
    NEEAT = 1u << 0,
    SamplerSobol = 1u << 1,
    SamplerPCG = 1u << 2,
    ForceTextureLOD0 = 1u << 3,
    LightSamplerUniform = 1u << 4,
    EnergyCompensation = 1u << 5,
    DenoiserGuides = 1u << 6,
    TemporalReconstruction = 1u << 7,
    ResampleNEE = 1u << 8,
    NoSubsurface = 1u << 9,
    NoCurves = 1u << 10
SHARED_BITMASK_ENUM_END()

// The upper bits of the trace specialization constant carry PTLightingSampling.
#ifdef __cplusplus
inline constexpr uint32_t kPTLightingSamplingShift = 11;
#else
public static const uint32_t kPTLightingSamplingShift = 11;
#endif

SHARED_ENUM_BEGIN(GSInstanceMotionState, uint32_t)
    Untracked = 0u,
    NewInstance = 1u,
    Stationary = 2u,
    Moving = 3u
SHARED_ENUM_END()

SHARED_ENUM_BEGIN(GSGeometryHistoryState, uint32_t)
    Invalid = 0u,
    Unchanged = 1u,
    Captured = 2u
SHARED_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(GSInstanceFlags, uint32_t)
    Dynamic = 0x100u,
    Transmissive = 0x200u,
    Opaque = 0x800u,
    LightmapReceiver = 0x1000u,
    Alpha = 0x2000u,
    DoubleSided = 0x4000u,
    CullFront = 0x8000u
SHARED_BITMASK_ENUM_END()

SHARED_BITMASK_ENUM_BEGIN(GSLightFlags, uint32_t)
    TwoSided = 0x100u,
    UseShadow = 0x200u,
    EnvironmentMap = 0x400u,
    BakedDiffuse = 0x800u,
    // Transient metadata in the filtered GI light table only.
    FixedProbeLight = 0x1000u,
    EnvironmentSun = 0x2000u
SHARED_BITMASK_ENUM_END()

#undef SHARED_BITMASK_ENUM_BEGIN
#undef SHARED_BITMASK_ENUM_END
#undef SHARED_ENUM_BEGIN
#undef SHARED_ENUM_END
