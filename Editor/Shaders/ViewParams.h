#pragma once
#include "../../Source/Core/ShaderInterop.h"
#ifdef __cplusplus
#include <Renderer/Shaders/PostprocessSettings.h>
#include <cstddef>
namespace Editor
{
using Postprocess::UberSettings;
using Foundation::Math::float2;
using Foundation::Math::float4;
using Foundation::Math::uint2;
#else
import IPostprocess;
#endif

#define EDITOR_MOTION 3u
#define EDITOR_DIRECT 4u
#define EDITOR_VISIBILITY 5u
#define EDITOR_NO_TRACE 6u
#define EDITOR_PROBES 7u
#define EDITOR_NEE_COVERAGE 8u
#define EDITOR_NEE_LIGHT 9u
#define EDITOR_NEE_SHARE 10u
#define EDITOR_DENOISER 11u

struct DisplayPush
{
    float4 outline, grid;
    uint32_t selectionWordCount, diagnostic, displayTexture, encodeDebugSrgb;
    uint32_t colorSource; // 0 = raw AOVs, 1 = filtered AOVs, 2 = composed scene color.
    float bloomIntensity;
    UberSettings settings;
    float matcapBrightness;
    uint32_t packedExtent; // 16-bit width and height of the SSAA target or the NEE-AT diagnostic grid.
    uint64_t selectionAddress;
};

struct LightGizmoPush
{
    float2 iconRadius;
    float lineWidth;
    uint32_t atlas;
    float2 targetExtent;
};

struct ProbeBlockPush
{
    float4 halfX, halfY, halfZ;
    float2 extent;
};

struct ProbeGizmoPush
{
    float2 extent;
    float radius;
    float exposure;
};

struct FocusGuidePush
{
    float4 centerAndFocus FND_GPU_DEFAULT();
    float4 halfRight FND_GPU_DEFAULT();
    float4 halfUp FND_GPU_DEFAULT();
};

struct PickPush
{
    uint2 pixel;
    uint32_t volumeBounds;
    float placementDistance;
};
#ifdef __cplusplus
static_assert(offsetof(DisplayPush, settings) == 56 && offsetof(DisplayPush, matcapBrightness) == 112 &&
              offsetof(DisplayPush, selectionAddress) == 120 && sizeof(DisplayPush) == 128);
static_assert(sizeof(LightGizmoPush) == 24);
static_assert(sizeof(ProbeBlockPush) == 56);
static_assert(sizeof(ProbeGizmoPush) == 16);
static_assert(sizeof(FocusGuidePush) == 48);
static_assert(sizeof(PickPush) == 16);
} // namespace Editor
#endif
