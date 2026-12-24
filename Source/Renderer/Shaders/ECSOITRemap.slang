import ICommon;

StructuredBuffer<int> depthEvents;
RWStructuredBuffer<uint> depthWarp;

// Count the union of visible intervals, not the number of overlapping layers.
[shader("compute")]
[numthreads(1,1,1)]
void main()
{
    int active = 0;
    uint occupied = 0;
    depthWarp[0] = 0;
    for (uint i = 0; i < kOITDepthBins; ++i)
    {
        active += depthEvents[i];
        occupied += uint(active > 0);
        depthWarp[i + 1] = occupied;
    }
    if (!occupied)
        for (uint i = 1; i <= kOITDepthBins; ++i)
            depthWarp[i] = i;
}
