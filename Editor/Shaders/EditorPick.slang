Texture2D<uint> ids;
RWStructuredBuffer<uint> result;
[[vk::push_constant]] uint2 pixel;
[shader("compute")]
[numthreads(1,1,1)]
void main() { result[0] = ids[pixel]; }
