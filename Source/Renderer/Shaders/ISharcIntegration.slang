#ifndef SHARC_UPDATE
#define SHARC_UPDATE 0
#endif
#ifndef SHARC_QUERY
#define SHARC_QUERY 0
#endif

#define SHARC_ENABLE_GLSL 0
#define SHARC_SEPARATE_EMISSIVE 1
#define SHARC_MATERIAL_DEMODULATION 1
#define SHARC_ENABLE_SH_ENCODING 0
#define SHARC_ENABLE_RESPONSIVE_LIGHTING 0
#define HASH_GRID_COMPACT 1

#include "ISharc.slang"

RWStructuredBuffer<uint> sharcHashEntries;
RWStructuredBuffer<SharcPackedData> sharcResolved;
#if !SHARC_QUERY
RWStructuredBuffer<SharcAccumulationData> sharcAccumulation;
#endif

// NVIDIA SHaRC integration and the RTXPT update pass. These buffers persist across realtime frames.
// https://github.com/NVIDIA-RTX/RTXGI/blob/main/Docs/SharcGuide.md
// https://github.com/NVIDIA-RTX/RTXPT/blob/main/Docs/Design.md#sharc-update
SharcParameters MakeSharcParameters()
{
    SharcParameters parameters;
    parameters.hashGridParameters.cameraPosition = globalParams.camPosition.xyz;
    parameters.hashGridParameters.logarithmBase = SHARC_GRID_LOGARITHM_BASE;
    parameters.hashGridParameters.sceneScale = globalParams.sharcSceneScale;
    parameters.hashGridParameters.levelBias = SHARC_GRID_LEVEL_BIAS;
    parameters.hashGridData.capacity = globalParams.sharcEntries;
    parameters.hashGridData.hashEntriesBuffer = sharcHashEntries;
    parameters.resolvedBuffer = sharcResolved;
#if !SHARC_QUERY
    parameters.accumulationBuffer = sharcAccumulation;
#endif
    parameters.radianceScale = globalParams.sharcRadianceScale;
    return parameters;
}

// Cache writers and readers (including the volume gather) must agree on this factor.
float3 SharcMaterialFactor(float3 base, float metallic, float3 specularF0, bool diffuseOnly)
{
    float3 diffuseAlbedo = base * (1.0f - metallic);
    float3 specularFAvg = specularF0 + (1.0f - specularF0) * (1.0f / 21.0f);
    return diffuseOnly
        ? max(diffuseAlbedo, float3(0.05f))
        : max(diffuseAlbedo, float3(0.05f)) +
          max(specularF0, float3(0.02f)) * dot(specularFAvg, float3(0.2126f, 0.7152f, 0.0722f));
}
