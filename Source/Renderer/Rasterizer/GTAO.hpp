/**
 * @file
 * @brief Screen-space ambient occlusion parameters and pass setup.
 * ECSGTAO weights individual depth samples by distance and surface orientation.
 * Raster denoising can accumulate the half-resolution visibility before the
 * depth- and normal-aware upsample in lighting or the standalone pass.
 *
 * @note References:
 *  - Jimenez et al., Practical Real-Time Strategies for Accurate Indirect Occlusion, for the full horizon integral
 *    - https://www.activision.com/cdn/research/Practical_Real_Time_Strategies_for_Accurate_Indirect_Occlusion_NEW%20VERSION_COLOR.pdf
 *  - Specular occlusion in Filament and Unity CommonLighting
 *    - https://google.github.io/filament/Filament.md.html#lighting/occlusion/specularocclusion
 *    - https://github.com/Unity-Technologies/Graphics/blob/master/Packages/com.unity.render-pipelines.core/ShaderLibrary/CommonLighting.hlsl#L342-L380
 *  - Ghost of Tsushima, Real-Time Samurai Cinema, slide 67 on horizon occlusion
 *    - https://advances.realtimerendering.com/s2021/jpatry_advances2021/index.html#/67
 */

#include "../Rasterizer.hpp"

using namespace Foundation;
using namespace Foundation::Core;
using namespace Foundation::RenderCore;

struct GTAOConfig
{
    float radiusPixels{36.0f};
    float radiusWorld{2.0f};
    float intensity{2.0f};
    float bias{0.06f};
    uint32_t directionCount{2u};
    uint32_t stepCount{6u};
};
extern void GTAOFeatureCallback(RasterFeatureContext& ctx, void const* configPtr);

inline RasterFeature GTAOFeature(GTAOConfig const* config)
{
    return RasterFeature{
        .order = 0,
        .config = config,
        .injectionPoint = RasterInjectionPoint::BeforeLighting,
        .callback = GTAOFeatureCallback,
    };
}
