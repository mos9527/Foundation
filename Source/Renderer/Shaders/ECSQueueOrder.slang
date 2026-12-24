import ICommon;

[[SpecializationConstant]] uint ordered;
StructuredBuffer<uint> counters;
StructuredBuffer<uint2> visibility;

bool before(RasterQueueItem a, RasterQueueItem b)
{
    if (a.instanceID == ~0u || b.instanceID == ~0u) return a.instanceID != ~0u;
    if (a.depth != b.depth) return a.depth > b.depth;
    if (a.idHi != b.idHi) return a.idHi < b.idHi;
    if (a.idLo != b.idLo) return a.idLo < b.idLo;
    return a.instanceID < b.instanceID;
}

uint population(uint2 bits) { return countbits(bits.x) + countbits(bits.y); }

#ifndef QUEUE_COMPACT
RWStructuredBuffer<RasterQueueItem> queueItems;
RWStructuredBuffer<uint> outMeshletCounter;
RWStructuredBuffer<MeshletTaskDispatch> outMeshletDispatches;
groupshared RasterQueueItem tile[kQueueOrderTile];

// Sort only instances. Meshlets remain in their original order within each instance.
[shader("compute")]
[numthreads(kQueueOrderTile, 1, 1)]
void main(uint lane : SV_GroupIndex, uint block : SV_GroupID)
{
    uint first = block * kQueueOrderTile;
    if (first >= counters[1]) return;
    uint size = min(kQueueOrderTile, counters[1] - first);
    RasterQueueItem item = {};
    item.instanceID = ~0u;
    if (lane < size)
    {
        item = queueItems[first + lane];
        for (uint i = 0; i < item.taskCount; ++i)
            item.count += population(visibility[item.firstTask + i]);
    }
    tile[lane] = item;
    AllMemoryBarrierWithGroupSync();
    if (ordered)
    {
        for (uint width = 2; width <= kQueueOrderTile; width <<= 1)
            for (uint step = width >> 1; step; step >>= 1)
            {
                uint peer = lane ^ step;
                if (lane < peer)
                {
                    RasterQueueItem a = tile[lane], b = tile[peer];
                    if (before(b, a) != ((lane & width) != 0))
                    {
                        tile[lane] = b;
                        tile[peer] = a;
                    }
                }
                GroupMemoryBarrierWithGroupSync();
            }
    }
    if (lane == 0)
    {
        uint sum = 0;
        for (uint i = 0; i < size; ++i)
        {
            tile[i].offset = sum;
            sum += tile[i].count;
        }
        uint base;
        InterlockedAdd(outMeshletCounter[0], sum, base);
        uint end = min(base + sum, kMaxMeshletCount);
        InterlockedMax(outMeshletDispatches[0].groupCountX, min(end, kMeshIndirectPerDrawMeshlets));
        InterlockedMax(outMeshletDispatches[0].groupCountY, (end + kMeshIndirectPerDrawMeshlets - 1) / kMeshIndirectPerDrawMeshlets);
        outMeshletDispatches[0].groupCountZ = 1;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < size) queueItems[first + lane] = tile[lane];
}
#else
StructuredBuffer<RasterQueueItem> queueItems;
RWStructuredBuffer<uint2> outMeshletIndices;
groupshared uint preceding;

// Each other tile contributes the prefix preceding this item in the global merge.
uint prefixInTile(uint first, uint end, RasterQueueItem item)
{
    uint lo = first, hi = end;
    while (lo < hi)
    {
        uint mid = (lo + hi) / 2;
        if (before(queueItems[mid], item)) lo = mid + 1;
        else hi = mid;
    }
    if (lo == first) return 0;
    RasterQueueItem last = queueItems[lo - 1];
    return last.offset + last.count;
}

[shader("compute")]
[numthreads(kMeshWorkGroupSize, 1, 1)]
void main(uint lane : SV_GroupIndex, uint2 gid : SV_GroupID)
{
    uint index = dot(gid, uint2(kMeshWorkGroupSize, 1));
    uint count = counters[1];
    if (index >= count) return;
    RasterQueueItem item = queueItems[index];
    if (!item.count) return;
    uint base = item.offset;
    if (count > kQueueOrderTile)
    {
        if (lane == 0) preceding = 0;
        GroupMemoryBarrierWithGroupSync();
        uint sum = 0;
        for (uint first = lane * kQueueOrderTile; first < count; first += kMeshWorkGroupSize * kQueueOrderTile)
        {
            uint end = min(first + kQueueOrderTile, count);
            if (index >= first && index < end) continue;
            if (ordered)
                sum += prefixInTile(first, end, item);
            else if (first < index)
                sum += queueItems[end - 1].offset + queueItems[end - 1].count;
        }
        uint waveSum = WaveActiveSum(sum);
        if (WaveIsFirstLane()) InterlockedAdd(preceding, waveSum);
        GroupMemoryBarrierWithGroupSync();
        base += preceding;
    }
    uint bit = 1u << (lane & 31);
    for (uint i = 0; i < item.taskCount && base < kMaxMeshletCount; ++i)
    {
        uint2 bits = visibility[item.firstTask + i];
        uint word = bits[lane >> 5];
        uint rank = countbits(word & (bit - 1)) + (lane >= 32 ? countbits(bits.x) : 0);
        if ((word & bit) && base + rank < kMaxMeshletCount)
            outMeshletIndices[base + rank] = uint2(i * kMeshWorkGroupSize + lane, item.instanceID);
        base += population(bits);
    }
}
#endif
