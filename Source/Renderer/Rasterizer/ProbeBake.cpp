#include "BakeScene.hpp"
#include "ProbeBake.hpp"
#include "ProbeFaces.hpp"
#include "ProbeSubdivision.hpp"
#include <bit>
#include <glm/gtc/packing.hpp>

namespace
{
    struct FProbeVisibility
    {
        float3 offset{};
        float range{}; // Zero marks an invalid location. Moments are normalized by range.
        uint32_t moments[64]{}; // 8x8 octahedral, two UNORM16 moments per texel.
    };
    constexpr uint32_t kDispatches = kBakeDispatches;
    constexpr uint32_t kInFlight = 2;

    struct Batch
    {
        enum Mode : uint32_t
        {
            Trace,
            Geometry,
            Train,
            Gather,
            Snapshot,
            Measure,
            Refine,
            Survey,
            Placement,
            Reflection,
            Cells,
            Pilot,
            Faces,
            Surfaces
        };
        uint32_t firstSample{}, batchSize{}, totalSamples{}, bounces{};
        uint32_t seed{}, mode{}, stride{}, prt{}; // 0 fixed, 1 PRT, 2 PRT with an HDRI azimuth arc.
        float3 center{};
        float halfArc{};
        float3 tangent{};
        uint32_t sun{};
        uint32_t cacheSlots{};
        float invCellSize{};
        uint32_t lightBVH{}, debug{}, origins{}, perProbe{};
        uint32_t skyLips{}, emissiveReceivers{}; // Optional 64-lane readback blocks; sky lips use two.
        uint32_t taskBase{}, round{}, minSamples{};
        float targetRSE{};
        uint32_t legacyStop{}, queueBase{}, queueStride{}, resultBase{};
    };
    // Cells reuse the last 16 bytes for a subcell center (float bits) and target validity.
    struct Task
    {
        float3 position;
        uint32_t id;
        uint32_t first{}, count{}, origins{}; // Direct cache refinement.
        uint32_t placementScale{}; // Probe spacing divisor for receiver observations.
    };
    static_assert(sizeof(Batch) == 128 && sizeof(Task) == 32);
    bool Contributes(Span<const uint32_t> mask, uint32_t i, GPUScene const& scene)
    {
        if (mask.empty())
            return scene.BakeContributor(i);
        return mask[i] && (scene.GetInstance(i).type & kGSInstanceTypeMask) == kGSInstanceTypeMesh;
    }
    uint3 Coord(uint32_t i, uint3 n) { return {i % n.x, i / n.x % n.y, i / (n.x * n.y)}; }
    uint32_t Index(uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); }
    float SignNZ(float v) { return v < 0 ? -1.f : 1.f; }
    float3 PlacementDirection(uint32_t index)
    {
        // Match ProbeGeometry's 2x2 rays within each of the 8x8 moment tiles.
        uint32_t lane = index >> 2, ray = index & 3;
        float2 tile(lane % 8, lane / 8);
        float2 p = (tile + (float2(ray & 1, ray >> 1) + .5f) * .5f) * .25f - 1.f;
        float z = 1 - abs(p.x) - abs(p.y);
        if (z < 0)
            p = float2(1 - abs(p.y), 1 - abs(p.x)) * float2(SignNZ(p.x), SignNZ(p.y));
        return normalize(float3(p, z));
    }
    float Distance(FProbeVisibility const& v, float3 d)
    {
        float l = abs(d.x) + abs(d.y) + abs(d.z);
        if (l < 1e-8f)
            return v.range;
        d /= l;
        float2 p(d);
        if (d.z < 0)
            p = float2(1 - abs(p.y), 1 - abs(p.x)) * float2(SignNZ(p.x), SignNZ(p.y));
        uint2 ij = uint2(clamp((p + 1.f) * 4.f, float2(0), float2(7)));
        return unpackUnorm2x16(v.moments[ij.x + ij.y * 8]).x * v.range;
    }
    struct PilotEstimate
    {
        float3 mean{}, m2{};
        uint32_t blocks{};
        void Observe(float3 dc)
        {
            float3 delta = dc - mean;
            mean += delta / float(++blocks);
            m2 += delta * (dc - mean);
        }
    };
} // namespace

// A slot owns its upload and readback ranges until both editor queues have
// passed the graph's timeline waits. The graph's own fences precede those waits.
struct ProbeBake::Submission
{
    Array<RHIDeviceScopedHandle<RHIDeviceFence>, 2> fences;
    Array<RHIDeviceFence*, 2> handles{};
    uint32_t mode{}, groups{}, resultBase{}, lastSample{}, paths{};
    bool checkpoint{};
};

struct ProbeBake::State
{
    enum Stage
    {
        Base,
        MoveBase,
        Pilot,
        Fine,
        MoveFine,
        Faces,
        TrainCache,
        RefineCache,
        Lighting,
        Snapshot,
        Done
    } stage{Base};
    FProbeVolume asset;
    ProbeSubdivision::Plan placement;
    Vector<FProbeVisibility> visibility{GLOBAL_ALLOC}; // Bake scratch for classification and relocation.
    FTexture reflection{GLOBAL_ALLOC};
    Batch batch, beforePilot;
    struct Dispatch
    {
        Batch params;
        uint32_t groups;
    };
    Array<Dispatch, kDispatches> dispatches{};
    uint32_t dispatchCount{};
    JobSystem* jobs{};
    JobBarrier setup;
    Array<RHIDeviceQueue*, 2> queues{};
    uint32_t queueCount{};
    Array<Submission, kInFlight> submissions{};
    uint32_t head{}, pending{}, taskStride{}, resultStride{}, lightingTasks{}, completedSamples{};
    // Only a readback-dependent transition stops further recording. Consume
    // in order so classifiers, the pilot and cache survey see stable indices.
    bool CanSubmit() const
    {
        return pending < kInFlight && (!pending || !submissions[(head + pending - 1) % kInFlight].checkpoint);
    }
    Span<RHIDeviceFence* const> Fences(Submission const& slot) const { return {slot.handles.data(), queueCount}; }
    FProbeDebug debug;
    ResourceHandle commandReadback{kInvalidHandle};
    ResourceHandle receiverAddress{kInvalidHandle}, receiverVolume{kInvalidHandle};
    RHIDeviceScopedHandle<RHIBuffer> receiverLayout;
    bool layoutReady{};
    uint32_t live{}; // Current chunk. Stable task indices outlive adaptive compaction.
    Vector<PilotEstimate> pilot{GLOBAL_ALLOC};
    Vector<float3> pilotBlock{GLOBAL_ALLOC};
    enum ReceiverSignal { Emissive, SkyEdge };
    Vector<float2> receiverScores{GLOBAL_ALLOC};
    mat3 worldToGrid{1};
    uint32_t reflectionPixels{}, cursor{}, columns{}, end{};
    const char* layoutError{};
    uint32_t secondStart{~0u};
    uint32_t trainingSamples{}, initialSamples{};
    uint32_t validProbes{}, mappedProbes{};
    struct Refinement
    {
        uint32_t cell, first, count;
    };
    Vector<Refinement> refinements{GLOBAL_ALLOC};
    Vector<uint32_t> demand{GLOBAL_ALLOC}; // Frozen first-hit counts, independent of refinement.
    struct Link
    {
        uint32_t cell;
        float3 weight;
    };
    Vector<Link> links{GLOBAL_ALLOC};
    Vector<uint32_t> offsets{GLOBAL_ALLOC};
    uint64_t traced{}, cacheHits{};
    float3 step{};
    float range{}, clearance{};
    Vector<float3> positions{GLOBAL_ALLOC};
    Vector<uint32_t> work{GLOBAL_ALLOC}, moved{GLOBAL_ALLOC};
    Vector<ProbeVisibility::FaceQuery> faces{GLOBAL_ALLOC};
    Vector<ProbeVisibility::FaceMasks> flips{GLOBAL_ALLOC};
    Vector<ProbeVisibility::SurfaceQuery> surfaceQueries{GLOBAL_ALLOC};
    Vector<ProbeVisibility::SurfaceMasks> surfaceMasks{GLOBAL_ALLOC};

    float3 WorldPosition(float3 lattice) const
    {
        return asset.grid.axes * (asset.grid.lower + lattice * step);
    }

    void FinalizePositions()
    {
        if (visibility.empty() || !asset.validity.empty()) return;
        asset.samplePositions.assign(positions.begin(), positions.end());
        asset.validity.resize((positions.size() + 31) / 32, 0u);
        for (uint32_t i = 0; i < positions.size(); ++i)
            if (visibility[i].range > 0) asset.validity[i / 32] |= 1u << (i % 32);
    }

    bool FinalizeLayout()
    {
        FinalizePositions();
        return asset.FinalizeSampling();
    }

    // Upload only the geometry needed by SampleVolume. One immutable layout
    // serves every gather chunk, including probes shared by multiple bricks.
    bool UploadReceiverLayout(Renderer* r, String& error)
    {
        if (!FinalizeLayout())
        {
            error = "Invalid probe layout for receiver guiding.";
            return false;
        }
        // The graph exists before placement. Publish a device address once the actual
        // brick, visibility and shared-face arrays are known. Keep it alive through Cancel.
        const auto& g = asset.grid;
        auto masks = PackProbeVisibility(asset);
        GSProbeVolume v{};
        auto pack = [&](uint32_t* data)
        {
            uint64_t next = 0;
            auto upload = [&](auto const& a)
            {
                if (a.empty()) return ~0u;
                const size_t bytes = a.size() * sizeof(a[0]);
                if (data) std::memcpy(data + next, a.data(), bytes);
                uint32_t first = uint32_t(next);
                next += bytes / sizeof(uint32_t);
                return first;
            };
            v = {.origin = g.axes * g.lower, .extent = g.upper - g.lower,
                 .nx = g.counts.x, .ny = g.counts.y, .nz = g.counts.z,
                 .children = upload(asset.children), .cells = upload(asset.cells),
                 .bricks = upload(asset.bricks), .brickNeighbors = upload(asset.brickNeighbors),
                 .visibility = upload(masks), .validityBits = upload(asset.cellValidity),
                 .sharedFaces = upload(asset.sharedFaces)};
            ProbeVisibility::UploadBaseGrid(asset, v, upload);
            return next;
        };
        const uint64_t words = pack(nullptr);
        if (words > UINT32_MAX || words > SIZE_MAX / sizeof(uint32_t))
        {
            error = "The probe receiver layout exceeds its 32-bit word address space.";
            return false;
        }
        RHIBufferDesc desc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                        .hostAccess = RHIResourceHostAccess::WriteOnly, .shared = true, .coherent = true},
                           .usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::DeviceAddress,
                           .size = size_t(words) * sizeof(uint32_t)};
        auto* device = r->GetDevice();
        auto required = device->GetMemoryRequirements(desc);
        RHIDeviceMemoryStats memory(GLOBAL_ALLOC);
        device->QueryMemoryStats(memory);
        bool fits = std::ranges::any_of(memory.memoryTypes, [&](auto const& type)
        {
            if (!(required.memoryTypeBits & (1u << type.typeIndex)) || !type.hostVisible || !type.hostCoherent)
                return false;
            auto const& heap = memory.heaps[type.heapIndex];
            return heap.heapSize >= heap.allocationBytes && required.size <= heap.heapSize - heap.allocationBytes;
        });
        if (!fits)
        {
            error = Format("No host-visible GPU heap fits the {} byte probe receiver layout.", required.size);
            return false;
        }
        receiverLayout = device->CreateBuffer(desc);
        receiverLayout->DebugSetObjectName("Probe receiver layout");
        pack(receiverLayout->Map<uint32_t>());
        *r->DerefResource(receiverAddress).Get<RHIBuffer*>()->Map<uint64_t>() = receiverLayout->GetBufferAddress();
        const mat3 dual = transpose(inverse(g.axes));
        for (int a = 0; a < 3; ++a)
        {
            v.axes[a] = g.axes[a];
            v.dual[a] = float4(dual[a], 1.f / length(dual[a]));
        }
        *r->DerefResource(receiverVolume).Get<RHIBuffer*>()->Map<GSProbeVolume>() = v;
        layoutReady = true;
        return true;
    }

    void ScoreReceivers(const float4* hits, ReceiverSignal signal)
    {
        const auto dims = asset.grid.counts - 1u;
        const bool nested = stage == Fine || stage == MoveFine;
        for (uint32_t i = 0; i < 64; ++i)
        {
            if (!(hits[i].w > 0))
                continue;
            float3 local = worldToGrid * float3(hits[i]) - asset.grid.lower;
            if (any(lessThan(local, float3(0))) || any(greaterThan(local, asset.grid.upper - asset.grid.lower)))
                continue;
            float3 lattice = clamp(local / step, float3(0), float3(dims));
            uint3 cell = min(uint3(lattice), dims - 1u);
            uint32_t index = asset.BaseCellAt(cell);
            if (index == ~0u) continue;
            if (nested)
            {
                uint32_t parent = asset.cells[index];
                if (parent == ~0u)
                    continue;
                uint3 sub = min(uint3((lattice - float3(cell)) * 3.f), uint3(2));
                index = parent * 27 + Index(sub, uint3(3));
            }
            receiverScores[index][signal] += hits[i].w;
        }
    }

    void Classify(uint32_t id, float4 const* texels, bool retry)
    {
        auto& v = visibility[id];
        float nearFront = range, nearBack = range;
        uint32_t halfVotes = 0, frontDir = 0, backDir = 0;
        for (uint32_t i = 0; i < 64; i++)
        {
            float4 x = texels[i];
            v.moments[i] = packUnorm2x16(float2(x));
            uint32_t packed = uint32_t(x.w);
            halfVotes += packed >> 2;
            uint32_t direction = (i << 2) | (packed & 3);
            if (x.z < 0 && -x.z < nearBack)
            {
                nearBack = -x.z;
                backDir = direction;
            }
            if (x.z >= 0 && x.z < nearFront)
            {
                nearFront = x.z;
                frontDir = direction;
            }
        }
        bool inside = halfVotes > 64 * 4; // Strict majority. An open back contributes only one half-vote.
        v.range = inside ? 0.f : range;
        float radius = clearance / (id < asset.BaseCount() ? 1.f : id < secondStart ? 3.f : 9.f);
        if (!retry && (inside || nearFront < radius))
        {
            float3 delta = inside ? PlacementDirection(backDir) * (nearBack + radius)
                                  : -PlacementDirection(frontDir) * (radius - nearFront);
            if (length(delta) <= radius * 3.5f)
            {
                v.offset = delta;
                positions[id] += delta;
                moved.push_back(id);
                return; // Count receiver observations only at the final probe position.
            }
        }
        if (!inside && batch.mode == Batch::Placement)
        {
            if (batch.skyLips)
            {
                ScoreReceivers(texels + batch.skyLips, SkyEdge);
                ScoreReceivers(texels + batch.skyLips + 64, SkyEdge);
            }
            if (batch.emissiveReceivers)
                ScoreReceivers(texels + batch.emissiveReceivers, Emissive);
        }
    }

    // Only the current level is queried. A refined parent is excluded from leaf statistics.
    Vector<uint8_t> cellScores{GLOBAL_ALLOC}; // Disagreeing corner count, or 9 for no coverage.
    uint32_t firstBrick{}, placementMode{};

    uint32_t CornerID(bool nested, uint32_t i, uint3 corner) const
    {
        if (!nested)
            return asset.BaseCorner(i, corner);
        return asset.bricks[firstBrick + i / 27].index[Index(Coord(i % 27, uint3(3)) + corner, uint3(4))];
    }

    void CellTasks(Task* list, uint32_t first, uint32_t count) const
    {
        bool fine = !asset.bricks.empty();
        float scale = fine ? (firstBrick ? 9.f : 3.f) : 1.f;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t cell = first + i;
            uint32_t lower = CornerID(fine, cell, uint3(0));
            float3 origin = positions[lower] - visibility[lower].offset;
            for (uint32_t j = 0; j < 8; ++j)
            {
                uint3 corner = Coord(j, uint3(2));
                uint32_t id = CornerID(fine, cell, corner);
                float3 f = float3(corner) * .5f + .25f;
                uint3 center = floatBitsToUint(origin + asset.grid.axes * (f * step / scale));
                // Each task supplies one relocated target and one subcell center.
                list[i * 8 + j] = {positions[id], id, center.x, center.y, center.z, visibility[id].range > 0};
            }
        }
    }

    void FaceTasks(Task* list, uint32_t first, uint32_t count) const
    {
        // Reuse six of the eight placement task slots. Each GPU lane gets
        // one guard segment and up to four disputed corner segments.
        for (uint32_t i = 0; i < count; ++i, list += 6)
        {
            auto const& q = faces[first + i];
            list[0] = {q.center, q.disputed, uint32_t(q.axis) * 8 + q.tap};
            list[1] = {asset.grid.axes[q.axis] * (.25f * step[q.axis] / q.scale), q.left};
            for (uint32_t k = 0; k < 4; ++k)
            {
                if (!(q.disputed & (1u << k))) continue;
                auto id = asset.CellCorner(q.right, ProbeVisibility::LowSide(q.axis, k));
                list[2 + k] = {positions[id], id};
            }
        }
    }

    void SurfaceTasks(Task* list, uint32_t first, uint32_t count) const
    {
        // Match SampleVolume even for a coarse cell beside finer bricks.
        const auto& grid = asset.grid;
        const auto spacing = step * grid.FaceDistances();
        float divisor = !asset.children.empty() ? 9.f : !asset.bricks.empty() ? 3.f : 1.f;
        float bias = kProbeNormalBias * std::min({spacing.x, spacing.y, spacing.z}) / divisor;
        const auto dual = transpose(inverse(grid.axes));
        for (uint32_t i = 0; i < count; ++i, list += 8)
        {
            auto const& q = surfaceQueries[first + i];
            float3 size = step / float(q.scale);
            // One slot per relocated target. The remaining fields describe
            // the cell's origin, three edge vectors and three inverse rows.
            for (uint32_t c = 0; c < 8; ++c)
            {
                uint32_t id = asset.CellCorner(q.cell, c);
                float3 vec = c == 0 ? grid.axes * (grid.lower + float3(q.origin) * size) :
                    c <= 3 ? grid.axes[c - 1] * size[c - 1] : c <= 6 ? dual[c - 4] / size[c - 4] : float3(0);
                uint3 bits = floatBitsToUint(vec);
                list[c] = {positions[id], id, bits.x, bits.y, bits.z};
            }
            list[0].placementScale = q.valid;
            list[1].placementScale = q.missed;
            list[2].placementScale = floatBitsToUint(bias);
            list[3].placementScale = q.sides;
        }
    }

    void FinishFaces(float4 const* results, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            auto const& q = faces[cursor++];
            uint32_t answer = uint32_t(results[i].x);
            if (answer == 16) ++debug.blockedQuadrants;
            else debug.faceCornerRays += std::popcount(q.disputed);
            ProbeVisibility::ResolveFace(asset, q, answer, flips);
        }
        if (cursor != faces.size()) return;
        FinishVisibility();
    }

    void FinishSurfaces(float4 const* results, uint32_t count)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            auto& out = surfaceMasks[surfaceQueries[cursor++].cell];
            out = ProbeVisibility::ResolveSurfaces({results + 64 * i, 64});
            if (out.entry) debug.surfacePlanes += 2;
        }
        if (cursor != surfaceQueries.size()) return;
        surfaceQueries = Vector<ProbeVisibility::SurfaceQuery>(GLOBAL_ALLOC);
        cursor = 0;
        if (!faces.empty()) batch.mode = Batch::Faces;
        else FinishVisibility();
    }

    void FinishVisibility()
    {
        if (!ProbeVisibility::PackFaces(asset, flips, surfaceMasks))
        {
            layoutError = "Shared face corrections exceed the 26-bit FAPV word offset range.";
            return;
        }
        placement.storage.sharedFaceWords = asset.sharedFaces.size();
        if (!placement.storage.FitsFile())
        {
            layoutError = "Shared face corrections would grow the baked field beyond the 1 GiB FAPV file limit.";
            return;
        }
        faces = Vector<ProbeVisibility::FaceQuery>(GLOBAL_ALLOC);
        flips = Vector<ProbeVisibility::FaceMasks>(GLOBAL_ALLOC);
        surfaceMasks = Vector<ProbeVisibility::SurfaceMasks>(GLOBAL_ALLOC);
        StartLighting();
    }

    void SelectCells(bool nested, auto&& select) const
    {
        const uint32_t scale = nested ? 3 : 1;
        const size_t levelStart = asset.cellVisibility.size() - cellScores.size();
        for (uint32_t i = 0; i < cellScores.size(); i++)
        {
            if (!nested && !placement.cells.empty() && !placement.cells[i].allowed) continue;
            float lo = 1, hi = 0, obstruction = 0;
            // A thin post can sit between all twelve edges. An uncovered cell
            // or more than two visibility regions needs detail even when the
            // edge and lighting estimates see a flat, unobstructed cell.
            auto const& masks = asset.cellVisibility[levelStart + i];
            uint32_t seen = 0, junctions = 0;
            uint8_t other = masks[0];
            bool complex = false;
            for (auto mask : masks)
            {
                seen |= mask;
                if (mask == masks[0]) continue;
                if (other == masks[0]) other = mask;
                else if (mask != other) complex = true;
            }
            // Oat, Irradiance Volumes for Games (GDC 2005), slides 32-39, discusses where to refine.
            // https://www.chrisoat.com/papers/Oat_GDC2005_IrradianceVolumesForGames.pdf#page=32
            float3 predicted(0), uncertainty(0);
            for (uint32_t k = 0; k < 8; k++)
            {
                auto corner = Coord(k, uint3(2));
                auto id = CornerID(nested, i, corner);
                auto& v = visibility[id];
                if (!pilot.empty())
                {
                    predicted += pilot[id].mean / 8.f;
                    uncertainty += pilot[id].m2 / 64.f;
                }
                float openness = 0;
                for (auto m : v.moments)
                    openness += float(m & 65535u) / (65535.f * 64);
                lo = std::min(lo, openness);
                hi = std::max(hi, openness);
                if (!v.range)
                {
                    obstruction = 1;
                    continue;
                }
                // Intersections on edges and occlusion changes are independent of noisy irradiance.
                uint32_t blocked = 0;
                for (int a = 0; a < 3; a++)
                {
                    float3 axis(0);
                    axis[a] = corner[a] ? -1.f : 1.f;
                    float d = Distance(v, asset.grid.axes * axis) * scale / step[a];
                    obstruction = std::max(obstruction, 1 - d);
                    blocked += d < .25f;
                }
                // A junction can hide a valid corner from even the nearest octant center.
                if (blocked >= 2 && !(seen & (1u << k)))
                    junctions |= 1u << k;
            }
            // Compare a held-out center estimate to trilinear reconstruction. Subtract
            // two standard errors to reject isolated bright paths.
            float residual = 0;
            if (!pilot.empty())
            {
                auto& center = pilot[asset.BaseCount() + i];
                float sigma = length(sqrt(max(center.m2 + uncertainty, float3(0)) / 12.f));
                residual = std::max(0.f, length(predicted - center.mean) - 2 * sigma) /
                    (.025f + length(predicted) + length(center.mean));
            }
            float2 hits = receiverScores.empty() ? float2(0) : receiverScores[i];
            float2 receivers = 2.f * hits / (4.f + hits);
            // A weak signal alone (a grazing ray, an open plane or a noisy
            // pilot) should not turn every nearby cell into a fine brick.
            float geometry = std::min(1.f, float(cellScores[i]) / 8.f) + obstruction + (hi - lo);
            float lighting = residual + receivers[Emissive] + receivers[SkyEdge];
            float evidence = geometry + lighting;
            // Resolve any disagreement at base resolution. At 9x a simple
            // two-sided wall also needs support from another local signal.
            const bool discontinuity = !seen || complex || (!nested && cellScores[i]);
            const bool neighborhood = std::popcount(junctions) >= 3;
            constexpr float baseThreshold = .5f, detailThreshold = 1.75f;
            if (discontinuity || neighborhood || evidence >= (nested ? detailThreshold : baseThreshold))
                select(i, neighborhood ? junctions : 0u);
        }
    }

    // Greger et al., The Irradiance Volume (1998), Fig. 4, illustrates nested grids.
    // https://www.sci.utah.edu/~bigler/images/msthesis/The%20irradiance%20volume.pdf#page=5
    // https://ieeexplore.ieee.org/document/656788/
    bool Subdivide(bool nested)
    {
        const uint3 dims = asset.grid.counts - 1u;
        const uint32_t scale = nested ? 3 : 1;
        // Child cells are sparse. Map each parent brick back to the global lattice
        // so adjacent parents also share the probes on their common face.
        Vector<uint3> parents(GLOBAL_ALLOC);
        auto& cells = nested ? asset.children : asset.cells;
        if (nested)
        {
            parents.resize(asset.bricks.size());
            for (uint32_t i = 0; i < asset.cells.size(); ++i)
                if (asset.cells[i] != ~0u)
                    parents[asset.cells[i]] = asset.BaseCellPosition(i);
            cells.assign(parents.size() * 27, ~0u);
        }
        auto position = [&](uint32_t i)
        {
            return nested ? parents[i / 27] * 3u + Coord(i % 27, uint3(3)) : asset.BaseCellPosition(i);
        };
        // Decide independently at each cell. A junction may additionally request
        // its incident cells across brick boundaries, within their local limits.
        Vector<uint8_t> selected(cells.size(), 0, GLOBAL_ALLOC);
        constexpr uint8_t allowed = 1, split = 2;
        for (uint32_t i = 0; i < cells.size(); ++i)
        {
            if (placement.cells.empty())
                selected[i] = allowed;
            else
            {
                auto mask = placement.cells[nested ? asset.BaseCellAt(parents[i / 27]) : i];
                uint32_t bit = nested ? 1u << (i % 27) : ProbeSubdivision::parent;
                if (mask.allowed & bit) selected[i] = allowed;
                if (mask.required & bit) selected[i] |= split;
            }
        }
        SelectCells(nested, [&](uint32_t i, uint32_t junctions)
        {
            if (!(selected[i] & allowed)) return;
            selected[i] |= split;
            for (; junctions; junctions &= junctions - 1)
            {
                uint3 vertex = position(i) + Coord(std::countr_zero(junctions), uint3(2));
                uint3 lower = max(vertex, uint3(1)) - 1u;
                uint3 extent = min(vertex + 1u, dims * scale) - lower;
                for (uint32_t j = 0; j < extent.x * extent.y * extent.z; ++j)
                {
                    uint3 p = lower + Coord(j, extent);
                    uint32_t cell = asset.BaseCellAt(p / scale);
                    if (cell == ~0u) continue;
                    if (nested)
                    {
                        uint32_t parent = asset.cells[cell];
                        if (parent == ~0u) continue;
                        cell = 27 * parent + Index(p % 3u, uint3(3));
                    }
                    if (selected[cell] & allowed) selected[cell] |= split;
                }
            }
        });

        // Emit whole bricks in lattice order, sharing all coincident vertices.
        // Exceeding the file limit fails the bake, never a partial allocation.
        HashMap<uint3, uint32_t, FProbeSparseGrid::Hash> shared(GLOBAL_ALLOC);
        for (uint32_t cell = 0; cell < cells.size(); ++cell)
        {
            if (!(selected[cell] & split)) continue;
            uint3 p = position(cell);
            cells[cell] = uint32_t(asset.bricks.size());
            auto& b = asset.bricks.emplace_back();
            for (uint32_t j = 0; j < 64; j++)
            {
                uint3 q = p * 3u + Coord(j, uint3(4));
                if (q % 3u == uint3(0))
                    b.index[j] = CornerID(nested, cell, Coord(j, uint3(4)) / 3u);
                else
                {
                    auto [it, added] = shared.emplace(q, uint32_t(positions.size()));
                    if (added) positions.push_back(WorldPosition(float3(q) / (3.f * scale)));
                    b.index[j] = it->second;
                }
            }
            // Include the child table for each first-level brick even when no child splits.
            auto& storage = placement.storage;
            storage.probes = positions.size();
            storage.bricks = asset.bricks.size();
            if (!nested && (asset.bakeOptions & FProbeVolume::SecondLevel)) storage.children += 27;
            if (!storage.FitsFile()) return false;
        }
        visibility.resize(positions.size());
        if (batch.mode == Batch::Placement)
        {
            if (!nested && (asset.bakeOptions & FProbeVolume::SecondLevel))
                receiverScores.assign(asset.bricks.size() * 27, float2(0));
            else
            {
                receiverScores = Vector<float2>(GLOBAL_ALLOC);
                batch.mode = Batch::Geometry;
                batch.stride = std::max(64u, 9 * columns + uint32_t(batch.cacheSlots != 0));
            }
        }
        return true;
    }

    // Cache writers never consume probeSums. Record independent task ranges up
    // to the next CPU decision, preserving the original sample and task order.
    void ScheduleTraining(Task* list, ProbeBakeSettings const& settings, Submission& submission)
    {
        uint32_t offset = 0;
        while (dispatchCount < kDispatches)
        {
            Batch params = batch;
            params.taskBase = offset;
            params.batchSize = std::min(settings.batchSize, batch.totalSamples - batch.firstSample);
            if (settings.adaptiveSampling)
                params.batchSize = std::min(params.batchSize, 64u - params.firstSample % 64);
            uint32_t n = 0;
            if (batch.mode == Batch::Refine)
            {
                while (cursor < refinements.size() && n < chunk)
                {
                    auto& r = refinements[cursor];
                    if (r.count)
                    {
                        uint32_t count = std::min(r.count, settings.batchSize);
                        list[offset + n++] = {{}, r.cell, r.first, count, std::min(batch.origins, demand[r.cell])};
                        r.first += count;
                        r.count -= count;
                        submission.paths += count;
                    }
                    if (!r.count)
                        ++cursor;
                }
                if (cursor == refinements.size())
                    batch.mode = Batch::Measure;
            }
            else
            {
                n = std::min(chunk, uint32_t(work.size()) - cursor);
                for (uint32_t i = 0; i < n; ++i)
                {
                    uint32_t id = work[cursor++];
                    list[offset + i] = {positions[id], id};
                }
                submission.paths += n * params.batchSize;
                if (cursor == work.size())
                {
                    cursor = 0;
                    batch.firstSample += params.batchSize;
                    if (batch.perProbe && batch.firstSample == batch.totalSamples)
                        batch.mode = Batch::Survey;
                    else if ((batch.debug || batch.origins) &&
                             4 * params.firstSample / batch.totalSamples != 4 * batch.firstSample / batch.totalSamples)
                        batch.mode = Batch::Measure;
                }
            }
            if (n)
                dispatches[dispatchCount++] = {params, n};
            offset += n;
            if (params.mode != batch.mode || (batch.mode == Batch::Train && batch.firstSample == batch.totalSamples))
                break;
        }
    }

    void ScheduleLighting(Task* list, ProbeBakeSettings const& settings)
    {
        bool capture = batch.mode == Batch::Reflection;
        if (capture)
            live = std::min(chunk, reflectionPixels - cursor);
        if (!batch.firstSample)
        {
            for (uint32_t i = 0; i < live; ++i)
            {
                if (capture)
                    list[i] = {batch.center, cursor + i, reflection.GetWidth()};
                else
                    list[i] = {positions[work[i]], work[i]};
            }
        }
        while (dispatchCount < kDispatches && batch.firstSample < batch.totalSamples)
        {
            Batch params = batch;
            params.round = dispatchCount;
            params.batchSize = std::min(settings.batchSize, params.totalSamples - params.firstSample);
            if (!capture)
            {
                params.stride = 9 * columns + 2;
                params.minSamples = settings.samples;
                params.targetRSE = settings.targetGatherRSE;
                params.legacyStop = settings.adaptiveSampling;
                params.emissiveReceivers = settings.guide == ProbeGuide::Receiver;
                if (params.debug || params.targetRSE > 0 || params.legacyStop || settings.guide != ProbeGuide::Uniform)
                    params.batchSize = std::min(params.batchSize, 64u - params.firstSample % 64);
                if (params.targetRSE > 0 || params.legacyStop)
                {
                    params.queueBase = sizeof(GatherCommands) / sizeof(uint32_t);
                    params.queueStride = uint32_t(work.size());
                }
            }
            dispatches[dispatchCount++] = {params, live};
            batch.firstSample += params.batchSize;
        }
    }

    void NextChunk()
    {
        work.clear();
        completedSamples = batch.firstSample = 0;
        while (work.empty() && end < positions.size())
        {
            uint32_t begin = end;
            end = std::min(begin + chunk, uint32_t(positions.size()));
            for (uint32_t i = begin; i < end; i++)
                if (visibility.empty() || visibility[i].range > 0)
                    work.push_back(i);
        }
        if (work.empty())
        {
            stage = batch.debug == 2 ? Snapshot : Done;
            if (stage == Snapshot)
                batch.mode = Batch::Snapshot;
            return;
        }
        live = uint32_t(work.size());
    }

    void StartLighting()
    {
        // Train across the entire volume before any chunk gathers from the frozen cache.
        if (batch.cacheSlots && stage < TrainCache)
        {
            stage = TrainCache;
            batch.mode = Batch::Train;
            batch.halfArc = asset.sunHalfArc;
            batch.totalSamples = initialSamples;
            batch.firstSample = cursor = 0;
            work.clear();
            for (uint32_t i = 0; i < positions.size(); ++i)
                if (visibility.empty() || visibility[i].range > 0)
                    work.push_back(i);
            validProbes = uint32_t(work.size());
            if (!work.empty())
                return;
        }
        stage = Lighting;
        cursor = 0;
        links = Vector<Link>(GLOBAL_ALLOC);
        offsets = Vector<uint32_t>(GLOBAL_ALLOC);
        demand = Vector<uint32_t>(GLOBAL_ALLOC);
        refinements = Vector<Refinement>(GLOBAL_ALLOC);
        batch.mode = batch.cacheSlots ? Batch::Gather : Batch::Trace;
        batch.totalSamples = asset.paths;
        if (debug.targetGatherRSE > 0)
            debug.gatherTotal = visibility.empty() ? uint32_t(positions.size()) :
                uint32_t(std::count_if(visibility.begin(), visibility.end(), [](const auto& probe) { return probe.range > 0; }));
        batch.halfArc = asset.sunHalfArc;
        asset.probes.resize(positions.size());
        if (batch.debug)
        {
            debug.probes.resize(positions.size());
            debug.invCellSize = batch.invCellSize;
        }
        if (batch.prt)
            asset.transfer.resize(positions.size());
        if (batch.sun)
            asset.sun.resize(positions.size());
        NextChunk();
    }

    // One independent direction block samples the gather's first-hit mapping.
    // Merge repeated observations before squaring the weights. Every lookup of
    // the same cell shares one random estimate, regardless of the ray count.
    void MapProbes(const float4* hits, uint32_t groups)
    {
        if (!cursor)
        {
            offsets.reserve(validProbes + 1);
            offsets.push_back(0);
            if (batch.debug)
                debug.probeRSE.resize(positions.size(), -1.f);
        }
        for (uint32_t i = 0; i < groups; ++i)
        {
            Link block[64];
            uint32_t count = 0;
            for (uint32_t j = 0; j < 64; ++j)
            {
                auto hit = hits[i * 64 + j];
                uint32_t cell = floatBitsToUint(hit.w);
                if (cell < batch.cacheSlots)
                    block[count++] = {cell, float3(hit) / 64.f};
            }
            std::sort(block, block + count, [](auto& a, auto& b) { return a.cell < b.cell; });
            for (uint32_t j = 0; j < count; ++j)
            {
                if (j && block[j].cell == block[j-1].cell)
                    links.back().weight += block[j].weight;
                else
                    links.push_back(block[j]);
            }
            mappedProbes += count != 0;
            offsets.push_back(uint32_t(links.size()));
        }
    }

    void MeasureProbes(const float4* cells, uint32_t minimum, uint32_t cap)
    {
        auto& result = debug.convergence;
        result.converged = result.total = 0;
        result.percentileRSE = -1;
        auto perTile = FProbeConvergence::ProbesPerTile(mappedProbes);
        if (batch.debug)
            debug.convergedPerTile.assign((mappedProbes + perTile - 1) / perTile, 0u);
        Vector<float> errors(GLOBAL_ALLOC);
        errors.reserve(validProbes);
        Vector<uint32_t> goals(GLOBAL_ALLOC);
        goals.resize(batch.cacheSlots, 0u);
        for (uint32_t i = 0; i < validProbes; ++i)
        {
            uint32_t first = offsets[i], last = offsets[i+1];
            if (first == last)
                continue; // No cached component to estimate.
            uint32_t ordinal = result.total++;
            float3 mean[10]{};
            float contributions[64]{};
            double variance = 0, reducible = 0;
            bool ready = true;
            for (uint32_t j = first; j < last; ++j)
            {
                auto [cell, w] = links[j];
                auto* data = cells + batch.cacheSlots + cell * (columns + 1);
                uint32_t n = floatBitsToUint(cells[cell].x);
                // Avoid treating a lucky dark sample or an ineligible entry as converged.
                uint32_t needed = cells[cell].y < 0 ? std::max(minimum, std::min(cap, 256u)) : minimum;
                if (n < needed)
                {
                    ready = false;
                    goals[cell] = std::max(goals[cell], std::min(cap, needed));
                }
                for (uint32_t c = 0; c < columns; ++c)
                    mean[c] += w * float3(data[c+1]);
                contributions[j-first] = dot(w * w, float3(data[0]));
                variance += contributions[j-first];
                if (n < cap)
                    reducible += contributions[j-first];
            }
            double energy = 0;
            for (uint32_t c = 0; c < columns; ++c)
                energy += dot(mean[c], mean[c]);
            // In near-black regions the absolute allowance can exceed the relative one.
            // Zero transfer has no relative estimate, even after exploration.
            double denominator = std::max(std::sqrt(energy), double(debug.absoluteTrainingTolerance) / debug.targetCacheRSE);
            float rse = denominator > 0 ? float(std::sqrt(variance) / denominator) : -1.f;
            bool measurable = ready && energy > 0 && std::isfinite(rse);
            if (batch.debug)
                debug.probeRSE[work[i]] = measurable ? rse : -1.f;
            if (measurable)
            {
                errors.push_back(rse);
                if (rse <= debug.targetCacheRSE)
                {
                    ++result.converged;
                    if (batch.debug)
                        ++debug.convergedPerTile[ordinal / perTile];
                    continue;
                }
            }
            if (!ready || !(rse > debug.targetCacheRSE) || !std::isfinite(rse))
                continue;

            // Request growth for dominant contributors to this probe. A shared
            // cell takes the largest request, never the sum across receivers.
            float ratio = rse / debug.targetCacheRSE;
            float growth = std::clamp(ratio * ratio, 1.25f, 4.f);
            for (uint32_t j = first; j < last; ++j)
            {
                auto cell = links[j].cell;
                if (contributions[j-first] <= 0 || contributions[j-first] * (last - first) < .5 * reducible)
                    continue;
                uint32_t n = floatBitsToUint(cells[cell].x);
                if (n < cap)
                    goals[cell] = std::max(goals[cell], uint32_t(std::min(double(cap), std::ceil(double(n) * growth))));
            }
        }

        // Nearest rank. Unmeasurable mapped probes remain in the denominator
        // and sort after every measured value.
        uint32_t rank = (result.requiredPercent * result.total + 99) / 100;
        if (rank && rank <= errors.size())
        {
            std::nth_element(errors.begin(), errors.begin() + rank - 1, errors.end());
            result.percentileRSE = errors[rank - 1];
        }
        if (result.Reached())
            return;
        for (uint32_t cell = 0; cell < goals.size(); ++cell)
        {
            uint32_t n = floatBitsToUint(cells[cell].x);
            if (goals[cell] > n)
                refinements.push_back({cell, n, goals[cell] - n});
        }
    }

    // One readback per checkpoint, after all writers have finished. The last
    // pass also supplies the progress estimate when training is fixed.
    void MeasureCache(const float4* cells, ProbeBakeSettings const& settings)
    {
        bool pilot = stage == TrainCache;
        bool partial = pilot && batch.firstSample < batch.totalSamples;
        if (batch.origins && pilot && !partial)
            demand.resize(batch.cacheSlots);
        refinements.clear();
        // A zero user limit leaves only the sample counter's representable range.
        uint32_t cap = settings.maxCellSamples ? settings.maxCellSamples : UINT32_MAX;
        bool byError = debug.targetCacheRSE > 0;
        uint64_t remaining = byError ? 0 : uint64_t(trainingSamples) * validProbes - debug.trainingPaths;
        uint64_t measured = 0, requested = 0;
        // Match FindSurface. A low RSE from sparse cells alone is not a
        // usable cache, especially with five separate sun directions.
        uint32_t minimum = batch.sun ? 160u : 32u;
        debug.hasUsableEstimate = false;
        double errorSum = 0;
        for (uint32_t i = 0; i < batch.cacheSlots; ++i)
        {
            auto cell = cells[i];
            uint32_t n = floatBitsToUint(cell.x);
            if (!n)
                continue;
            if (pilot && !demand.empty())
                demand[i] = n;
            if (cell.y >= 0 && std::isfinite(cell.y))
            {
                uint32_t weight = pilot ? n : demand[i];
                errorSum += double(weight) * cell.y;
                measured += weight;
                debug.hasUsableEstimate |= n >= minimum;
            }
            if (batch.perProbe || partial || (!byError && !remaining) || !batch.origins || n >= cap)
                continue;

            // Give sparse cells a chance to reach the lookup threshold and
            // explore dark cells even before their first nonzero observation.
            uint32_t goal = minimum;
            if (cell.y < 0)
                goal = std::max(minimum, 256u);
            else
            {
                // Match the displayed relative error in target mode. The fixed
                // budget heuristic retains its absolute floor for dark cells.
                double ratio = byError ? double(cell.y) / settings.targetCacheRSE :
                    double(cell.y) * cell.z / (settings.targetCacheRSE * double(cell.z) + .0001);
                if (ratio > 1)
                    goal = std::max(goal, uint32_t(std::min(double(cap), std::ceil(n * ratio * ratio))));
            }
            if (goal <= n)
                continue;
            // Limit growth per round so that a single outlier cannot spend the
            // entire budget. Round short requests up to a wave where possible.
            uint32_t extra = uint32_t(std::min<uint64_t>({cap - n, std::max(64u, goal - n), std::max<uint64_t>(64, 3ull * n)}));
            refinements.push_back({i, n, extra});
            requested += extra;
        }
        debug.cacheRSE = measured ? float(errorSum / measured) : -1.f;
        if (partial)
        {
            batch.mode = Batch::Train;
            return;
        }
        if (batch.perProbe)
            MeasureProbes(cells, minimum, cap);
        if (debug.ReachedTarget() || refinements.empty())
        {
            StartLighting();
            return;
        }
        // When oversubscribed, favor frequently queried cells. Carry fractions
        // across cells so many small requests cannot overrun the global budget.
        if (!byError && requested > remaining)
        {
            auto priority = [&](const Refinement& r)
            {
                return r.count * std::sqrt(double(demand[r.cell]));
            };
            double total = 0;
            for (auto& r : refinements)
                total += priority(r);
            double carry = .5;
            for (auto& r : refinements)
            {
                double quota = std::min(double(r.count), priority(r) * double(remaining) / total);
                carry += quota;
                r.count = uint32_t(carry);
                carry -= r.count;
            }
        }
        stage = RefineCache;
        batch.mode = Batch::Refine;
        cursor = 0;
    }

    void NextStage(bool adaptive)
    {
        cursor = 0;
        if (!moved.empty())
        {
            stage = stage == Base ? MoveBase : MoveFine;
            work.swap(moved);
            moved.clear();
            return;
        }
        if (adaptive && (stage == Base || stage == MoveBase || stage == Pilot))
        {
            if (stage != Pilot && batch.totalSamples >= 256 && placement.canRefine)
            {
                stage = Pilot;
                beforePilot = batch;
                batch.mode = Batch::Pilot;
                batch.totalSamples = 256;
                batch.seed ^= 0xad23b91u;
                batch.sun = batch.prt = 0;
                for (uint32_t i = 0; i < asset.cells.size(); i++)
                    positions.push_back(WorldPosition(float3(asset.BaseCellPosition(i)) + .5f));
                work.clear();
                for (uint32_t i = 0; i < positions.size(); i++)
                    work.push_back(i);
                pilot.resize(positions.size());
                pilotBlock.resize(positions.size(), float3(0));
                return;
            }
            if (stage == Pilot)
            {
                batch = beforePilot;
                positions.resize(asset.BaseCount());
            }
        }
        if (!adaptive)
        {
            StartLighting();
            return;
        }
        placementMode = batch.mode;
        batch.mode = Batch::Cells;
        cellScores.resize(asset.bricks.empty() ? asset.cells.size() : (asset.bricks.size() - firstBrick) * 27);
        asset.cellVisibility.resize(asset.cells.size() + asset.bricks.size() * 27);
    }

    void FinishCells()
    {
        cursor = 0;
        batch.mode = placementMode;
        bool fine = !asset.bricks.empty();
        uint32_t previousBricks = uint32_t(asset.bricks.size());
        uint32_t previousCount = uint32_t(positions.size());
        bool refine = placement.canRefine &&
            (!fine || (firstBrick == 0 && (asset.bakeOptions & FProbeVolume::SecondLevel)));
        if (refine)
        {
            if (fine) secondStart = previousCount;
            if (!Subdivide(fine))
            {
                layoutError = "Subdivision exceeds the 1 GiB FAPV file limit. Increase spacing or reduce local detail.";
                return;
            }
            LOG(ProbeBake, LogInfo, "{}x subdivision added {} bricks and {} unique probes",
                fine ? 9 : 3, asset.bricks.size() - previousBricks, positions.size() - previousCount);
        }
        auto const& indices = fine ? asset.children : asset.cells;
        for (size_t i = 0; i < cellScores.size(); ++i)
        {
            if (refine && indices[i] != ~0u) continue;
            ++debug.leafCells;
            if (cellScores[i] == 9) ++debug.uncoveredCells;
            else if (cellScores[i]) ++debug.disagreeingCells;
        }
        pilot = Vector<PilotEstimate>(GLOBAL_ALLOC);
        pilotBlock = Vector<float3>(GLOBAL_ALLOC);
        if (positions.size() > previousCount)
        {
            firstBrick = previousBricks;
            work.clear();
            for (uint32_t i = previousCount; i < positions.size(); ++i)
                work.push_back(i);
            stage = Fine;
            return;
        }
        cellScores = Vector<uint8_t>(GLOBAL_ALLOC);
        // All levels and relocations are final. Resolve disagreements before
        // the receiver guide asks for the exact same weights as shading.
        FinalizePositions();
        faces = ProbeVisibility::FindDisputes(asset);
        surfaceQueries = ProbeVisibility::FindSurfaces(asset);
        debug.disputedQuadrants = uint32_t(faces.size());
        debug.surfaceCells = uint32_t(surfaceQueries.size());
        if (faces.empty() && surfaceQueries.empty())
        {
            StartLighting();
            return;
        }
        flips.resize(asset.cellVisibility.size(), ProbeVisibility::FaceMasks{});
        if (!surfaceQueries.empty()) surfaceMasks.resize(asset.cellVisibility.size(), ProbeVisibility::SurfaceMasks{});
        stage = Faces;
        batch.mode = surfaceQueries.empty() ? Batch::Faces : Batch::Surfaces;
    }

    // A probe writes its SH and summary exactly once at retirement. Addresses
    // are indexed by the original task, independent of the compacted list order.
    void Pack(uint32_t id, float4 const* src)
    {
        float4 metrics = src[columns * 9], result = src[columns * 9 + 1];
        if (layoutReady)
        {
            debug.receiverProbes += result.y > 0;
            debug.receiverHits += uint32_t(result.y);
        }
        float scale = 4 * pi<float>() / metrics.w;
        cacheHits += uint32_t(metrics.x);
        if (debug.targetGatherRSE > 0)
        {
            if (result.z > 0)
                ++debug.gatherConverged;
            else
                ++debug.gatherLimited;
        }
        if (batch.debug)
        {
            auto& d = debug.probes[id];
            d.samples = uint32_t(metrics.w);
            if (batch.cacheSlots)
                d.reuse = metrics.x / metrics.w;
            if (metrics.z > 0)
                d.cacheError = metrics.y / metrics.z;
            d.gatherError = result.x;
        }
        for (uint32_t col = 0; col < columns; col++)
        {
            auto* dst = col == 0 ? asset.probes[id].rgb
                : col <= 4       ? asset.transfer[id].bounce[col - 1]
                                 : asset.sun[id].response[col - 5];
            for (int k = 0; k < 9; k++)
            {
                float4 v = src[9 * col + k] * scale;
                if (col == 0 && batch.prt)
                    asset.transfer[id].sky[k] = packHalf1x16(v.w);
                v *= k == 0 ? 1.f : k < 4 ? 2.f / 3.f : .25f;
                for (int c = 0; c < 3; c++)
                    dst[3 * k + c] = packHalf1x16(v[c]);
            }
        }
    }
};

ProbeBake::ProbeBake(Execution execution) : execution(execution) {}
ProbeBake::~ProbeBake() { Cancel(); }

ProbeBaseStats ProbeBaseLayout(ProbeBakeSettings const& input)
{
    FProbeVolume field;
    field.grid = input.grid;
    ProbeSubdivision::Plan plan;
    String error;
    if (!plan.Place(input, field, error)) return {};
    return {field.BaseCount(), field.BaseCellCount(), field.CoarseTileCount()};
}

bool ProbeBake::Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                      ProbeBakeSettings const& input, String& error)
{
    CheckBakeMeshLOD(scene);
    Cancel();
    error.clear();
    if (!scene.FixedTextureMipReady())
    {
        error = scene.FixedTextureBudgetError();
        if (error.empty()) error = "The selected material mip must finish streaming before the probe bake can begin.";
        return false;
    }
    uint32_t count = scene.GetInstanceCount();
    if (!device.Get()->GetCapabilities().raytracingInline || !scene.GetTLAS())
    {
        error = "Baking requires inline ray tracing and a scene acceleration structure.";
        return false;
    }
    if (!count || !scene.GetLightCount() || !input.grid.ValidBounds() || !input.samples || input.samples > (1u << 20) ||
        !(input.targetGatherRSE >= 0 && input.targetGatherRSE <= 1) ||
        (input.targetGatherRSE > 0 && (input.maxGatherSamples < input.samples || input.maxGatherSamples > (1u << 20))) ||
        input.trainingSamples > (1u << 20) || !input.initialTrainingSamples || input.initialTrainingSamples > (1u << 20) ||
        input.maxCellSamples > (1u << 20) ||
        !(input.targetCacheRSE > 0 && input.targetCacheRSE <= 1) || input.requiredConvergence > 100 ||
        !std::isfinite(input.absoluteTrainingTolerance) || input.absoluteTrainingTolerance < 0 ||
        (input.adaptive && (input.subdivisionLevels < 1 || input.subdivisionLevels > 2)) || !input.batchSize ||
        input.batchSize > 64 || input.bounces > 16 ||
        (input.guide != ProbeGuide::Uniform && input.guide != ProbeGuide::Transport &&
         input.guide != ProbeGuide::Relit && input.guide != ProbeGuide::Receiver) ||
        (input.lightSamplerMode != LightSampler::BVH && input.lightSamplerMode != LightSampler::Uniform) ||
        (!input.contributors.empty() && input.contributors.size() != count))
    {
        error = "Invalid probe grid, sample budget or scene contributors.";
        return false;
    }

    settings = input;
    settings.contributors = {};
    settings.regions = {};
    // The legacy static stop only examines fixed-light RGB. The gather RSE
    // controller observes every transfer column, including sky visibility.
    if (settings.precomputeRadianceTransfer || settings.targetGatherRSE > 0)
        settings.adaptiveSampling = false;
    source = &scene;
    key = scene.GetBakeSourceKey();
    state = ConstructUnique<State>(GLOBAL_ALLOC);
    auto& s = *state;
    auto& v = s.asset;
    v.grid = input.grid;
    v.paths = input.targetGatherRSE > 0 ? input.maxGatherSamples : input.samples;
    if (!settings.precomputeRadianceTransfer || v.paths <= 64) settings.guide = ProbeGuide::Uniform;
    s.debug.targetGatherRSE = input.targetGatherRSE;
    v.bounces = input.bounces;
    settings.surfaceCache = input.surfaceCache && input.bounces > 0;
    if (settings.surfaceCache && input.adaptiveTraining && input.stopAtCacheRSE)
    {
        s.debug.targetCacheRSE = input.targetCacheRSE;
        s.debug.convergence.requiredPercent = input.requiredConvergence;
        if (input.requiredConvergence)
            s.debug.absoluteTrainingTolerance = input.absoluteTrainingTolerance;
        s.initialSamples = input.initialTrainingSamples;
    }
    else if (settings.surfaceCache)
    {
        s.trainingSamples = input.trainingSamples ? input.trainingSamples :
            ProbeBakeSettings::AutoTrainingSamples(input.samples);
        s.initialSamples = input.adaptiveTraining ? std::min(input.initialTrainingSamples, s.trainingSamples) :
            s.trainingSamples;
    }
    bool lightBVH = input.lightSamplerMode == LightSampler::BVH;
    v.bakeOptions = (lightBVH ? FProbeVolume::LightBVH : 0u) |
        (settings.surfaceCache ? FProbeVolume::SurfaceCache : 0u) |
        (input.adaptive ? FProbeVolume::AdaptiveLayout : 0u) |
        (settings.adaptiveSampling ? FProbeVolume::AdaptiveSamples : 0u) |
        (input.adaptive && input.subdivisionLevels == 2 ? FProbeVolume::SecondLevel : 0u);
    if (!s.placement.Place(input, v, error))
    {
        Cancel();
        return false;
    }
    uint32_t base = v.BaseCount();
    if (!(input.sunHalfArc >= 0 && input.sunHalfArc < 180) ||
        (input.sunHalfArc && !input.precomputeRadianceTransfer))
    {
        error = "Invalid sun trajectory.";
        Cancel();
        return false;
    }
    if (!s.placement.Measure(input, v, error))
    {
        Cancel();
        return false;
    }
    s.batch = {0, 0, input.samples, input.bounces, input.seed, 0, 0, input.precomputeRadianceTransfer};
    s.batch.lightBVH = lightBVH;
    s.batch.perProbe = s.debug.convergence.requiredPercent != 0;
    s.batch.origins = (s.debug.targetCacheRSE > 0 || s.initialSamples < s.trainingSamples) ? 4u : 0u;
    if (input.sunHalfArc)
    {
        for (uint32_t i = 1; i < scene.GetLightCount(); i++)
        {
            auto light = scene.GetLight(i);
            if ((light.flags & kGSLightTypeMask) != kGSLightTypeDirectional ||
                (light.flags & to_integer(GSLightFlagsBits::FixedProbeLight)))
                continue;
            if (s.batch.sun || !(length(light.direction) > 0))
            {
                error = "Choose one visible directional light or HDRI Sun for sun transfer.";
                Cancel();
                return false;
            }
            s.batch.sun = i;
            v.sunCenter = normalize(light.direction);
            if (light.flags & to_integer(GSLightFlagsBits::EnvironmentSun))
            {
                float3 tangent{-v.sunCenter.z, 0, v.sunCenter.x};
                if (length(tangent) < .001f)
                {
                    error = "An overhead HDRI sun has no azimuth arc. Set Sun half arc to zero.";
                    Cancel();
                    return false;
                }
                v.bakeOptions |= FProbeVolume::SunAzimuth;
                s.batch.prt = 2;
                v.sunTangent = normalize(tangent);
            }
            else
            {
                float3 axis = abs(v.sunCenter.x) < .9f ? float3(1, 0, 0) : float3(0, 0, 1);
                v.sunTangent = normalize(axis - v.sunCenter * dot(axis, v.sunCenter));
            }
            v.sunHalfArc = radians(input.sunHalfArc);
            s.batch.center = v.sunCenter;
            s.batch.tangent = v.sunTangent;
        }
        if (!s.batch.sun)
        {
            error = "Sun transfer needs a visible GI directional light or an extracted HDRI Sun.";
            Cancel();
            return false;
        }
    }
    s.columns = s.batch.sun ? 10 : input.precomputeRadianceTransfer ? 5 : 1;
    s.step = v.grid.Step();
    for (float y : {-1.f, 1.f})
        for (float z : {-1.f, 1.f})
            s.range = std::max(s.range, 1.5f * length(v.grid.axes * (s.step * float3(1, y, z))));
    const float3 faceSpacing = s.step * v.grid.FaceDistances();
    s.clearance = .12f * std::min({faceSpacing.x, faceSpacing.y, faceSpacing.z});
    if (!std::isfinite(s.range) || s.clearance <= 0)
    {
        error = "Invalid world-space probe spacing.";
        Cancel();
        return false;
    }
    for (uint32_t i = 0; i < base; i++)
        s.positions.push_back(s.WorldPosition(float3(v.sparse->vertices[i])));
    if (settings.surfaceCache)
    {
        // Target half a fine step. Limit the number of cells spanning coverage
        // to keep samples per cell useful even at the highest subdivision level.
        float scale = input.adaptive ? (input.subdivisionLevels == 2 ? 9.f : 3.f) : 1.f;
        float cell = std::max(.5f * std::min({s.step.x, s.step.y, s.step.z}) / scale,
                              length(s.placement.coveredExtent) / 128.f);
        s.batch.invCellSize = 1.f / cell;
        s.batch.cacheSlots = 1u << 19;
    }
    s.batch.debug = !input.collectDebug ? 0u : (settings.surfaceCache && input.retainSurfaces ? 2u : 1u);
    s.batch.stride = 9 * s.columns + uint32_t(settings.surfaceCache);
    if (input.visibility || input.adaptive)
    {
        s.batch.mode = Batch::Geometry;
        s.batch.stride = std::max(64u, s.batch.stride);
        s.batch.halfArc = s.range;
        v.cells.assign(v.BaseCellCount(), ~0u);
        if (s.placement.canRefine)
        {
            // Relightable fields need sky coverage even when baked under a black sky.
            uint32_t stride = 64;
            bool skyLighting = input.precomputeRadianceTransfer;
            for (uint32_t i = 0; !skyLighting && i < scene.GetLightCount(); ++i)
            {
                auto light = scene.GetLight(i);
                skyLighting = (i == 0 || (light.flags & kGSLightTypeMask) == kGSLightTypeDirectional) &&
                    light.power > 0 && any(greaterThan(light.color, float3(0)));
            }
            if (skyLighting)
            {
                s.batch.skyLips = stride;
                stride += 2 * 64;
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                auto instance = scene.GetInstance(i);
                if (!Contributes(input.contributors, i, scene) || instance.materialIndex >= scene.GetMaterialCount())
                    continue;
                if (!any(greaterThan(scene.GetMaterial(instance.materialIndex).emissiveFactor, float3(0))))
                    continue;
                s.batch.emissiveReceivers = stride;
                stride += 64;
                break;
            }
            if (stride > 64)
            {
                s.batch.mode = Batch::Placement;
                s.batch.stride = stride;
                s.worldToGrid = inverse(v.grid.axes);
                s.receiverScores.assign(v.cells.size(), float2(0));
            }
        }
        s.visibility.resize(base);
        for (uint32_t i = 0; i < base; i++)
            s.work.push_back(i);
    }
    else
        s.StartLighting();
    BuildGraph(device, cache, jobs, scene, input.contributors);
    return true;
}

bool ProbeBake::BeginReflection(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs,
                                GPUScene& scene, float3 origin, uint32_t width, uint32_t samples,
                                Span<const uint32_t> contributors, String& error)
{
    CheckBakeMeshLOD(scene);
    Cancel();
    error.clear();
    if (!device.Get()->GetCapabilities().raytracingInline || !scene.GetTLAS() || !scene.GetInstanceCount() ||
        !scene.GetLightCount() || !scene.FixedTextureMipReady())
    {
        error = "Reflection baking requires a ready scene, fixed texture residency and inline ray tracing.";
        return false;
    }
    if (width < 16 || width > 1024 || (width & (width - 1)) || !samples || samples > 4096 ||
        !std::isfinite(length(origin)) || (!contributors.empty() && contributors.size() != scene.GetInstanceCount()))
    {
        error = "Invalid reflection capture dimensions, origin, samples or contributor mask.";
        return false;
    }
    source = &scene;
    key = scene.GetBakeSourceKey();
    settings = {.guide = ProbeGuide::Uniform, .surfaceCache = false};
    state = ConstructUnique<State>(GLOBAL_ALLOC);
    auto& s = *state;
    s.stage = State::Lighting;
    s.batch.mode = Batch::Reflection;
    s.batch.bounces = 3;
    s.batch.totalSamples = samples;
    s.batch.lightBVH = 1;
    s.batch.center = origin;
    s.batch.stride = 1;
    s.reflectionPixels = 6u * width * width;
    s.reflection.Initialize(RHIResourceFormat::R32G32B32A32SignedFloat, RHITextureDimension::ECube, width, width, 1, 1,
                            6);
    s.reflection.bytes.resize(s.reflection.GetSize(), 0);
    BuildGraph(device, cache, jobs, scene, contributors);
    return true;
}

void ProbeBake::BuildGraph(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs,
                           GPUScene& scene, Span<const uint32_t> contributors)
{
    auto& s = *state;
    uint32_t count = scene.GetInstanceCount();
    bool lightBVH = s.batch.lightBVH != 0;
    const bool async = execution == Execution::Async;
    const uint32_t slots = async ? kInFlight : 1;
    if (async)
    {
        s.queues = {device->GetDeviceQueue(RHIDeviceQueueType::Graphics),
                    device->GetDeviceQueue(RHIDeviceQueueType::Compute)};
        s.queueCount = s.queues[0] == s.queues[1] ? 1u : 2u;
        for (auto& slot : s.submissions)
            for (uint32_t i = 0; i < s.queueCount; ++i)
            {
                slot.fences[i] = device->CreateFence();
                slot.handles[i] = slot.fences[i].Get();
            }
    }
    RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache,
                      .headlessFramesInFlight = slots};
    graph = ConstructUnique<Renderer>(GLOBAL_ALLOC, desc, device, RHIDeviceHandle<RHISwapchain>{}, jobs, GLOBAL_ALLOC);
    auto* r = graph.get();
    r->BeginSetup();
    auto gpu = CreateGPUSceneRendererResources(r, &scene);
    BuildGPUSceneUpdatePass(r, gpu);
    BuildGPUSceneAccelerationStructureUpdatePass(r, gpu);
    auto ubo = r->CreateResource(
        "Probe scene constants",
        RHIBufferDesc{.usage = RHIBufferUsageBits::UniformBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = sizeof(RendererUBO)});
    // GPUScene sorts directionals immediately after the sky. Only fixed directionals
    // need the distant tree. The placement pilot temporarily treats the sun as fixed.
    uint32_t directionalCount = 0;
    while (directionalCount + 1 < scene.GetLightCount() &&
           (scene.GetLight(directionalCount + 1).flags & kGSLightTypeMask) == kGSLightTypeDirectional)
        ++directionalCount;
    r->CreatePass(
        "Probe scene update", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, ubo); },
        [=, this](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            RendererUBO globals{};
            gpu.scene->UpdateUBO(globals);
            if (directionalCount <= uint32_t(state->batch.sun != 0))
                globals.lightBVHDistantNodes = {};
            cmd->UpdateBuffer(r->DerefResource(ubo).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(globals)));
        });
    if (lightBVH)
        BuildGPUSceneLightBVHRefitPasses(r, gpu, ubo);
    // The prefix remains a nonzero contributor mask for all bake kernels.
    // Placement and receiver guiding also use it to locate shared LOD0 shell tables.
    Vector<uint32_t> contributorData(count, 0u, GLOBAL_ALLOC);
    HashMap<uint32_t, uint32_t> offsets(GLOBAL_ALLOC);
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!Contributes(contributors, i, scene)) continue;
        auto slot = scene.GetInstance(i).resourceIndex;
        auto [entry, inserted] = offsets.try_emplace(slot, ~0u);
        if (inserted && s.batch.mode != Batch::Reflection)
        {
            if (auto topology = scene.MeshTopology({slot, 0u}))
            {
                auto& words = topology->words;
                CHECK(contributorData.size() + words.size() < UINT32_MAX);
                entry->second = uint32_t(contributorData.size());
                contributorData.insert(contributorData.end(), words.begin(), words.end());
            }
        }
        contributorData[i] = entry->second;
    }
    auto mask = r->CreateResource("Probe contributors",
                                  RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                             .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                             .coherent = true},
                                                .usage = RHIBufferUsageBits::StorageBuffer,
                                                .size = contributorData.size() * sizeof(uint32_t)});
    auto capacity = s.batch.origins || settings.adaptive ? chunk :
        std::min(chunk, s.batch.mode == Batch::Reflection ? s.reflectionPixels : s.asset.BaseCount());
    // Cells address eight corners per group. Each cache dispatch has its own task range.
    s.taskStride = capacity * std::max(settings.adaptive ? 8u : 1u, settings.surfaceCache ? kDispatches : 1u);
    tasks = r->CreatePersistentResource("Probe trace tasks",
                                        RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                                   .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                                   .coherent = true},
                                                      .usage = RHIBufferUsageBits::StorageBuffer,
                                                      .size = slots * s.taskStride * sizeof(Task)});
    // Scratch persists across submissions, bounded by a single chunk.
    // SH, cache metrics, two moments and one DC mean per transfer column.
    // A guided task appends 64 second-moment sums and 72 CDF entries (IProbeGuide.h).
    const bool receiver = settings.guide == ProbeGuide::Receiver;
    if (receiver)
    {
        RHIBufferDesc upload{.resource = {.heap = RHIDeviceHeapType::Upload,
                                          .hostAccess = RHIResourceHostAccess::WriteOnly, .coherent = true},
                             .usage = RHIBufferUsageBits::StorageBuffer, .size = sizeof(uint64_t),
                             .alignment = alignof(uint64_t), .deviceAddressTable = true};
        s.receiverAddress = r->CreatePersistentResource("Probe receiver address", upload);
        upload.deviceAddressTable = false;
        upload.size = sizeof(GSProbeVolume);
        s.receiverVolume = r->CreatePersistentResource("Probe receiver volume", upload);
    }
    const uint32_t guideStride = settings.guide == ProbeGuide::Uniform ? 0 : 16 + 18 + (receiver ? 17 : 0);
    auto accumulator =
        r->CreatePersistentResource("Probe accumulation",
                                    RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer,
                                                  .size = capacity * (10 * s.columns + 3 + guideStride) * sizeof(float4)});
    const bool adaptiveGather = settings.adaptiveSampling || settings.targetGatherRSE > 0;
    auto gathering = [this] { return state->stage == State::Lighting; };
    auto queue = CreateBakeQueue(r, adaptiveGather ? capacity : 0u, gathering);
    // Per-probe stopping reads each cell's RGB variance and signed mean columns
    // after a complete round. The pilot reuses the same buffer for its 64 hits.
    uint32_t measureStride = s.batch.perProbe ? 2 + s.columns : 1;
    uint32_t checkpointSize = (s.batch.debug || s.batch.origins) ? s.batch.cacheSlots * measureStride : 0u;
    // Only independent spatial ranges need two result slots. Cache checkpoints
    // and lighting chunks own the entire readback until the CPU consumes them.
    s.resultStride = capacity * std::max(s.batch.stride, s.batch.perProbe ? 64u : 1u);
    const auto results = std::max({slots * s.resultStride, capacity * (9 * s.columns + 2), checkpointSize});
    readback = r->CreatePersistentResource(
        "Probe batch SH",
        RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                   .hostAccess = RHIResourceHostAccess::ReadWrite,
                                   .coherent = true},
                      .usage = RHIBufferUsageBits::StorageBuffer,
                      .size = results * sizeof(float4)});
    // Tag, count, signed RGB sums, optional moment/hits and four float4 hit records.
    uint32_t cacheStride = 2 + 3 * s.columns + std::max(s.batch.debug, uint32_t(s.batch.origins != 0)) +
        4 * s.batch.origins + 2 * s.batch.perProbe;
    auto surfaceCache = CreateBakeSurfaceCache(r, s.batch.cacheSlots, cacheStride);
    auto sampler = r->CreateSampler(MakeTextureSamplerDesc(RendererConfig{}));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto lut = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    constexpr auto stage = RHIPipelineStageBits::ComputeShader;
    auto bindCommon = [=, this](PassHandle pass, Renderer* r, const char* shader)
    {
        r->MakePassUncullable(pass);
        r->BindShader(pass, RHIShaderStageBits::Compute, "main", r->GetApplication()->ResolveRelativePathBase(shader));
        BindBakeScene(r, pass, gpu, ubo);
        r->BindBufferStorageRead(pass, tasks, stage, "tasks");
        r->BindBufferStorageRead(pass, mask, stage, "contributors");
        r->BindDescriptorSetRead(pass, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
        r->BindTextureSampler(pass, sampler, "gTexSampler");
        r->BindTextureSampler(pass, lut, "gLutSampler");
        r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Batch));
    };
    auto runRange = [this, gpu, surfaceCache, accumulator, queue](PassHandle pass, Renderer* r, RHICommandList* cmd,
                                                                  uint32_t begin, uint32_t end)
    {
        if (begin >= end)
            return;
        r->CmdSetPipeline(pass, cmd);
        r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
        constexpr auto compute = RHIPipelineStageBits::ComputeShader;
        constexpr auto rw = RHIResourceAccessBits::ShaderRead | RHIResourceAccessBits::ShaderWrite;
        constexpr auto indirect = RHIPipelineStageBits::DrawIndirect;
        constexpr auto access = rw | RHIResourceAccessBits::IndirectCommandRead;
        auto* args = r->DerefResource(queue).Get<RHIBuffer*>();
        for (uint32_t i = begin; i < end; ++i)
        {
            auto& dispatch = state->dispatches[i];
            bool compact = dispatch.params.queueStride != 0;
            if (i > begin)
            {
                cmd->BeginTransition();
                auto sync = [&](ResourceHandle buffer)
                {
                    cmd->SetBufferTransition(
                        r->DerefResource(buffer).Get<RHIBuffer*>(),
                        {.srcAccess = rw, .dstAccess = rw, .srcStage = compute, .dstStage = compute});
                };
                if (dispatch.params.cacheSlots)
                    sync(surfaceCache);
                if (state->stage == State::Lighting)
                    sync(accumulator);
                if (compact)
                    cmd->SetBufferTransition(args,
                                             {.srcAccess = access,
                                              .dstAccess = access,
                                              .srcStage = compute | indirect,
                                              .dstStage = compute | indirect});
                cmd->EndTransition();
            }
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, dispatch.params);
            if (compact && i)
                cmd->DispatchIndirect(args, (i - 1) * sizeof(uint3));
            else
                cmd->Dispatch(dispatch.groups, 1, 1);
        }
    };

    if (s.batch.mode == Batch::Reflection)
    {
        r->CreatePass(
            "Capture reflection probe", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r)
            {
                bindCommon(pass, r, "Data/Shaders/ECSProbeTrace_Reflection.spv");
                r->BindBufferUnordered(pass, readback, stage, "probeSums");
                r->BindBufferUnordered(pass, accumulator, stage, "probeAccum");
            },
            [=](PassHandle pass, Renderer* r, RHICommandList* cmd) { runRange(pass, r, cmd, 0, state->dispatchCount); });
    }
    else
    {
        const bool guided = settings.guide != ProbeGuide::Uniform;
        auto guideStop = [](uint32_t total)
        { return total > 4096 ? 4096u : total > 1024 ? 1024u : total > 256 ? 256u : 64u; };

        if (s.batch.mode == Batch::Geometry || s.batch.mode == Batch::Placement)
        {
            r->CreatePass(
                "Probe placement", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle pass, Renderer* r)
                {
                    bindCommon(pass, r, "Data/Shaders/ECSProbeTrace_Setup.spv");
                    r->BindBufferUnordered(pass, readback, stage, "probeSums");
                },
                [=, this](PassHandle pass, Renderer* r, RHICommandList* cmd)
                {
                    if (!state->dispatchCount)
                        return;
                    auto m = state->dispatches[0].params.mode;
                    if (m == Batch::Geometry || m == Batch::Placement || m == Batch::Cells ||
                        m == Batch::Faces || m == Batch::Surfaces)
                        runRange(pass, r, cmd, 0, state->dispatchCount);
                });
        }
        if (s.batch.cacheSlots)
        {
            r->CreatePass(
                "Probe surface cache", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle pass, Renderer* r)
                {
                    bindCommon(pass, r, "Data/Shaders/ECSProbeTrace_Cache.spv");
                    r->BindBufferUnordered(pass, surfaceCache, stage, "surfaceCache");
                    r->BindBufferUnordered(pass, readback, stage, "probeSums");
                },
                [=, this](PassHandle pass, Renderer* r, RHICommandList* cmd)
                {
                    if (!state->dispatchCount)
                        return;
                    auto m = state->dispatches[0].params.mode;
                    if (m == Batch::Train || m == Batch::Refine || m == Batch::Survey || m == Batch::Measure ||
                        m == Batch::Snapshot)
                        runRange(pass, r, cmd, 0, state->dispatchCount);
                });
        }
        if (receiver)
        {
            r->CreatePass(
                "Probe receiver survey", RHIDeviceQueueType::Graphics, 0,
                [=, this](PassHandle pass, Renderer* r)
                {
                    bindCommon(pass, r, "Data/Shaders/ECSProbeTrace_Receiver.spv");
                    r->BindBufferStorageRead(pass, state->receiverAddress, stage, "spatial");
                    r->BindBufferStorageRead(pass, state->receiverVolume, stage, "receiverVolume");
                    r->BindBufferUnordered(pass, accumulator, stage, "probeAccum");
                },
                [this, gpu](PassHandle pass, Renderer* r, RHICommandList* cmd)
                {
                    if (!state->dispatchCount || state->stage != State::Lighting ||
                        state->dispatches[0].params.firstSample != 0)
                        return;
                    r->CmdSetPipeline(pass, cmd);
                    r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
                    r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, state->dispatches[0].params);
                    cmd->Dispatch(state->dispatches[0].groups, 1, 1);
                });
        }
        auto bindGather = [=](PassHandle pass, Renderer* r, const char* shader)
        {
            bindCommon(pass, r, shader);
            r->BindBufferUnordered(pass, surfaceCache, stage, "surfaceCache");
            r->BindBufferUnordered(pass, readback, stage, "probeSums");
            r->BindBufferUnordered(pass, accumulator, stage, "probeAccum");
            r->BindBufferUnordered(pass, queue, stage, "gatherQueue");
            if (adaptiveGather)
                r->BindBufferIndirectRead(pass, queue);
        };
        if (guided)
        {
            const char* trainShader = settings.guide == ProbeGuide::Transport ?
                "Data/Shaders/ECSProbeTrace_Transport.spv" :
                "Data/Shaders/ECSProbeTrace_Relit.spv";
            r->CreatePass(
                "Train probe guide", RHIDeviceQueueType::Graphics, 0,
                [=](PassHandle pass, Renderer* r) { bindGather(pass, r, trainShader); },
                [=, this](PassHandle pass, Renderer* r, RHICommandList* cmd)
                {
                    if (!state->dispatchCount || state->stage != State::Lighting)
                        return;
                    uint32_t last = guideStop(state->dispatches[0].params.totalSamples);
                    uint32_t end = 0;
                    while (end < state->dispatchCount && state->dispatches[end].params.firstSample < last)
                        ++end;
                    runRange(pass, r, cmd, 0, end);
                });
        }
        r->CreatePass(
            "Gather diffuse probes", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r)
            { bindGather(pass, r, guided ? "Data/Shaders/ECSProbeTrace_Guide.spv" : "Data/Shaders/ECSProbeTrace.spv"); },
            [=, this](PassHandle pass, Renderer* r, RHICommandList* cmd)
            {
                if (!state->dispatchCount || (state->stage != State::Lighting && state->stage != State::Pilot))
                    return;
                uint32_t begin = 0;
                if (guided && state->stage == State::Lighting)
                {
                    uint32_t last = guideStop(state->dispatches[0].params.totalSamples);
                    while (begin < state->dispatchCount && state->dispatches[begin].params.firstSample < last)
                        ++begin;
                }
                runRange(pass, r, cmd, begin, state->dispatchCount);
            });
    }
    if (adaptiveGather)
        s.commandReadback = ReadBakeCounts(r, queue, gathering);
    s.jobs = jobs;
    s.setup = r->EndSetup(!async || !jobs->GetWorkerCount());
    auto* enabled = r->DerefResource(mask).Get<RHIBuffer*>()->Map<uint32_t>();
    std::copy(contributorData.begin(), contributorData.end(), enabled);
}

bool ProbeBake::Advance(GPUScene& scene, String& error)
{
    if (!Active() || source != &scene || key != scene.GetBakeSourceKey())
    {
        error = "Probe bake cancelled because the source scene changed.";
        Cancel();
        return false;
    }
    if (auto reason = scene.FixedTextureBudgetError(); !reason.empty())
    {
        error = std::move(reason);
        Cancel();
        return false;
    }
    auto& s = *state;
    if (!s.setup.IsEmpty())
        return true;
    // A zero-timeout poll covers both the shader writes and any cross-queue
    // handoff. Never map the slot or reset its command pool before it signals.
    while (s.pending)
    {
        auto& slot = s.submissions[s.head];
        if (!graph->GetDevice()->WaitForFences(s.Fences(slot), true, 0))
            break;
        Consume(slot);
        s.head = (s.head + 1) % kInFlight;
        --s.pending;
    }
    while (!s.layoutError && !Complete() && s.CanSubmit())
    {
        if (s.stage == State::Lighting && s.receiverAddress != kInvalidHandle && !s.layoutReady &&
            !s.UploadReceiverLayout(graph.get(), error))
        {
            Cancel();
            return false;
        }
        uint32_t index = (s.head + s.pending) % kInFlight;
        auto& slot = s.submissions[index];
        if (!Submit(slot, index))
            break;
        if (execution == Execution::Blocking)
        {
            graph->WaitForFrame();
            Consume(slot);
            break;
        }
        ++s.pending;
    }
    if (s.layoutError)
    {
        error = s.layoutError;
        Cancel();
        return false;
    }
    return true;
}

bool ProbeBake::Submit(Submission& slot, uint32_t index)
{
    auto& s = *state;
    auto& b = s.batch;
    slot.mode = b.mode;
    slot.paths = slot.groups = slot.resultBase = 0;
    slot.checkpoint = true;
    uint32_t taskBase = index * s.taskStride;
    auto* list = graph->DerefResource(tasks).Get<RHIBuffer*>()->Map<Task>() + taskBase;
    s.dispatchCount = 0;
    if (b.mode == Batch::Train || b.mode == Batch::Refine)
    {
        s.ScheduleTraining(list, settings, slot);
        if (!s.dispatchCount)
            return false; // A zero-sized refinement round advanced to Measure.
        slot.checkpoint = b.mode != slot.mode || (b.mode == Batch::Train && b.firstSample == b.totalSamples);
    }
    else if (s.stage == State::Lighting)
    {
        // A whole chunk shares one stable, read-only task list. Its last
        // dispatch must retire before another chunk reuses the accumulator.
        if (!b.firstSample)
            s.lightingTasks = taskBase;
        taskBase = s.lightingTasks;
        s.ScheduleLighting(list, settings);
        slot.lastSample = b.firstSample;
        slot.checkpoint = s.commandReadback != kInvalidHandle || b.firstSample == b.totalSamples;
    }
    else if (b.mode == Batch::Snapshot || b.mode == Batch::Measure)
        slot.groups = b.cacheSlots / 64;
    else
    {
        // cursor counts retired groups. Include the one earlier range that may
        // still be queued when recording the other half of the ring.
        uint32_t first = s.cursor + (s.pending ? s.submissions[s.head].groups : 0);
        uint32_t total = uint32_t(b.mode == Batch::Cells ? s.cellScores.size() :
                                  b.mode == Batch::Surfaces ? s.surfaceQueries.size() :
                                  b.mode == Batch::Faces ? s.faces.size() : s.work.size());
        slot.groups = std::min(chunk, total - first);
        slot.resultBase = index * s.resultStride;
        slot.checkpoint = first + slot.groups == total;
        if (s.stage == State::Pilot)
            b.batchSize = std::min(settings.batchSize, 64u - b.firstSample % 64);
        if (b.mode == Batch::Cells)
            s.CellTasks(list, first, slot.groups);
        else if (b.mode == Batch::Surfaces)
            s.SurfaceTasks(list, first, slot.groups);
        else if (b.mode == Batch::Faces)
        {
            s.FaceTasks(list, first, slot.groups);
            // Retirement counts quadrants, dispatch counts 64-lane groups.
            auto params = b;
            params.batchSize = slot.groups;
            s.dispatches[s.dispatchCount++] = {params, (slot.groups + 63) / 64};
        }
        else
            for (uint32_t i = 0; i < slot.groups; ++i)
            {
                uint32_t id = s.work[first + i];
                list[i] = {s.positions[id], id};
                if (b.mode == Batch::Placement)
                    list[i].placementScale = s.stage == State::Base || s.stage == State::MoveBase ? 1u : 3u;
            }
    }
    if (!s.dispatchCount)
        s.dispatches[s.dispatchCount++] = {b, slot.groups};
    for (uint32_t i = 0; i < s.dispatchCount; ++i)
    {
        s.dispatches[i].params.taskBase += taskBase;
        s.dispatches[i].params.resultBase = slot.resultBase;
    }
    graph->BeginExecute();
    graph->ExecuteFrame();
    if (execution == Execution::Async)
    {
        graph->GetDevice()->ResetFences(s.Fences(slot));
        graph->EndExecute({s.queues.data(), s.queueCount}, s.Fences(slot));
    }
    else
        graph->EndExecute();
    return true;
}

void ProbeBake::Consume(Submission const& slot)
{
    auto& s = *state;
    auto& b = s.batch;
    if (slot.mode == Batch::Train || slot.mode == Batch::Refine)
    {
        s.debug.tracedPaths += slot.paths;
        s.debug.trainingPaths += slot.paths;
        if (slot.mode == Batch::Refine)
            s.debug.refinementPaths += slot.paths;
        if (slot.checkpoint && b.mode == Batch::Train && b.firstSample == b.totalSamples)
            s.StartLighting();
        return;
    }
    auto results = [&] { return graph->DerefResource(readback).Get<RHIBuffer*>()->Map<float4>() + slot.resultBase; };
    if (slot.mode == Batch::Surfaces)
    {
        s.FinishSurfaces(results(), slot.groups);
        return;
    }
    if (slot.mode == Batch::Faces)
    {
        s.FinishFaces(results(), slot.groups);
        return;
    }
    if (b.mode == Batch::Cells)
    {
        auto* scores = results();
        const size_t levelStart = s.asset.cellVisibility.size() - s.cellScores.size();
        for (uint32_t i = 0; i < slot.groups; ++i)
        {
            auto& masks = s.asset.cellVisibility[levelStart + s.cursor];
            for (uint32_t j = 0; j < 8; ++j)
                masks[j] = uint8_t(uint32_t(scores[i][1 + j / 3]) >> (8 * (j % 3)));
            s.cellScores[s.cursor++] = uint8_t(scores[i].x);
        }
        if (s.cursor == s.cellScores.size())
            s.FinishCells();
        return;
    }
    if (s.stage == State::Snapshot)
    {
        s.debug.surfaces.resize(b.cacheSlots);
        std::memcpy(s.debug.surfaces.data(), results(),
                    b.cacheSlots * sizeof(FProbeDebug::Surface));
        s.stage = State::Done;
        return;
    }
    if (b.mode == Batch::Measure)
    {
        s.MeasureCache(results(), settings);
        return;
    }
    if (b.mode == Batch::Survey)
    {
        s.MapProbes(results(), slot.groups);
        s.debug.tracedPaths += uint64_t(slot.groups) * 64;
        s.cursor += slot.groups;
        if (s.cursor == s.work.size())
        {
            s.cursor = 0;
            b.mode = Batch::Measure;
        }
        return;
    }
    if (s.stage == State::Lighting)
    {
        uint32_t paths = 0;
        if (s.commandReadback != kInvalidHandle)
        {
            // Adaptive dispatches depend on the previous live count and always
            // form a checkpoint, so their command readback is never shared.
            auto* commands = graph->DerefResource(s.commandReadback).Get<RHIBuffer*>()->Map<uint3>();
            for (uint32_t i = 0; i < s.dispatchCount; ++i)
            {
                paths += s.live * s.dispatches[i].params.batchSize;
                s.live = commands[i].x;
            }
        }
        else
            paths = s.live * (slot.lastSample - s.completedSamples);
        s.completedSamples = slot.lastSample;
        s.debug.tracedPaths += paths;
        if (b.mode == Batch::Reflection)
        {
            if (slot.lastSample == b.totalSamples)
            {
                auto pixels = reinterpret_cast<float4*>(s.reflection.bytes.data());
                auto* data = results();
                std::copy_n(data, s.live, pixels + s.cursor);
                s.cursor += s.live;
                s.completedSamples = b.firstSample = 0;
                if (s.cursor == s.reflectionPixels)
                    s.stage = State::Done;
            }
            return;
        }
        s.traced += paths;
        if (!s.live || slot.lastSample == b.totalSamples)
        {
            auto* data = results();
            uint32_t stride = 9 * s.columns + 2;
            for (uint32_t i = 0; i < s.work.size(); ++i)
                s.Pack(s.work[i], data + i * stride);
            s.NextChunk();
        }
        return;
    }
    auto* data = results();
    if (s.stage == State::Pilot)
    {
        s.debug.tracedPaths += uint64_t(slot.groups) * b.batchSize;
        for (uint32_t i = 0; i < slot.groups; i++)
        {
            uint32_t id = s.work[s.cursor + i];
            auto& block = s.pilotBlock[id];
            block += float3(data[i * b.stride]) * (4 * pi<float>() * .28209479f / 64.f);
            if ((b.firstSample + b.batchSize) % 64 == 0)
            {
                s.pilot[id].Observe(block);
                block = float3(0);
            }
        }
        s.cursor += slot.groups;
        if (s.cursor == s.work.size())
        {
            s.cursor = 0;
            b.firstSample += b.batchSize;
            if (b.firstSample == b.totalSamples)
                s.NextStage(settings.adaptive);
        }
        return;
    }
    for (uint32_t i = 0; i < slot.groups; i++)
        s.Classify(s.work[s.cursor + i], data + i * b.stride,
                   s.stage == State::MoveBase || s.stage == State::MoveFine);
    s.cursor += slot.groups;
    if (s.cursor == s.work.size())
        s.NextStage(settings.adaptive);
}

uint32_t ProbeBake::InFlight() const { return Active() ? state->pending : 0; }
bool ProbeBake::Complete() const { return Active() && state->stage == State::Done && !InFlight(); }

const char* ProbeBake::StageName() const
{
    if (!Active())
        return "Preparing";
    if (!state->setup.IsEmpty())
        return "Compiling bake pipelines";
    if (state->batch.mode == Batch::Cells) return "Testing cell visibility";
    switch (state->stage)
    {
    case State::Base:
        return "Placing probes";
    case State::MoveBase:
    case State::MoveFine:
        return "Relocating";
    case State::Pilot:
        return "Estimating lighting";
    case State::Fine:
        return "Refining";
    case State::Faces:
        return state->batch.mode == Batch::Surfaces ? "Testing probe visibility from surfaces" : "Testing shared probe faces";
    case State::TrainCache:
        return state->batch.mode == Batch::Survey ? "Mapping probes" : "Training";
    case State::RefineCache:
        return "Refining cache";
    case State::Lighting:
        return state->batch.mode == Batch::Reflection ? "Capturing radiance" : "Gathering";
    case State::Snapshot:
        return "Reading diagnostics";
    case State::Done:
        return "Finishing";
    }
    return "Baking";
}

float ProbeBake::CacheRSE() const { return Active() ? state->debug.cacheRSE : -1.f; }

float ProbeBake::TargetCacheRSE() const { return Active() ? state->debug.targetCacheRSE : 0.f; }

uint64_t ProbeBake::TracedPaths() const { return Active() ? state->debug.tracedPaths : 0; }

const FProbeDebug* ProbeBake::Diagnostics() const { return Active() ? &state->debug : nullptr; }
FProbeConvergence ProbeBake::Convergence() const { return Active() ? state->debug.convergence : FProbeConvergence{}; }

float ProbeBake::Progress() const
{
    if (!Active())
        return 0;
    auto& s = *state;
    if (Complete())
        return 1;
    if (s.batch.mode == Batch::Reflection)
        return (s.cursor + float(s.live) * s.completedSamples / s.batch.totalSamples) / s.reflectionPixels;
    if (s.stage == State::Snapshot)
        return .999f;
    if (s.debug.targetCacheRSE > 0 && s.stage < State::Lighting)
        return -1.f;
    if (s.stage < State::TrainCache)
    {
        if (s.stage == State::Faces)
        {
            float done = float(s.cursor) + (s.batch.mode == Batch::Faces ? s.debug.surfaceCells : 0u);
            return .099f + .001f * done / (s.debug.surfaceCells + s.faces.size());
        }
        if (s.batch.mode == Batch::Cells)
        {
            float fraction = float(s.cursor) / s.cellScores.size();
            float start = s.asset.bricks.empty() ? .05f : (s.firstBrick ? .095f : .075f);
            return start + (s.asset.bricks.empty() ? .01f : s.firstBrick ? .004f : .005f) * fraction;
        }
        float stageFraction = float(s.cursor) / s.work.size();
        if (s.stage == State::Pilot)
            stageFraction = (s.batch.firstSample + stageFraction * s.batch.batchSize) / 512.f;
        if (s.stage >= State::Fine)
            return .06f + (s.firstBrick ? .02f : 0.f) + .0075f * (float(s.stage - State::Fine) + stageFraction);
        return .02f * (float(s.stage) + stageFraction);
    }
    // Once the cache is frozen the actual training cost is known.
    float training = s.debug.targetCacheRSE > 0 && s.validProbes ?
        float(double(s.debug.trainingPaths) / s.validProbes) : float(s.trainingSamples);
    float paths;
    if (s.stage == State::TrainCache || s.stage == State::RefineCache)
        paths = float(double(s.debug.trainingPaths) / s.work.size());
    else
    {
        // Retired and invalid probes have no remaining work. Live probes in this
        // chunk are at the same absolute sample index.
        float gather = float(((s.end - s.live) * double(s.asset.paths) +
                              s.live * double(s.completedSamples)) / s.positions.size());
        paths = training + gather;
    }
    float f = paths / (training + s.asset.paths);
    float progress = s.visibility.empty() ? f : .1f + .9f * f;
    return s.batch.debug == 2 ? std::min(progress, .999f) : progress;
}

bool ProbeBake::FinishReflection(FTexture& capture, Array<float, 9>& referenceSH, JobSystem* jobs, String& error)
{
    if (!Complete() || state->batch.mode != Batch::Reflection || key != source->GetBakeSourceKey())
    {
        error = "Reflection capture is incomplete or out of date.";
        return false;
    }
    auto sharp = std::move(state->reflection);
    Cancel();
    auto pixels = reinterpret_cast<float const*>(sharp.bytes.data());
    for (size_t i = 0; i < sharp.bytes.size() / sizeof(float); ++i)
        if (!std::isfinite(pixels[i])) { error = "Non-finite reflection radiance."; return false; }
    Array<float3, 9> sh{};
    PrefilterEnvmapSH9(sharp, sh, jobs, GLOBAL_ALLOC);
    for (size_t i = 0; i < sh.size(); ++i)
        referenceSH[i] = dot(sh[i], float3(.2126f, .7152f, .0722f));
    capture = PrefilterEnvmapSpecular(sharp, jobs, GLOBAL_ALLOC);
    return true;
}

bool ProbeBake::Finish(FProbeVolume& result, String& error, FProbeDebug* debug)
{
    if (!Complete() || state->batch.mode == Batch::Reflection || source->GetBakeSourceKey() != key)
    {
        error = "Probe bake is incomplete or out of date.";
        return false;
    }
    LOG(ProbeBake, LogInfo, "{} paths across {} probes (maximum {} per probe)", state->traced, state->positions.size(),
        state->asset.paths);
    if (auto& d = state->debug; d.leafCells)
    {
        LOG(ProbeBake, LogInfo, "Cell visibility: {}/{} leaves disagree ({:.2f}%), {} uncovered",
            d.disagreeingCells, d.leafCells, 100.f * d.disagreeingCells / d.leafCells, d.uncoveredCells);
        LOG(ProbeBake, LogInfo, "Shared faces: {} disputed quadrants, {} blocked, {} corner rays, {} surface planes in {} surveyed cells, {} bytes",
            d.disputedQuadrants, d.blockedQuadrants, d.faceCornerRays, d.surfacePlanes, d.surfaceCells,
            state->asset.sharedFaces.size() * sizeof(uint32_t));
    }
    if (state->debug.targetGatherRSE > 0)
        LOG(ProbeBake, LogInfo, "Gather target {:.2f}%: {}/{} probes converged, {} at the path limit",
            100 * state->debug.targetGatherRSE, state->debug.gatherConverged, state->debug.gatherTotal, state->debug.gatherLimited);
    if (settings.surfaceCache)
        LOG(ProbeBake, LogInfo, "Surface transfer cache: {} training paths ({} refinement), {} gathered paths reused a surface",
            state->debug.trainingPaths, state->debug.refinementPaths, state->cacheHits);
    if (state->debug.targetCacheRSE > 0)
    {
        auto& d = state->debug;
        if (d.convergence.requiredPercent)
        {
            auto& c = d.convergence;
            LOG(ProbeBake, LogInfo, "{} ({}/{} probes converged, {}% required, target {:.2f}%, {} paths)",
                d.TrainingStatus(), c.converged, c.total, c.requiredPercent, 100 * d.targetCacheRSE, d.tracedPaths);
        }
        else if (d.cacheRSE >= 0)
        {
            LOG(ProbeBake, LogInfo, "{} (mean RSE {:.2f}%, target {:.2f}%)", d.TrainingStatus(),
                100 * d.cacheRSE, 100 * d.targetCacheRSE);
        }
        else
        {
            LOG(ProbeBake, LogInfo, "{}", d.TrainingStatus());
        }
    }
    if (settings.guide == ProbeGuide::Receiver)
        LOG(ProbeBake, LogInfo, "Receiver guide: {} probes supported by {} surface samples",
            state->debug.receiverProbes, state->debug.receiverHits);
    if (debug && !state->visibility.empty())
    {
        state->debug.relocations.resize(state->asset.probes.size());
        for (uint32_t i = 0; i < state->asset.probes.size(); ++i)
            state->debug.relocations[i] = state->visibility[i].offset;
    }
    bool valid = state->layoutReady ? state->asset.Valid() : state->FinalizeLayout();
    auto asset = std::move(state->asset);
    auto diagnostics = std::move(state->debug);
    Cancel();
    if (!valid)
    {
        error = "Invalid probe geometry or overflowing probe lighting. Check the volume and lights.";
        return false;
    }
    if (debug)
        *debug = std::move(diagnostics);
    result = std::move(asset);
    return true;
}

void ProbeBake::Cancel()
{
    if (graph)
    {
        auto& s = *state;
        if (!s.setup.IsEmpty())
            s.jobs->Wait(s.setup);
        for (uint32_t i = 0; i < s.pending; ++i)
        {
            auto& slot = s.submissions[(s.head + i) % kInFlight];
            const bool complete = graph->GetDevice()->WaitForFences(s.Fences(slot), true, SIZE_MAX);
            CHECK(complete);
        }
        graph->ReleaseAfterGPUCompletion();
    }
    graph.reset();
    source = nullptr;
    state.reset();
}

bool BakeProbeVolume(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                     ProbeBakeSettings const& settings, FProbeVolume& result, String& error, FProbeDebug* debug)
{
    ProbeBake job;
    if (!job.Begin(device, cache, jobs, scene, settings, error))
        return false;
    while (!job.Complete())
        if (!job.Advance(scene, error))
            return false;
    return job.Finish(result, error, debug);
}
