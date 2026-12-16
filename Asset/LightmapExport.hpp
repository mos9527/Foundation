#pragma once
#include "Lightmap.hpp"

namespace Asset
{
    enum class LightmapFile
    {
        UnlitGLB,
        UnlitPNG,
        UnlitEXR,
        Irradiance,
        Direction,
        Native
    };

    // SDR transfer shared by the inspector, PNG and embedded GLB texture. Gain is exp2(EV).
    void LightmapRGBA(float4 pixel, float gain, uint8_t* rgba);
    bool ExportLightmapFile(const char* path, LightmapFile format, FImportedScene const& scene, FLightmap const& map,
                            uint32_t size, float ev, String& error);
    bool ExportLightmapSet(const char* directory, FImportedScene const& scene, FLightmap const& map, uint32_t unlitSize,
                           float ev, String& error);
} // namespace Asset
