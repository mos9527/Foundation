/**
 * @file
 * @brief Static diffuse lightmap baking and directional reconstruction.
 * The baker stores signed SH coefficients. The examples below compare directional encodings
 * and options for changing the lighting after a bake.
 *
 * @note References:
 *  - Unity directional lightmaps and the EntityLighting decoder
 *    - https://docs.unity3d.com/6000.0/Documentation/Manual/LightmappingDirectional.html
 *    - https://github.com/Unity-Technologies/Graphics/blob/2022.3/staging/Packages/com.unity.render-pipelines.core/ShaderLibrary/EntityLighting.hlsl#L238
 *  - Bakery directional modes
 *    - https://geom.io/bakery/wiki/index.php?title=Manual#Directional_mode
 *  - Microsoft, Representing PRT with Textures
 *    - https://learn.microsoft.com/en-us/windows/win32/direct3d9/representing-prt-with-textures
 *  - Alternative lighting states in The Witness and Unreal Precomputed Lighting Scenarios
 *    - https://the-witness.net/news/2010/04/graphics-tech-multi-lightmaps/
 *    - https://dev.epicgames.com/documentation/unreal-engine/using-precomputed-lighting-scenarios-in-unreal-engine
 */

#pragma once
#include <Resource/Lightmap.hpp>
#include "../Renderer.hpp"

// Defaults use guided gathering with feedback and no cache. FLightmap::samples
// is the gather limit. Neither the table nor the live task queue is serialized.
struct LightmapBakeSettings
{
    bool surfaceCache{};
    uint32_t trainingSamples{64}; // Initial paths per covered texel.
    float targetCacheRSE{.05f}; // Zero freezes the table after initial training.
    float cellSize{}; // World units. Zero fits the grid to the receiver bounds.
    uint32_t minSamples{256};
    float targetGatherRSE{}; // Zero traces the full budget at every texel.
    float absoluteError{.00005f};
    bool guidedGather{true}; // Learn a first-segment proposal from the first 64 gather samples.
    bool guideFeedback{true}; // Update an enabled guide using later gather samples.
    bool operator==(const LightmapBakeSettings&) const = default;
};

struct LightmapBakeStats
{
    uint64_t trainingPaths{}, refinementPaths{}, gatherPaths{}, reusedPaths{};
    uint64_t guidedPaths{}; // Excludes the uniform pilot.
    uint64_t feedbackPaths{}; // Subset traced with a guide updated after the pilot.
    uint32_t refinedCells{}, converged{};
    // Only measured in adaptive refinement. Black cells have no relative estimate.
    uint32_t occupiedCells{}, cacheConverged{}, blackCells{};
    uint32_t CacheLimited() const { return occupiedCells - cacheConverged - blackCells; }
    bool adaptive{};
};

// Optional live diagnostics. A tile follows atlas coordinates, never hash order.
// Counters and texels are published only after a whole chunk has retired.
struct LightmapBakeDebug
{
    enum Phase
    {
        Preparing,
        Train,
        Refine,
        Gather,
        Finished
    } phase{};
    static constexpr uint32_t Side = 32, RefinementBlocks = 16;
    struct Tile
    {
        uint32_t covered{}, trained{}, gathered{}, converged{};
        uint64_t paths{}, reused{};
    };
    struct Texel
    {
        uint32_t samples : 21;
        uint32_t reusePermille : 10;
        uint32_t converged : 1;
        float errorRatio; // Worst standard error / allowed error, negative when untested.
    };
    static_assert(sizeof(Texel) == 8);
    Array<Tile, Side * Side> tiles{};
    Array<uint32_t, RefinementBlocks + 1> extraBlocks{}; // Occupied cells by number of extra 64-path blocks.
    Vector<Texel> texels{GLOBAL_ALLOC};
    LightmapBakeStats stats;
    uint32_t size{}, coverage{}, limit{}, completed{}, total{}, active{}, spp{};
    float cacheTarget{}, gatherTarget{}, absoluteError{};
    double trainSeconds{}, refineSeconds{}, gatherSeconds{};

    Tile& At(uint32_t pixel) { return tiles[(pixel / size * Side / size) * Side + pixel % size * Side / size]; }
};

// Keep the scene and receiver span alive and unchanged until Finish or Cancel.
// If supplied, debug must also outlive the bake. Read it between calls to Advance.
// Advance polls submitted GPU work by default. Progress includes training and early retirement.
class LightmapBake
{
public:
    LightmapBake();
    ~LightmapBake();
    LightmapBake(LightmapBake const&) = delete;
    LightmapBake& operator=(LightmapBake const&) = delete;
    bool Begin(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
               Span<const FLightmapSurface> surfaces, FLightmap const& map, String& error,
               LightmapBakeSettings settings = {}, LightmapBakeDebug* debug = nullptr);
    bool Advance(GPUScene& scene, String& error, bool wait = false);
    [[nodiscard]] double Progress() const;
    [[nodiscard]] const char* Stage() const;
    [[nodiscard]] bool Complete() const;
    LightmapBakeStats Finish(FLightmap& map);
    void Cancel();

private:
    struct State;
    UniquePtr<State> state;
};

// Blocking bake. The caller supplies receiver coverage,
// bindings and settings. Uncovered texels stay black until chart padding.
bool BakeLightmap(RHIApplicationHandle<RHIDevice> device, PipelineCache& cache, JobSystem* jobs, GPUScene& scene,
                  Span<const FLightmapSurface> surfaces, FLightmap& map, String& error,
                  LightmapBakeSettings settings = {}, LightmapBakeStats* stats = nullptr);
