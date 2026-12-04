#pragma once
#ifdef __cplusplus
#include <Math/Math.hpp>
#include <cstdint>
namespace Foundation::RenderUtils
{
using Math::float4;
using Math::uint2;
#pragma pack(push, 1)
#endif
struct CSClearBufferData
{
    float4 color;
    uint32_t w, h;
};
#ifdef __cplusplus
#pragma pack(pop)
#endif

struct CSMipGenerationPush
{
    uint2 extents;
    uint32_t mips;
    uint32_t numWorkGroups;
};
#ifdef __cplusplus
static_assert(sizeof(CSClearBufferData) == 24);
static_assert(sizeof(CSMipGenerationPush) == 16);
} // namespace Foundation::RenderUtils
#endif
