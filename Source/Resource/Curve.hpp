#pragma once
#include <Math/Math.hpp>
#include "GeometryData.h"
#include "Metadata.hpp"
#include "Serialization.hpp"
using namespace Foundation;
using namespace Core;
using namespace Math;
#pragma pack(push, 1)
// Triangle BLAS vertex for DOTS.
struct FCurveDOTSVertex
{
    uint16_t position[4]; // quantized FP16 [xyz] padding [w]
};

#pragma pack(pop)
struct FSerializedCurve
{
    FUUID id{};
    FSerializedBounds bounds;
    FBlobRef vertices; // FCurveDOTSVertex
    FBlobRef indices;  // uint32_t, 12 indices (4 tris) per leaf
    FBlobRef leaves;   // FCurveLeaf
};
