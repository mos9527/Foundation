import IGPUScene;
import ICommon;
import IFlags;
import IMath;

// The page allocator keeps each allocation physically contiguous. A typed stream can
// resolve its first element once and use scalar-layout indexing across logical pages.
public struct GSMeshStream<T>
{
    public uint64_t address;
    public uint count;
};

GSMeshStream<T> OpenStream<T>(ByteAddressBuffer pages, GSOffsetCount range)
{
    GSMeshStream<T> stream;
    stream.address = GSResolvePrimitiveAddress(pages, range.offset);
    stream.count = range.count;
    return stream;
}

public T GSGPUMeshRead<T>(GSMeshStream<T> stream, uint index)
{
    return Ptr<T, Access.Read, AddressSpace.Device>(stream.address)[index];
}

// Index reads and writes with index < stream.count. Write only to live writable streams. Declare the page
// table as an unordered binding in the producer pass so the graph orders payload writes.
public void GSGPUMeshWrite<T>(GSMeshStream<T> stream, uint index, T value)
{
    Ptr<T, Access.ReadWrite, AddressSpace.Device>(stream.address)[index] = value;
}

public struct GSGPUMeshView
{
    public GSMeshStream<FQVertex> vertices;
    public GSMeshStream<uint> indices;
    public uint historyOffset;
    public uint uv1Offset;
};

public GSGPUMeshView GSGPUMeshOpen(ByteAddressBuffer pages, uint meshOffset)
{
    GSMesh mesh = GSLoadPrimitive<GSMesh>(pages, meshOffset);
    GSGPUMeshView view;
    view.vertices = OpenStream<FQVertex>(pages, mesh.vertices);
    view.indices = OpenStream<uint>(pages, mesh.indices);
    view.historyOffset = mesh.historyOffset;
    view.uv1Offset = mesh.uv1Offset;
    return view;
}

public struct GSGPUCurveView
{
    public GSMeshStream<FCurveDOTSVertex> vertices;
    public GSMeshStream<uint> indices;
    public GSMeshStream<FCurveLeaf> leaves;
    public uint historyOffset;
};

public GSGPUCurveView GSGPUCurveOpen(ByteAddressBuffer pages, uint curveOffset)
{
    GSCurveSet curve = GSLoadPrimitive<GSCurveSet>(pages, curveOffset);
    GSGPUCurveView view;
    view.vertices = OpenStream<FCurveDOTSVertex>(pages, curve.vertices);
    view.indices = OpenStream<uint>(pages, curve.indices);
    view.leaves = OpenStream<FCurveLeaf>(pages, curve.leaves);
    view.historyOffset = curve.historyOffset;
    return view;
}

// DOTS leaves use two crossed quads. Both raster paths reconstruct the same radial frame and strand UV.
public uint GSLoadCurveVertex(ByteAddressBuffer staticPages, ByteAddressBuffer dynamicPages, GSInstance inst,
                              uint vertexID, out float3 p, out float3 n, out float3 t, out float3 b, out float2 uv)
{
    GSGPUCurveView curve;
    if (GSInstanceIsDynamic(inst))
        curve = GSGPUCurveOpen(dynamicPages, inst.resourceOffset);
    else
        curve = GSGPUCurveOpen(staticPages, inst.resourceOffset);
    uint index = GSGPUMeshRead(curve.indices, vertexID);
    p = float3(GSGPUMeshRead(curve.vertices, index).position);
    FCurveLeaf leaf = GSGPUMeshRead(curve.leaves, index / 8u);
    float3 axis = leaf.p1 - leaf.p0;
    float len2 = dot(axis, axis);
    t = len2 > 1e-12f ? normalize(axis) : float3(0, 1, 0);
    float u = len2 > 1e-12f ? saturate(dot(p - leaf.p0, axis) / len2) : 0;
    float3 radial = p - lerp(leaf.p0, leaf.p1, u);
    if (dot(radial, radial) > 1e-12f)
    {
        n = normalize(radial);
        b = cross(n, t);
        if (dot(b, b) > 1e-12f)
            b = normalize(b);
        else
            CoordinateSystem(t, n, b);
    }
    else
        CoordinateSystem(t, n, b);
    uv = float2(lerp(leaf.u0, leaf.u1, u), (index & 2u) == 0 ? 1.0f : 0.0f);
    return index;
}

// History layout: state (0 invalid, 1 unchanged, 2 captured), half4 positions,
// then FCurveLeaf records for curves. Untracked geometry has no allocation.
uint HistoryState(ByteAddressBuffer pages, uint offset)
{
    if (offset == ~0u)
        return 0u;
    return GSLoadPrimitive<uint>(pages, offset);
}

public bool GSPreviousPosition(ByteAddressBuffer pages, uint historyOffset, uint vertexIndex,
                               float3 current, out float3 previous)
{
    uint state = HistoryState(pages, historyOffset);
    previous = current;
    if (state == uint(GSGeometryHistoryState.Captured))
        previous = float3(GSLoadPrimitive<half4>(pages, historyOffset + 4u + vertexIndex * 8u).xyz);
    return state != uint(GSGeometryHistoryState.Invalid);
}

public bool GSPreviousCurveLeaf(ByteAddressBuffer pages, GSGPUCurveView curve, uint leafIndex,
                                FCurveLeaf current, out FCurveLeaf previous)
{
    uint state = HistoryState(pages, curve.historyOffset);
    previous = current;
    if (state == uint(GSGeometryHistoryState.Captured))
        previous = GSLoadPrimitive<FCurveLeaf>(pages, curve.historyOffset + 4u + curve.vertices.count * 8u
                                                    + leafIndex * sizeof(FCurveLeaf));
    return state != uint(GSGeometryHistoryState.Invalid);
}
