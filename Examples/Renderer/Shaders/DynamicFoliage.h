#pragma once
#ifdef __cplusplus
#include <stdint.h>
#endif

// One compound leaf has a stem, four pairs of leaflets and a terminal leaflet.
// Each has four ridged faces with a separate normal on each face.
static const uint32_t kLeafPairs = 4;
static const uint32_t kFoliageFaces = (2 * kLeafPairs + 2) * 4;
static const uint32_t kVerticesPerFace = 4;
static const uint32_t kIndicesPerFace = 6;

struct FoliagePush
{
    uint32_t meshOffset;
    uint32_t writeIndices;
    float time;
    float strength;
};
