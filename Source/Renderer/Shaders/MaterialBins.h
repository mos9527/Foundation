#pragma once
#include "../../Core/ShaderInterop.h"
#ifdef __cplusplus
#include <cstdint>
#endif

// GPUScene publishes one binding per GSMaterial. Only Rasterizer owns the programs.
FND_GPU_CONST uint32_t kRasterStandard = 0;
FND_GPU_CONST uint32_t kRasterUnlit = 1;
FND_GPU_CONST uint32_t kRasterProgramCount = 2;

FND_GPU_PUBLIC struct GSRasterMaterial
{
    FND_GPU_PUBLIC uint32_t programID;
    FND_GPU_PUBLIC uint32_t parameterIndex; // Dense within the program. Built-ins still read GSMaterial.
};

FND_GPU_CONST uint32_t kMaterialTileSize = 8;
FND_GPU_CONST uint32_t kMaterialDispatchWidth = 1024;
FND_GPU_CONST uint32_t kMaterialProgramView = 5;
FND_GPU_CONST uint32_t kMaterialWritesView = 6;

FND_GPU_PUBLIC struct MaterialTile
{
    FND_GPU_PUBLIC uint32_t xy; // Tile coordinates, low 16 bits first.
    FND_GPU_PUBLIC uint32_t lanesLo, lanesHi; // Bit y * 8 + x owns this pixel.
};
