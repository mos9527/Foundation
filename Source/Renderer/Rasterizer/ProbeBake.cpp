#include "ProbeBake.hpp"
#include <glm/gtc/packing.hpp>

namespace
{
    struct Batch
    {
        enum Mode : uint32_t
        {
            Trace,
            Geometry,
            Train,
            Gather
        };
        uint32_t firstSample{}, batchSize{}, totalSamples{}, bounces{};
        uint32_t seed{}, mode{}, stride{}, prt{};
        float3 center{};
        float halfArc{};
        float3 tangent{};
        uint32_t sun{};
        uint32_t cacheSlots{};
        float invCellSize{};
        uint32_t lightBVH{}, padding{};
    };
    struct Task
    {
        float3 position;
        uint32_t id;
    };
    static_assert(sizeof(Batch) == 80 && sizeof(Task) == 16);
    uint3 Coord(uint32_t i, uint3 n) { return {i % n.x, i / n.x % n.y, i / (n.x * n.y)}; }
    uint32_t Index(uint3 p, uint3 n) { return p.x + n.x * (p.y + n.y * p.z); }
    float SignNZ(float v) { return v < 0 ? -1.f : 1.f; }
    float3 Direction(uint32_t i)
    {
        float2 p = (float2(i % 8, i / 8) + .5f) * .25f - 1.f;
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
    struct Estimate
    {
        float3 mean{}, m2{};
        uint32_t blocks{};
        bool Converged(float3 dc)
        {
            float3 delta = dc - mean;
            mean += delta / float(++blocks);
            m2 += delta * (dc - mean);
            // Require at least sixteen independent, whole-sphere blocks. The absolute
            // term prevents very dark probes from consuming the entire path budget.
            float3 tolerance = .025f * abs(mean) + .001f;
            return blocks >= 16 && all(lessThanEqual(m2, tolerance * tolerance * float(blocks * (blocks - 1))));
        }
    };
} // namespace

struct ProbeBake::State
{
    enum Stage
    {
        Base,
        MoveBase,
        Pilot,
        Fine,
        MoveFine,
        TrainCache,
        Lighting,
        Done
    } stage{Base};
    FProbeVolume asset;
    Batch batch, beforePilot;
    Vector<Estimate> pilot{GLOBAL_ALLOC};
    Vector<float3> pilotBlock{GLOBAL_ALLOC};
    uint32_t budget{}, cursor{}, groups{}, columns{}, begin{}, end{};
    uint32_t secondStart{~0u};
    uint64_t traced{}, trainingPaths{}, cacheHits{};
    float3 step{};
    float range{}, clearance{};
    Vector<float3> positions{GLOBAL_ALLOC};
    Vector<uint32_t> work{GLOBAL_ALLOC}, moved{GLOBAL_ALLOC};
    Vector<float4> sums{GLOBAL_ALLOC};
    Vector<Estimate> estimates{GLOBAL_ALLOC};
    Vector<uint32_t> counts{GLOBAL_ALLOC};
    Vector<float> noise{GLOBAL_ALLOC};

    void Classify(uint32_t id, float4 const* texels, bool retry)
    {
        auto& v = asset.visibility[id];
        float back = 0, nearFront = range, nearBack = range;
        uint32_t frontDir = 0, backDir = 0;
        for (uint32_t i = 0; i < 64; i++)
        {
            float4 x = texels[i];
            v.moments[i] = packUnorm2x16(float2(x));
            back += x.w;
            if (x.z < 0 && -x.z < nearBack)
            {
                nearBack = -x.z;
                backDir = i;
            }
            if (x.z >= 0 && x.z < nearFront)
            {
                nearFront = x.z;
                frontDir = i;
            }
        }
        bool inside = back > 32;
        v.range = inside ? 0.f : range;
        float radius = clearance / (id < asset.grid.Size() ? 1.f : id < secondStart ? 3.f : 9.f);
        if (retry || (!inside && nearFront >= radius))
            return;
        float3 delta = inside ? Direction(backDir) * (nearBack + radius) : -Direction(frontDir) * (radius - nearFront);
        float limit = radius * 3.5f;
        if (length(delta) > limit)
            return;
        v.offset = delta;
        positions[id] += delta;
        moved.push_back(id);
    }

    void Subdivide(bool nested)
    {
        auto n = asset.grid.counts, dims = n - 1u;
        struct Candidate
        {
            float score;
            uint32_t cell;
        };
        Vector<Candidate> candidates(GLOBAL_ALLOC);
        // Child cells are sparse. Map each parent brick back to the global lattice
        // so adjacent parents also share the probes on their common face.
        Vector<uint3> parents(GLOBAL_ALLOC);
        auto& cells = nested ? asset.children : asset.cells;
        if (nested)
        {
            parents.resize(asset.bricks.size());
            for (uint32_t i = 0; i < asset.cells.size(); ++i)
                if (asset.cells[i] != ~0u)
                    parents[asset.cells[i]] = Coord(i, dims);
            cells.assign(parents.size() * 27, ~0u);
        }
        const uint32_t scale = nested ? 3 : 1;
        auto cornerID = [&](uint32_t i, uint3 corner)
        {
            if (!nested)
                return Index(Coord(i, dims) + corner, n);
            return asset.bricks[i / 27].index[Index(Coord(i % 27, uint3(3)) + corner, uint3(4))];
        };
        for (uint32_t i = 0; i < cells.size(); i++)
        {
            float lo = 1, hi = 0, score = 0;
            float3 predicted(0), uncertainty(0);
            for (uint32_t k = 0; k < 8; k++)
            {
                auto corner = Coord(k, uint3(2));
                auto id = cornerID(i, corner);
                auto& v = asset.visibility[id];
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
                    score = 1;
                    continue;
                }
                // Intersections on edges and occlusion changes are independent of noisy irradiance.
                for (int a = 0; a < 3; a++)
                {
                    float3 axis(0);
                    axis[a] = corner[a] ? -1.f : 1.f;
                    score = std::max(score, 1 - Distance(v, axis) * scale / step[a]);
                }
            }
            // Compare a held-out center estimate to trilinear reconstruction. Subtract
            // two standard errors so isolated bright paths do not spend the brick budget.
            float residual = 0;
            if (!pilot.empty())
            {
                auto& center = pilot[asset.grid.Size() + i];
                float sigma = length(sqrt(max(center.m2 + uncertainty, float3(0)) / 12.f));
                residual = std::max(0.f, length(predicted - center.mean) - 2 * sigma) /
                    (.025f + length(predicted) + length(center.mean));
            }
            if (score > .12f || hi - lo > .18f || residual > .12f)
                candidates.push_back({score + hi - lo + residual, i});
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](auto a, auto b) { return a.score == b.score ? a.cell < b.cell : a.score > b.score; });
        HashMap<uint32_t, uint32_t> shared(GLOBAL_ALLOC);
        uint3 fine = dims * (scale * 3u) + 1u;
        // Leave room for local detail after the first visibility pass.
        uint32_t cap = budget;
        if (!nested && (asset.bakeOptions & 8u) && budget >= asset.grid.Size() + 112)
            cap -= (budget - asset.grid.Size()) / 2;
        for (auto c : candidates)
        {
            if (positions.size() + 56 > cap)
                break;
            uint3 p = nested ? parents[c.cell / 27] * 3u + Coord(c.cell % 27, uint3(3)) : Coord(c.cell, dims);
            cells[c.cell] = uint32_t(asset.bricks.size());
            auto& b = asset.bricks.emplace_back();
            for (uint32_t j = 0; j < 64; j++)
            {
                uint3 q = p * 3u + Coord(j, uint3(4));
                if (q % 3u == uint3(0))
                    b.index[j] = cornerID(c.cell, Coord(j, uint3(4)) / 3u);
                else
                {
                    auto [it, added] = shared.emplace(Index(q, fine), uint32_t(positions.size()));
                    if (added)
                        positions.push_back(asset.grid.lower + (float3(q) / (3.f * scale) + .5f) * step);
                    b.index[j] = it->second;
                }
            }
        }
        asset.visibility.resize(positions.size());
    }

    void NextChunk()
    {
        work.clear();
        batch.firstSample = 0;
        while (work.empty() && end < positions.size())
        {
            begin = end;
            end = std::min(begin + chunk, uint32_t(positions.size()));
            for (uint32_t i = begin; i < end; i++)
                if (asset.visibility.empty() || asset.visibility[i].range > 0)
                    work.push_back(i);
        }
        if (work.empty())
        {
            stage = Done;
            return;
        }
        sums.assign((end - begin) * columns * 9, float4(0));
        estimates.assign(end - begin, Estimate{});
        counts.assign(end - begin, 0u);
    }

    void StartLighting()
    {
        // Train across the entire volume before any chunk gathers from the frozen cache.
        if (batch.cacheSlots && stage != TrainCache)
        {
            stage = TrainCache;
            batch.mode = Batch::Train;
            batch.halfArc = asset.sunHalfArc;
            batch.totalSamples = (asset.paths + 1) / 2;
            batch.firstSample = cursor = 0;
            work.clear();
            for (uint32_t i = 0; i < positions.size(); ++i)
                if (asset.visibility.empty() || asset.visibility[i].range > 0)
                    work.push_back(i);
            if (!work.empty())
                return;
        }
        stage = Lighting;
        batch.mode = batch.cacheSlots ? Batch::Gather : Batch::Trace;
        batch.totalSamples = asset.paths;
        batch.halfArc = asset.sunHalfArc;
        asset.probes.resize(positions.size());
        noise.resize(positions.size());
        if (batch.prt)
            asset.transfer.resize(positions.size());
        if (batch.sun)
            asset.sun.resize(positions.size());
        NextChunk();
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
            if (stage != Pilot && batch.totalSamples >= 256 && budget >= asset.grid.Size() + 56)
            {
                stage = Pilot;
                beforePilot = batch;
                batch.mode = Batch::Trace;
                batch.totalSamples = 256;
                batch.seed ^= 0xad23b91u;
                batch.sun = batch.prt = 0;
                auto dims = asset.grid.counts - 1u;
                for (uint32_t i = 0; i < asset.cells.size(); i++)
                    positions.push_back(asset.grid.lower + (float3(Coord(i, dims)) + 1.f) * step);
                work.resize(positions.size());
                for (uint32_t i = 0; i < work.size(); i++)
                    work[i] = i;
                pilot.resize(positions.size());
                pilotBlock.resize(positions.size(), float3(0));
                return;
            }
            if (stage == Pilot)
            {
                batch = beforePilot;
                positions.resize(asset.grid.Size());
            }
            Subdivide(false);
            pilot = Vector<Estimate>(GLOBAL_ALLOC);
            pilotBlock = Vector<float3>(GLOBAL_ALLOC);
            work.clear();
            for (uint32_t i = asset.grid.Size(); i < positions.size(); i++)
                work.push_back(i);
            if (!work.empty())
            {
                stage = Fine;
                return;
            }
        }
        if ((stage == Fine || stage == MoveFine) && (asset.bakeOptions & 8u) && secondStart == ~0u &&
            positions.size() + 56 <= budget)
        {
            secondStart = uint32_t(positions.size());
            Subdivide(true);
            work.clear();
            for (uint32_t i = secondStart; i < positions.size(); ++i)
                work.push_back(i);
            if (!work.empty())
            {
                stage = Fine;
                return;
            }
        }
        StartLighting();
    }

    void Pack(uint32_t id)
    {
        auto i = id - begin;
        float scale = 4 * pi<float>() / counts[i];
        auto* src = &sums[i * columns * 9];
        auto& e = estimates[i];
        if (e.blocks > 1)
            noise[id] =
                length(sqrt(max(e.m2, float3(0)) / float(e.blocks * (e.blocks - 1)))) / (length(e.mean) + .001f);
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

    void Filter()
    {
        // A symmetric one-ring pass. Never borrow across a blocked edge or a large DC jump.
        auto src = asset.probes;
        auto n = asset.grid.counts;
        const uint32_t scale = asset.children.empty() ? 3u : 9u;
        Vector<uint3> lattice(positions.size(), GLOBAL_ALLOC);
        HashMap<uint32_t, uint32_t> lookup(GLOBAL_ALLOC);
        for (uint32_t i = 0; i < positions.size(); i++)
        {
            auto& v = asset.visibility[i];
            lattice[i] = uint3(round(((positions[i] - v.offset - asset.grid.lower) / step - .5f) * float(scale)));
            lookup.emplace(Index(lattice[i], n * scale), i);
        }
        for (uint32_t i = 0; i < positions.size(); i++)
        {
            if (!asset.visibility[i].range || noise[i] < .005f)
                continue;
            float sum[27]{}, weight = 1;
            for (int c = 0; c < 27; c++)
                sum[c] = unpackHalf1x16(src[i].rgb[c]);
            for (int axis = 0; axis < 3; axis++)
                for (int dir : {-1, 1})
                {
                    auto q = int3(lattice[i]);
                    for (uint32_t d = 1; d <= scale; d++)
                    {
                        q[axis] += dir;
                        if (q[axis] < 0 || q[axis] >= int(n[axis] * scale))
                            break;
                        auto it = lookup.find(Index(uint3(q), n * scale));
                        if (it == lookup.end())
                            continue;
                        uint32_t j = it->second;
                        auto ray = positions[j] - positions[i];
                        if (!asset.visibility[j].range ||
                            std::min(Distance(asset.visibility[i], ray), Distance(asset.visibility[j], -ray)) <
                                length(ray) * .95f)
                            break;
                        float3 a(sum[0], sum[1], sum[2]), b;
                        for (int k = 0; k < 3; k++)
                            b[k] = unpackHalf1x16(src[j].rgb[k]);
                        a /= weight;
                        float diff = length(a - b) / (.01f + length(a) + length(b));
                        float w = .45f * std::min(1.f, noise[i] * 30) * std::exp(-diff * diff * 100.f);
                        for (int k = 0; k < 27; k++)
                            sum[k] += w * unpackHalf1x16(src[j].rgb[k]);
                        weight += w;
                        break;
                    }
                }
            for (int k = 0; k < 27; k++)
                asset.probes[i].rgb[k] = packHalf1x16(sum[k] / weight);
        }
    }
};

ProbeBake::ProbeBake() = default;
ProbeBake::~ProbeBake() { Cancel(); }

bool ProbeBake::Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                      ProbeBakeSettings const& input, String& error)
{
    Cancel();
    error.clear();
    uint32_t count = scene.GetInstanceCount();
    if (!device.Get()->GetCapabilities().raytracingInline || !scene.GetTLAS())
    {
        error = "Baking requires inline ray tracing and a scene acceleration structure.";
        return false;
    }
    if (!count || !scene.GetLightCount() || !input.grid.Size() || !input.samples || input.samples > (1u << 20) ||
        (input.adaptive && (input.subdivisionLevels < 1 || input.subdivisionLevels > 2)) || !input.batchSize ||
        input.batchSize > 64 || input.bounces > 16 ||
        (input.lightSamplerMode != LightSampler::BVH && input.lightSamplerMode != LightSampler::Uniform) ||
        (!input.contributors.empty() && input.contributors.size() != count))
    {
        error = "Invalid probe grid, sample budget or scene contributors.";
        return false;
    }

    settings = input;
    settings.contributors = {};
    // Transfer columns need the full sample budget and cannot use the static irradiance filter.
    if (settings.precomputeRadianceTransfer)
        settings.adaptiveSampling = settings.filter = false;
    source = &scene;
    key = scene.GetBakeSourceKey();
    state = ConstructUnique<State>(GLOBAL_ALLOC);
    auto& s = *state;
    auto& v = s.asset;
    v.grid = input.grid;
    v.paths = input.samples;
    v.bounces = input.bounces;
    settings.surfaceCache = input.surfaceCache && input.bounces > 0;
    bool lightBVH = input.lightSamplerMode == LightSampler::BVH;
    v.bakeOptions = (lightBVH ? 32u : 0u) | (settings.surfaceCache ? 16u : 0u) | (input.adaptive ? 1u : 0u) |
        (settings.adaptiveSampling ? 2u : 0u) | (settings.filter ? 4u : 0u) |
        (input.adaptive && input.subdivisionLevels == 2 ? 8u : 0u) | (std::min(input.maxProbes, 1u << 20) << 8);
    uint32_t base = v.grid.Size();
    s.budget = input.adaptive ? std::min(1u << 20, input.maxProbes ? input.maxProbes : base * 4) : base;
    if (s.budget < base || !(input.sunHalfArc >= 0 && input.sunHalfArc < 180) ||
        (input.sunHalfArc && !input.precomputeRadianceTransfer))
    {
        error = "Invalid probe budget or sun trajectory.";
        Cancel();
        return false;
    }
    s.batch = {0, 0, input.samples, input.bounces, input.seed, 0, 0, input.precomputeRadianceTransfer};
    s.batch.lightBVH = lightBVH;
    if (input.sunHalfArc)
    {
        for (uint32_t i = 1; i < scene.GetLightCount(); i++)
        {
            auto light = scene.GetLight(i);
            if ((light.flags & kGSLightTypeMask) != kGSLightTypeDirectional)
                continue;
            if (s.batch.sun || !(length(light.direction) > 0))
            {
                error = "Sun transfer requires exactly one directional light.";
                Cancel();
                return false;
            }
            s.batch.sun = i;
            v.sunCenter = normalize(light.direction);
            float3 axis = abs(v.sunCenter.x) < .9f ? float3(1, 0, 0) : float3(0, 0, 1);
            v.sunTangent = normalize(axis - v.sunCenter * dot(axis, v.sunCenter));
            v.sunHalfArc = radians(input.sunHalfArc);
            s.batch.center = v.sunCenter;
            s.batch.tangent = v.sunTangent;
        }
        if (!s.batch.sun)
        {
            error = "Sun transfer requires a directional light.";
            Cancel();
            return false;
        }
    }
    s.columns = s.batch.sun ? 10 : input.precomputeRadianceTransfer ? 5 : 1;
    s.step = (v.grid.upper - v.grid.lower) / float3(v.grid.counts);
    s.range = length(s.step) * 1.5f;
    s.clearance = .12f * std::min({s.step.x, s.step.y, s.step.z});
    if (!std::isfinite(s.range) || s.clearance <= 0)
    {
        error = "Invalid world-space probe spacing.";
        Cancel();
        return false;
    }
    for (uint32_t i = 0; i < base; i++)
        s.positions.push_back(v.grid.lower + (float3(Coord(i, v.grid.counts)) + .5f) * s.step);
    if (settings.surfaceCache)
    {
        // Target half a fine step. Limit the number of cells spanning the volume
        // to keep samples per cell useful even at the highest subdivision level.
        float scale = input.adaptive ? (input.subdivisionLevels == 2 ? 9.f : 3.f) : 1.f;
        float cell = std::max(.5f * std::min({s.step.x, s.step.y, s.step.z}) / scale,
                              length(v.grid.upper - v.grid.lower) / 128.f);
        s.batch.invCellSize = 1.f / cell;
        s.batch.cacheSlots = 1u << 19;
    }
    s.batch.stride = 9 * s.columns + uint32_t(settings.surfaceCache);
    if (input.visibility || input.adaptive)
    {
        s.batch.mode = Batch::Geometry;
        s.batch.stride = std::max(64u, s.batch.stride);
        s.batch.halfArc = s.range;
        auto dims = v.grid.counts - 1u;
        v.cells.assign(dims.x * dims.y * dims.z, ~0u);
        v.visibility.resize(base);
        for (uint32_t i = 0; i < base; i++)
            s.work.push_back(i);
    }
    else
        s.StartLighting();
    RendererDesc desc{.asyncCompute = false, .threadCount = 0, .sharedPipelineCache = &cache};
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
    bool hasDirectional =
        scene.GetLightCount() > 1 && (scene.GetLight(1).flags & kGSLightTypeMask) == kGSLightTypeDirectional;
    r->CreatePass(
        "Probe scene update", RHIDeviceQueueType::Graphics, 0,
        [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, ubo); },
        [=, this](PassHandle, Renderer* r, RHICommandList* cmd)
        {
            RendererUBO globals{};
            gpu.scene->UpdateUBO(globals);
            if (!hasDirectional || state->batch.sun)
                globals.lightBVHDistantNodes = {};
            cmd->UpdateBuffer(r->DerefResource(ubo).Get<RHIBuffer*>(), 0, AsBytes(AsSpan(globals)));
        });
    if (lightBVH)
        BuildGPUSceneLightBVHRefitPasses(r, gpu, ubo);
    auto mask = r->CreateResource("Probe contributors",
                                  RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                             .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                             .coherent = true},
                                                .usage = RHIBufferUsageBits::StorageBuffer,
                                                .size = count * sizeof(uint32_t)});
    auto capacity = std::min(chunk, s.budget);
    tasks = r->CreateResource("Probe trace tasks",
                              RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Upload,
                                                         .hostAccess = RHIResourceHostAccess::WriteOnly,
                                                         .coherent = true},
                                            .usage = RHIBufferUsageBits::StorageBuffer,
                                            .size = capacity * sizeof(Task)});
    readback = r->CreateResource("Probe batch SH",
                                 RHIBufferDesc{.resource = {.heap = RHIDeviceHeapType::Readback,
                                                            .hostAccess = RHIResourceHostAccess::ReadWrite,
                                                            .coherent = true},
                                               .usage = RHIBufferUsageBits::StorageBuffer,
                                               .size = capacity * s.batch.stride * sizeof(float4)});
    // One tag, a path count and signed FP32 sums for each RGB response.
    auto surfaceCache = r->CreateResource(
        "Probe surface transfer",
        RHIBufferDesc{.usage = RHIBufferUsageBits::StorageBuffer | RHIBufferUsageBits::TransferDestination,
                      .size = size_t(std::max(1u, s.batch.cacheSlots)) * (2 + 3 * s.columns) * sizeof(uint32_t)});
    if (settings.surfaceCache)
        r->CreatePass(
            "Clear probe surface transfer", RHIDeviceQueueType::Graphics, 0,
            [=](PassHandle pass, Renderer* r) { r->BindBufferCopyDst(pass, surfaceCache); },
            [=, initialized = false](PassHandle, Renderer* r, RHICommandList* cmd) mutable
            {
                if (!initialized)
                    cmd->FillBuffer(r->DerefResource(surfaceCache).Get<RHIBuffer*>(), 0u);
                initialized = true;
            });
    auto sampler = r->CreateSampler(MakeTextureSamplerDesc(RendererConfig{}));
    using Address = RHIDeviceSampler::SamplerDesc::AddressMode;
    auto lut = r->CreateSampler({.addressMode = {Address::ClampToEdge, Address::ClampToEdge, Address::ClampToEdge}});
    r->CreatePass(
        "Trace diffuse probes", RHIDeviceQueueType::Graphics, 0,
        [=, this](PassHandle pass, Renderer* r)
        {
            constexpr auto stage = RHIPipelineStageBits::ComputeShader;
            r->MakePassUncullable(pass);
            r->BindShader(pass, RHIShaderStageBits::Compute, "main",
                          r->GetApplication()->ResolveRelativePathBase("Data/Shaders/ECSProbeTrace.spv"));
            r->BindBufferUniform(pass, ubo, stage, "globalParams");
            r->BindAccelerationStructureSRV(pass, gpu.tlas, stage, "TLAS");
            r->BindBufferStorageRead(pass, gpu.instanceBuffer, stage, "gInstances");
            r->BindBufferStorageRead(pass, gpu.materialBuffer, stage, "gMaterials");
            r->BindBufferStorageRead(pass, gpu.lightBuffer, stage, "gLights");
            r->BindBufferStorageRead(pass, gpu.emissiveClusterBuffer, stage, "gEmissiveClusters");
            r->BindBufferStorageRead(pass, gpu.lightBVHNodeBuffer, stage, "lightBVHNodes");
            r->BindBufferStorageRead(pass, gpu.lightBVHLightIndexBuffer, stage, "lightBVHLightIndices");
            r->BindBufferStorageRead(pass, gpu.lightBVHBitmaskBuffer, stage, "lightBVHBitmasks");
            r->BindBufferStorageRead(pass, gpu.primitiveBuffer, stage, "gPrimBuffer");
            r->BindBufferStorageRead(pass, gpu.dynamicPrimitiveBuffer, stage, "gDynamicPrimBuffer");
            r->BindBufferStorageRead(pass, tasks, stage, "tasks");
            r->BindBufferStorageRead(pass, mask, stage, "contributors");
            r->BindBufferUnordered(pass, surfaceCache, stage, "surfaceCache");
            r->BindBufferUnordered(pass, readback, stage, "probeSums");
            r->BindDescriptorSetRead(pass, "gTextures2D", gpu.textures2D->GetDescriptorSetLayout());
            r->BindTextureSampler(pass, sampler, "gTexSampler");
            r->BindTextureSampler(pass, lut, "gLutSampler");
            r->BindPushConstant(pass, RHIShaderStageBits::Compute, 0, sizeof(Batch));
        },
        [this, gpu](PassHandle pass, Renderer* r, RHICommandList* cmd)
        {
            r->CmdSetPipeline(pass, cmd);
            r->CmdBindDescriptorSet(pass, cmd, "gTextures2D", gpu.textures2D->GetDescriptorSet());
            r->CmdSetPushConstant(pass, cmd, RHIShaderStageBits::Compute, 0, state->batch);
            cmd->Dispatch(state->groups, 1, 1);
        });
    r->EndSetup();
    auto* enabled = r->DerefResource(mask).Get<RHIBuffer*>()->Map<uint32_t>();
    for (uint32_t i = 0; i < count; ++i)
    {
        auto instance = scene.GetInstance(i);
        bool include = input.contributors.empty() ? !(instance.type & to_integer(GSInstanceFlagsBits::Dynamic))
                                                  : input.contributors[i] != 0;
        enabled[i] = include && (instance.type & kGSInstanceTypeMask) == kGSInstanceTypeMesh;
    }
    return true;
}

bool ProbeBake::Advance(GPUScene& scene, String& error)
{
    if (!Active() || source != &scene || key != scene.GetBakeSourceKey())
    {
        error = "Probe bake cancelled because the source scene changed.";
        Cancel();
        return false;
    }
    if (Complete())
        return true;
    auto& s = *state;
    auto& b = s.batch;
    b.batchSize = std::min(settings.batchSize, b.totalSamples - b.firstSample);
    if (s.stage == State::Pilot || settings.adaptiveSampling || settings.filter)
        b.batchSize = std::min(b.batchSize, 64u - b.firstSample % 64);
    s.groups = std::min({chunk, s.budget, uint32_t(s.work.size()) - s.cursor});
    auto* list = graph->DerefResource(tasks).Get<RHIBuffer*>()->Map<Task>();
    for (uint32_t i = 0; i < s.groups; i++)
    {
        uint32_t id = s.work[s.cursor + i];
        list[i] = {s.positions[id], id};
    }
    graph->BeginExecute();
    graph->ExecuteFrame();
    graph->EndExecute();
    graph->WaitForFrame();
    if (s.stage == State::TrainCache)
    {
        s.trainingPaths += uint64_t(s.groups) * b.batchSize;
        s.cursor += s.groups;
        if (s.cursor == s.work.size())
        {
            s.cursor = 0;
            b.firstSample += b.batchSize;
            if (b.firstSample == b.totalSamples)
                s.StartLighting();
        }
        return true;
    }
    auto* data = graph->DerefResource(readback).Get<RHIBuffer*>()->Map<float4>();
    if (s.stage == State::Pilot)
    {
        for (uint32_t i = 0; i < s.groups; i++)
        {
            uint32_t id = s.cursor + i;
            auto& block = s.pilotBlock[id];
            block += float3(data[i * b.stride]) * (4 * pi<float>() * .28209479f / 64.f);
            if ((b.firstSample + b.batchSize) % 64 == 0)
            {
                s.pilot[id].Converged(block);
                block = float3(0);
            }
        }
        s.cursor += s.groups;
        if (s.cursor == s.work.size())
        {
            s.cursor = 0;
            b.firstSample += b.batchSize;
            if (b.firstSample == b.totalSamples)
                s.NextStage(settings.adaptive);
        }
        return true;
    }
    if (b.mode == Batch::Geometry)
    {
        for (uint32_t i = 0; i < s.groups; i++)
            s.Classify(s.work[s.cursor + i], data + i * b.stride,
                       s.stage == State::MoveBase || s.stage == State::MoveFine);
        s.cursor += s.groups;
        if (s.cursor == s.work.size())
            s.NextStage(settings.adaptive);
        return true;
    }
    uint32_t remaining = 0;
    for (uint32_t j = 0; j < s.groups; j++)
    {
        uint32_t id = s.work[j], local = id - s.begin;
        auto* x = data + j * b.stride;
        auto* dst = &s.sums[local * s.columns * 9];
        for (uint32_t i = 0; i < s.columns * 9; i++)
            dst[i] += x[i];
        s.counts[local] += b.batchSize;
        s.traced += b.batchSize;
        if (b.cacheSlots)
            s.cacheHits += uint32_t(x[9 * s.columns].x);
        auto& e = s.estimates[local];
        bool converged = false;
        if (s.counts[local] % 64 == 0)
        {
            float3 dc = float3(dst[0]) * (4 * pi<float>() * .28209479f / 64.f);
            converged = e.Converged(dc - e.mean * float(e.blocks));
        }
        if (s.counts[local] == settings.samples || (settings.adaptiveSampling && converged))
            s.Pack(id);
        else
            s.work[remaining++] = id;
    }
    s.work.resize(remaining);
    b.firstSample += b.batchSize;
    if (!remaining)
        s.NextChunk();
    return true;
}

bool ProbeBake::Complete() const { return Active() && state->stage == State::Done; }

float ProbeBake::Progress() const
{
    if (!Active())
        return 0;
    auto& s = *state;
    if (Complete())
        return 1;
    if (s.stage < State::TrainCache)
    {
        float stageFraction = float(s.cursor) / s.work.size();
        if (s.stage == State::Pilot)
            stageFraction = (s.batch.firstSample + stageFraction * s.batch.batchSize) / 256.f;
        if ((s.asset.bakeOptions & 8u) && s.stage >= State::Fine)
            return .06f + .01f * (float(s.stage - State::Fine) + (s.secondStart == ~0u ? 0.f : 2.f) + stageFraction);
        return .02f * (float(s.stage) + stageFraction);
    }
    float f = (s.begin + (s.end - s.begin) * (float(s.batch.firstSample) / settings.samples)) / s.positions.size();
    if (s.batch.cacheSlots)
    {
        if (s.stage == State::TrainCache)
            f = (s.batch.firstSample + float(s.cursor) / s.work.size() * s.batch.batchSize) / s.batch.totalSamples;
        f = s.stage == State::TrainCache ? f / 3.f : (1.f + 2.f * f) / 3.f;
    }
    return s.asset.visibility.empty() ? f : .1f + .9f * f;
}

bool ProbeBake::Finish(FProbeVolume& result, String& error)
{
    if (!Complete() || source->GetBakeSourceKey() != key)
    {
        error = "Probe bake is incomplete or out of date.";
        return false;
    }
    LOG(ProbeBake, LogInfo, "{} paths across {} probes (maximum {} per probe)", state->traced, state->positions.size(),
        settings.samples);
    if (settings.surfaceCache)
        LOG(ProbeBake, LogInfo, "Surface transfer cache: {} training paths, {} gathered paths reused a surface",
            state->trainingPaths, state->cacheHits);
    if (settings.filter && !state->asset.visibility.empty())
        state->Filter();
    auto asset = std::move(state->asset);
    Cancel();
    if (!asset.Valid())
    {
        error = "Invalid probe geometry or overflowing probe lighting. Check the volume and lights.";
        return false;
    }
    result = std::move(asset);
    return true;
}

void ProbeBake::Cancel()
{
    if (graph)
        graph->ReleaseAfterGPUCompletion();
    graph.reset();
    source = nullptr;
    state.reset();
}

bool BakeProbeVolume(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                     ProbeBakeSettings const& settings, FProbeVolume& result, String& error)
{
    ProbeBake job;
    if (!job.Begin(device, cache, jobs, scene, settings, error))
        return false;
    while (!job.Complete())
        if (!job.Advance(scene, error))
            return false;
    return job.Finish(result, error);
}
