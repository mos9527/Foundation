#include "ComputeParams.h"
RWTexture2D texture;
[[vk::push_constant]] CSClearBufferData pc;

[shader("compute")]
[numthreads(8, 8, 1)]
void main(uint2 tid: SV_DispatchThreadID) {
    if (tid.x >= pc.w || tid.y >= pc.h) return;
    texture[tid] = pc.color;
}
