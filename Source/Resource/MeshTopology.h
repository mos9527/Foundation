#pragma once
#ifdef __cplusplus
#include <cstdint>
#endif

// Two bits per LOD0 triangle, indexed by BLAS primitive ID.
enum class MeshShell : uint32_t
{
    Closed = 0,
    Inverted = 1,
    Open = 2,
    Ambiguous = 3
};
