# Rasterizer baked diffuse GI

**Status** — One scene has one baked diffuse field. Probe Volume components author the coverage and subdivision of that field offline. Rebake previous fields for FAPV v15 and recook embedded scenes for FSCN v46. The Editor can [preview the published lighting and atlas](#inspector-texture-previews).

Use [Contribute to baked GI](GI_CONTRIBUTORS_PLAN.md) to control which lights and mesh instances participate in APV, reflection probe and lightmap bakes.

## Current implementation

The [probe example](../../../Examples/Renderer/Probes.cpp) and **Render → Diffuse probes…** use the same [Rasterizer bake job](ProbeBake.hpp). See [run instructions](../../../Examples/README.md#baked-diffuse-probes) for the rotunda, two rooms, profiling and Editor controls.

### API and storage

- `BakeProbeVolume` and the default `ProbeBake` run synchronously. The Editor uses `ProbeBake::Execution::Async` for diffuse and reflection probes. Call `Begin` or `BeginReflection`, then `Advance` once per frame on the render thread until `Complete`. Keep the committed GPUScene, job system and pipeline cache alive through `Finish`, `FinishReflection` or `Cancel`. The baker borrows the scene and uploads a contributor mask. Tracked source changes cancel the job.
- The [asset codec](../../Resource/ProbeVolume.hpp) writes FAPV v15. The 152-byte header includes the contributor and placement hashes, lattice axes, bounds and vertex counts. The reader accepts only the current version and defined bake option flags. All fields store a 32-bit count and one 12-byte XYZ origin per covered base cell before the SH array. Origins are unsigned offsets from the lower corner in strict Z, Y, X order. The loader rebuilds the GPU directory and vertex IDs. All fields assign unique vertex IDs in X-fast order by merging the eight sorted corner streams. Two-level bakes store 27 child indices per first-level brick when refining further. The payload contains 56 bytes of convolved RGB L2 SH per probe. Classified fields add 12 bytes per probe for its final FP32 world position, one validity bit per probe (rounded up to whole 32-bit words), four bytes per coarse cell and 260 bytes per refined brick (64 probe indices and a neighbor mask). Adaptive fields store eight visibility bytes per base cell and 216 per brick. When corrections exist, a flagged trailing table adds one 32-bit header per cell and two 32-bit words per changed side. Each cell with a surface mask adds three 32-bit words for the mask descriptor and two oriented planes. Offsets are relative to this volume. Classification without octant tests stores one validity byte per cell, padded to a whole word at the end of the array. Optional sky and sun transfer add 234 and 270 bytes per probe respectively. A relightable asset stores fixed lighting in its SH array.
- Upload with `GPUScene::Upload`, assign the ready handle to `GPUSceneTables::probeField` between `BeginScene` and `EndScene`, then retire replaced handles through GPUScene. Rebuild the raster graph when switching between an empty and a populated field. Shading reads a single descriptor and checks the addressed cell for coverage. Uncovered cells use the environment.
- Editor documents store scene settings and placement boxes in `diffuseProbes`. Each document selects a content-addressed `.fapv` through a local index in `Library/Baked/`. A cache miss leaves the field unbaked. Undo includes the field and its settings. The previous bake stays visible until replaced or cleared. Cooking rejects stale in-memory fields and embeds one optional asset without placement boxes. Freeze before cooking to keep only resolved lighting and spatial data.

### Scene placement

Each box follows its owner's rest transform, including scaled or rotated parents. The Editor bounds all visible boxes in world space and snaps outwards to multiples of the scene spacing relative to world zero. Probes sit at vertices, including both endpoints. Coverage rounds out to whole base cells. Only covered cells and their unique corners enter the bake and file. The logical dimensions can span large gaps. The CPU merges full X, Y and Z coordinates. Each axis must fit signed 32-bit octant coordinates at 9× detail. The probe count follows from coverage and local subdivision.

Every field uses one fully resident sparse directory. Group occupied base cells into world-aligned 3 × 3 × 3 tiles. The CPU and shader hash the tile coordinates, check all three coordinates on collision and resolve the compact cell ID inside the tile. A missing tile or a hole in a tile uses environment lighting. The surface cache derives its sampling scale from the union of placement intervals per axis, excluding gaps. The GPU stores 27 cell IDs and 64 corner IDs per occupied base tile, plus a power-of-two hash table with 16 bytes per slot and a maximum load factor of 0.5. Procedural rectangular fields can call `SetFullCoverage()` after assigning the grid. The [streaming plan](../../../LARGE_WORLD_STREAMING_PLAN.md) covers future paging.

[Subdivision planning](ProbeSubdivision.hpp) intersects each box with base cells and, where needed, their 27 children. For each cell it takes the highest requested minimum and maximum detail independently. A mandatory 9× split also requests the 3× parent. The baker combines mandatory and locally selected splits, then emits whole bricks in lattice order. The baker checks the 1 GiB FAPV file limit using the selected SH, transfer and visibility arrays, unique probe count and brick topology. An oversized field fails the bake and leaves the current field intact. The receiver guide allocates its spatial buffer once the final layout is known. GPUScene checks the padded atlas against the device's 3D image dimensions, upload address space and local heap capacity. Reordering components preserves the placement hash. No component list, priorities or edge-blend widths enter the renderer.

### Sampling and visibility

Each selected cell becomes a 4 × 4 × 4 brick with three fine intervals per axis. Up to two 3× subdivisions give 9× linear resolution. Each level tests subcell visibility after relocating its new probes. Adjacent bricks share indices. The shader fades back to the coarse reconstruction across one fine interval at mixed boundaries. The rooms use one level and the rotunda uses two. New Editor scenes default to 2 m spacing and up to two levels. The Occupancy overlay can display whole base tile footprints colored by occupied cell count, or individual 3× and 9× bricks.

[GPUScene](../GPUScene/Probes.cpp) packs the resolved field into seven filterable 3D textures. Each 4 × 4 × 4 tile holds one brick. The coarse grid allocates a tile for each occupied group. Unused texels repeat a probe from that tile. Neighbors duplicate their common face so each cell fits in a single tile. L0 uses RGB9E5. Six RGBA16F textures store the 24 signed L1 and L2 components in RGB order. GPUScene copies the resolved FP16 values directly, so shared probes have identical coefficients on both sides of a tile boundary even when one tile contains a much brighter probe. Each tile costs 3,328 bytes for SH (52 bytes per texel), excluding alignment, sky transfer, spatial tables and upload buffers. Existing FAPV files already store the signed coefficients in FP16.

At the end of the bake, `FProbeVolume::FinalizeSampling` records which of the 26 same-level neighbors are missing inside the grid. The bit index is `13 + dx + 3*dy + 9*dz`. The center and out-of-bounds bits stay clear. Child lookups cross parent boundaries. The shader reads one word per brick and tests the nearest faces, edges and corner to compute the original distance fade. A zero mask gives full weight.

The lookup keeps the integer cell together with its sparse address so rounding at a tile boundary cannot select the other tile's local coordinates. Within a transition, each level contributes its distance fraction times its surviving corner weights. The shader normalizes once across all contributing levels. The **Weights** view shows the sum before normalization. A red area can still have a valid lighting estimate.

The baker removes invalid corners from all eight octant masks. The two little-endian words per cell are ordered by `x + 2*y + 4*z`. Base cells come first, followed by 27 cells per brick in brick order. GPUScene and the bake's receiver guide append three derived words per cell at upload. No visibility atlas or tile padding is needed. The Visibility slice reads the original bytes. Exact visibility and the Validity view still have access to probe validity before occlusion.

The full-resolution [Lighting shader](../Shaders/ECSLighting.slang) calls the shared [APV lookup](../Shaders/ProbeLighting.h). The lookup applies a bounded normal bias. Before stepping forward, a matching [surface mask](#shared-face-visibility) can supply visible corners in the original cell. Otherwise, if the selected octant center lies behind the receiver plane, the lookup steps toward the front. Each contributing level filters up to eight masks within the selected cell. Near a cell boundary, empty or far-face-only footprints can recover visibility from same-level neighbors. Only shared probes participate. The shader partitions the surviving corner weights into separable groups. Diffuse lighting and reflection normalization share one to four trilinear samples per SH plane per level. Zero surviving weight falls back to the parent, then the sky.

The geometry pass traces four rays per octahedral texel. Full-length rays classify backfaces. Normalized first and second distance moments have a finite local range and remain in bake scratch during placement. [ProbeGeometry](../Shaders/ECSProbeTrace.slang) also returns the signed nearest distance, the count of half-votes and the two-bit index of the ray that hit. [Classify](ProbeBake.cpp) reconstructs that ray for both solid exits and front-face clearance. Each location gets at most one bounded relocation and retrace. Unresolved interior probes are invalid. Rebake to update the gather positions.

The optional exact diagnostic traces from the biased receiver to the final gather position of each valid contributing probe. Both the diagnostic and the cell tests [trim each endpoint by 1 µm](../Shaders/ProbeSegment.h). The diagnostic treats all live mesh triangles as opaque. Moving objects, excluded contributors and partial material coverage can still cause differences.

Both subdivision levels test subcell visibility disagreement, obstructed edges, changes in openness and diffuse surfaces lit by nearby emissive geometry. Relightable fields and static fields with sky or directional lighting also refine around sky openings. From a front-facing hit, the baker steps along the surface looking for a ray that escapes to the sky. It gives one vote to the brick at the near lip and one to the brick at the far lip if it finds a reachable, similarly oriented surface across the opening. The search distance scales with probe spacing. Emissive receivers contribute a separate bounded score using visible mesh-light samples and local cosine rays.

The baker decides each eligible split locally. The score adds the fraction of disagreeing corners, maximum edge obstruction, openness range, noise-discounted base pilot residual and bounded receiver scores for emissive and sky lighting. Thresholds are 0.5 for 3× and 1.75 for 9×. Any disagreement requests the first split. At either level, an uncovered cell or at least three distinct octant masks independently request refinement. This catches thin columns between lattice edges. The asset limit is checked on insertion of unique probes and never changes which cells qualify.

A beam against a ceiling can leave all eight octant centers on the far side. A valid corner missed by every center counts as a junction if the existing mean hit distances along at least two inward axes are below ¼ of the respective cell spans. At least three such corners trigger neighborhood refinement.

Each qualifying corner requests all cells touching it (up to eight), including the diagonals used by `BrickBlend`. The neighborhood stops at holes, missing parents, outer boundaries and local maximum detail limits.

At 256 paths or more, an independent four-block pilot compares base-cell center lighting with corner interpolation and discounts two estimated standard errors. Each production block samples the entire sphere. Static probes can stop after 1,024 paths when the DC estimate converges. Relightable fields use fixed gather counts by default. Enabling **Adaptive gather** gives static and relightable fields a separate per-probe target for the **Gather uncertainty** diagnostic. Each valid probe traces at least the configured minimum (4,096 by default). At complete 64-path blocks, after at least 16 blocks, the baker tests the relative standard error of the DC response across the stored transfer columns. A probe stops when it meets the target or reaches the maximum path count (65,536 by default). Zero-energy probes have no relative estimate and run to the cap. The Editor reports converged and capped counts separately.

### Guided PRT gathering

**Gather guide** defaults to **Receiver** for PRT. The experimental **Transport**, **Relit** and **Receiver** options learn a separate full-sphere distribution for each probe during final gather. The first 64 lighting paths are uniform. The guide changes the first direction only. It leaves placement, cache training, the independent mapping pilot, cell visibility and the runtime asset format unchanged. Adaptive gather tests the same DC statistic on the weighted samples. The scene document stores the choice for the next bake. Older documents without a guide setting and standalone field imports use Receiver for the next PRT bake.

**Receiver** weights the Relit proposal by the diffuse response of nearby static surfaces. It makes an independent 64-ray geometry survey at each valid probe when a guide can be used. These rays are excluded from lighting path counts. The log reports supported probes and surface hits. Each volume uses its own final layout, masks and interpolation. Unobserved probes use Relit. Compare static surfaces and moving receivers separately before choosing this mode.

See [path guiding for relightable probes](PATH_GUIDED_BAKE_PLAN.md#b-path-guiding-for-relightable-probes) for the estimators, tradeoffs and measurements.

### Bake scheduling

The Editor schedules pipeline compilation on the job system when workers are available. Each `Advance` polls the oldest submission with a zero timeout, consumes ready results in order and fills up to two slots. `InFlight` counts submissions awaiting retirement. Each slot has a separate task upload range and spatial readback range. The graphics queue runs the bake, and handoff fences cover the graph's timeline waits on both graphics and compute queues before resources can be released. Cancellation can wait for outstanding compilation and submissions. It discards partial results and leaves the published field intact.

Placement, cell visibility, the lighting pilot and cache surveys can overlap independent ranges within a stage. Training and fixed gathering can queue ahead until a CPU decision or chunk boundary. Adaptive gathering waits for each submission's live counts before scheduling the next one. Both modes report completed paths. Blocking `Advance` waits for a single submission.

Each submission contains up to eight trace dispatches. Each group processes up to 64 paths. Training and refinement share a persistent surface cache and stop at CPU checkpoints. Refinement lanes in a subgroup target the same cell, so they sum their contributions and second moments before updating the shared cell. As with any parallel FP32 accumulation, rounding can affect the number of refinement paths near a stopping threshold.

Gathering keeps SH sums and convergence statistics on the GPU for up to 2,048 probes at a time. The initial task index identifies the output slot throughout the chunk. Each active group writes its final coefficients and diagnostics once, when it converges or reaches the cap. Reflection captures use the same chunk size and accumulate radiance on the GPU until each texel reaches its sample count.

Adaptive gathering alternates between two lists of active task indices. The first dispatch in a submission uses the last known live count. Each subsequent indirect dispatch uses the previous dispatch's survivor count. A submission returns eight three-word dispatch arguments (96 bytes) for exact path accounting. The CPU packs the completed chunk after all probes retire. Fixed gathering skips compaction and count readback.

### Light selection

The baker defaults to the same Light BVH as the path tracers. A scene can select Uniform instead (`--uniform-lights` in the example). The choice applies to placement pilot rays, cache training and gathering. Both next-event sampling and the MIS weight of a cosine ray hitting an emissive triangle use the selection probability at the previous surface, including its normal. The scene's emissive sampling setting controls which clusters are registered.

The sky contributes on escape and an animated sun uses a separate directional sample. Without fixed directional lights the baker skips the distant tree. If a fixed directional shares that tree with an HDRI, sky draws are null events, as are draws of excluded emitters. No rejection resampling changes the selection probabilities.

### Diffuse surface cache

`ProbeBakeSettings::surfaceCache` defaults to on for both static and PRT bakes. Zero-bounce bakes skip it. Disable it in the Editor or pass `--no-surface-cache` in the example to bake a reference. Caching uses two passes after placement. The training pass covers the entire volume. New bakes default to adaptive training with per-probe RSE. In fixed training or path-budget mode, a zero `trainingSamples` selects `ceil(samples / 2)`. The Editor saves this per-volume setting in the scene document. The example accepts `--training-samples=N`. Changing it leaves the gather budget and random sequence unchanged. A fixed world-space hash groups first hits by position, instance and quantized geometric normal. Each entry averages the rest of the diffuse path before applying the first surface's albedo. The remaining bounce budget therefore matches across all samples. Signed FP32 sums retain static RGB, four RGB sky transfer columns for PRT, and optionally five RGB sun responses. The scratch buffer uses 10, 34 or 64 MiB respectively.

With **Adaptive training** in budget mode, the initial pass uses the smaller of the training budget and the initial count (default 1,024 paths per valid probe). The unused paths form one volume-wide refinement budget. The baker stores the first four offset hit positions and packed normals per cell (32 MiB temporary storage when refinement is possible). Refinement resumes cosine sampling at these locations with a separate random sequence, preserving the bounce limit and emitter MIS. No new cells are discovered after the initial pass.

Each checkpoint measures the norm of the mean transfer and its relative standard error (RSE). Both progress bars report the mean RSE of measurable cells weighted by initial hit frequency, refreshed at up to four initial checkpoints and after each refinement round. Zero-energy cells have unknown relative error. The last estimate stays visible during gathering. It excludes spatial bias, adaptive stopping bias and errors from the limited set of hit locations.

In budget mode the default cell target is 10% relative standard error plus a 0.0001 absolute tolerance in transfer units. Sparse entries get additional samples toward the lookup threshold. Cells without measurable energy get exploratory samples up to roughly 256. Each round limits growth and favors frequently hit cells when requests exceed the remaining budget. A positive cell limit stops additional refinement and preserves all initial hits. Zero (the default) leaves the cell sample count uncapped. Training ends when no cells request more work or the shared budget runs out. The scene document stores these options. The runtime field layout is unchanged.

**Mean cache RSE** (`--stop-at-rse`) enables target-driven adaptive training. The full initial pass runs regardless of `trainingSamples`. The baker then tests the displayed hit-weighted mean against `targetCacheRSE` after the initial pass and every complete refinement round. At least one measured cell must have enough samples for a gather lookup before the target can be reached. The per-cell requests use relative error alone to match this metric. There is no volume-wide path ceiling. The cell limit and bounded exploration still apply. If no cell can request further work, gathering proceeds and the Editor reports an unmet target or an unavailable estimate. Convergence of this mean does not guarantee convergence in every cell. The training progress bar shows elapsed time and the target until the path count is known, then resumes percentage and ETA during gathering.

**Per-probe RSE** uses one 64-direction stratified first-hit pilot for each valid probe after initial training. It records the mapped cache cells, weighting each hit by diffuse RGB albedo divided by 64. Repeated observations of the same cell are summed before squaring its weight. For the DC component of cached diffuse transfer, the estimator sums the squared RGB weights times the sample-mean variances across cells and transfer columns. A measurable probe passes when its estimated standard error is at most the larger of the relative target times the norm of the weighted signed mean transfer and the absolute training tolerance. The latter defaults to `5e-5` transfer units and accepts zero for relative-only stopping. This assumes independent cell estimates and excludes pilot sampling error, gather variance, and spatial bias.

At each checkpoint, cells contributing appreciable uncertainty to unconverged probes receive further samples. Shared cells take the largest request across probes. The nearest-rank percentile uses **Required convergence** (default 99%). Probes without mapped cache hits are excluded. Mapped probes with zero signal or insufficient samples count as unconverged. The percentile reads as unavailable when its rank falls among those probes. Hovering the Editor bake progress bar shows the latest checkpoint as up to 1,024 tiles in mapped probe order. Mixed tiles contain both converged and unconverged probes. The final checkpoint remains available during gathering. Per-probe stopping adds two FP32 moments per cell, sparse CPU hit records, and temporary readback space for cell means and variances. None of these change the runtime field format.

The live path count includes placement lighting pilots, cache training, the probe-mapping pilot, refinement and gathering. It excludes placement geometry queries, shadow rays and individual bounces.

The gather pass traces the normal probe budget. It evaluates sky visibility, emission and direct lighting at the first hit as usual, applies local albedo to the cached continuation, and projects the combined result along the original probe ray. Unoccupied, saturated or under-sampled buckets fall back to tracing. A minimum of 32 training samples per cell (160 with a sun arc) limits noise from sparse entries. The table is read-only during gathering and discarded at bake completion. Only the option bit survives alongside the usual probe data. Spatial reuse is biased and can smooth sharp changes or leak across nearby surfaces on the same mesh. More gathering samples cannot remove this bias.

### Inspecting a bake

The Editor requests an independent `FProbeDebug` result with each bake. Diagnostics belong to the scene field for the current session. Replacing or clearing that field drops the measurements. Saved volumes, scene documents and runtime probe buffers omit them. During a bake the panel and footer report the current stage and an overall ETA based on elapsed time and weighted progress.

Use **Diffuse probes → Probe spheres → Sphere color** for individual samples and hover a projected sphere to read its values. The raster viewport's **APV** menu interpolates those values using the valid corner weights. Gray means no usable measurement. Sample counts exclude training paths. Reuse counts cached continuations over all gather rays.

**Pilot probe RSE** is available in both views after a per-probe RSE training bake. It shows the training estimate with the bake's absolute tolerance applied. The center tick marks that bake's relative target, and the warm end of the scale represents twice the target or higher.

Gather uncertainty estimates the relative standard error of the DC response conditional on one fixed cache. It uses complete 64-path blocks, combining the squared norms of static RGB, visibility and every baked transfer column. Cache uncertainty averages the relative standard errors of measured cells over reused paths. Repeated lookups of one cell do not give independent training samples. Neither quantity estimates spatial bias. Fewer than two blocks or samples and zero energy give no uncertainty estimate.

**Retain surface cache diagnostics** saves an optional 8 MiB session snapshot of cell fingerprints, training counts, uncertainty and gather hits. Surface heatmaps reconstruct the geometric normal from adjacent depth samples, so silhouettes, tiny triangles and quantization boundaries can miss the hash lookup. The two count views use a logarithmic scale up to 4,095. Per-probe diagnostics need 16 bytes per probe. Recording the squared norm adds 2 MiB of temporary cache storage and recording hits adds another 2 MiB when retaining surfaces.

### Specular sky occlusion

GPUScene packs the nine unconvolved sky visibility coefficients of each relightable probe into two RGBA16F planes and one R16F plane. They use the same coordinates and hardware filtering as the lighting atlas and cost 18 bytes per atlas texel. The planes are allocated only if any published field uses transfer. Lighting changes reuse these planes and validity. Static and frozen fields contribute unit sky visibility.

Lighting evaluates visibility around the world-space reflection direction. It filters L1 and L2 with roughness-dependent GGX band weights and uses the same interpolation, brick transitions and coverage as diffuse lighting. The in-register lookup result uses negative alpha for specular sky occlusion inside coverage and positive alpha for diffuse sky weight outside coverage. Direct light and trusted glossy surface hits bypass the mask. The environment fallback uses it in both base shading and screen tracing. This approximation does not resolve fine contact shadows or replace the blocked sky with reflected local surfaces.

The [reflection probe plan](REFLECTION_PROBE_PLAN.md) describes standalone local radiance captures with optional brightness normalization from the resolved APV irradiance. Each capture has its own placement and bounds. The directional sky visibility above applies to the global sky fallback.

### Screen-space indirect lighting

The [raster graph](../Rasterizer.cpp) evaluates APV once per surface pixel in Lighting, including with RT direct and exact visibility enabled. It writes the ambient term times diffuse albedo into base diffuse alongside emission. With APV, [screen hits](../Shaders/IRasterScreenIndirect.slang) and [composition](../Shaders/ECSRasterScreenCompose.slang) only need to add the deferred direct contribution. Without APV the deferred path can still reuse the emissive G-buffer. Only the dedicated probe debug views use a standalone probe dispatch.

Lighting allocates one optional full-resolution `Screen probe GI` array for APV receivers. It writes one R32_UINT layer per enabled consumer. [Packing and decoding](../Shaders/RasterAmbient.h) use the same formulas in Lighting and the screen shaders.

| Active consumers | Layer 0 | Layer 1 | Bytes per pixel |
| --- | --- | --- | ---: |
| Neither, including RT direct alone | — | — | 0 |
| SSGI | Diffuse ambient after AO and sky fallback, before albedo, RGB9E5 | — | 4 |
| SSR | Mirror irradiance luminance in FP16, support and sky visibility in UNORM8 | — | 4 |
| SSGI and SSR | Diffuse ambient | Reflection data | 8 |

The separate environment specular term used to subtract the base reflection when SSR is active without RT direct is unchanged.

SSGI and APV can run together in the lit raster view. Screen rays use the receiver’s probe lighting as their fallback, or the sky outside probe coverage. A visible hit samples the hit surface’s direct, emissive and ambient diffuse lighting. The trace blends by hit confidence. Composition subtracts the corresponding strength-weighted receiver ambient before adding the filtered signal, so the two full estimates do not stack. Probe diagnostics bypass screen lighting. The optional exact probe visibility query remains independent.

### Relighting

Precompute Radiance Transfer (PRT) is enabled by default in `ProbeBakeSettings`, new Editor scenes and the example. Disable it for a static bake (`--no-prt` in the example). The Editor reports the current field separately from the next bake settings. A static or frozen field requires a new PRT bake to gain sky relighting and specular sky occlusion.

GPUScene keeps transfer data on the CPU and shares the resolved GPU field across views. Environment and designated sun changes trigger parallel CPU projection and an update of the resolved SH atlas. Static spatial pages are reused. Camera motion alone does not trigger this work.

- Direct sky uses L2 visibility and an L2 sky. The resolver reconstructs raw radiance coefficients by undoing the nonzero L0–L2 cosine factors in the existing environment cache. A 4 × 8 spherical quadrature evaluates the product tensor once per lighting change. Bounced sky uses four L1 input columns.
- Sun response uses five unit directional samples on a great-circle arc centered on the only directional light. The tangent is projected world X, or world Z near the X axis. A zero half arc keeps sun bounce fixed. The moving-sun approximation uses a delta source. An off-arc direction projects to the closest baked angle. A missing or ambiguous directional light disables that bounce and flags the scene. Direct lighting stays live.
- Glass uses approximate coverage. Curves, specular transport and volumetric scattering are omitted. Rebake after changes to the static scene. Dynamic receivers can move through the field but cannot modify it.

### Local verification

[Probe checks](../../../Examples/Renderer/Probes/Checks.cpp) exercise all eight combinations of SSGI, SSR and RT direct with a constant diffuse field. They verify the combined pass, the optional array and layer count, and stable receiver color. The sampling tests isolate each corner in RGB and compare all 256 masks and 256 mask pairs against direct summation at a nonuniform fraction. They also cover a blocked corner during blending, tile boundaries, parent and sky fallback, sky filtering, invalid interiors and contributor exclusion. In a synthetic scene a thin wall splits one cell. With the maximum set to base the cell reports disagreement. With one subdivision nine of the 27 children report disagreement. Excluding the wall removes the signal.

The beam fixture has eight identical `0xCC` masks. The four lower corners share a 3 × 2 × 3 neighborhood across two parents. Checks cover shared face indices, clipped neighborhoods at volume edges and a thin column with an unrelated region forced to 9×.

The wall fixture keeps the `0xCC` masks and tests a receiver just above the lower face. Its lower neighbor's `0xF0` must contribute only `0x30` in the receiver cell. Additional cases cover a blind corner, a grid rotation, projection past thin trim, weak or rear-facing alternatives and two L2 bricks with different parents.

Before FAPV v8, the 800 × 450 two-room example with 4,096 paths per probe and PRT produced 4,452 probes, 79 bricks and 1,315,104 payload bytes. Of 2,864 leaf cells, 31 had differing masks and 231 had no coverage. A fresh bake and a separate process loading the saved field with `--no-rt` produced byte-identical PNGs at receiver X = 2.6.

**Classroom with APV in Lighting, 2026-12-14.** The same v6 bake, camera, PRT, normalized reflection probe and Vulkan hardware were used on both sides. The Editor harness disabled raster RT direct, GTAO, TAA, FSR, motion blur and bloom. SSGI and SSR used 50% resolution on each axis with RELAX. Each cell shows a median over 256 frames after 72 warmup frames at 3840 × 2160. The old lighting time sums Probe lighting and Lighting per frame before taking the median. The new shader uses 8 × 8 groups and skips tile reduction for up to three analytic lights. The timings include those changes.

| Configuration | Separate lighting passes | Combined Lighting | Camera GPU before / after | Mean absolute RGB difference, 8-bit |
| --- | ---: | ---: | ---: | ---: |
| APV | 3.633 ms | 3.319 ms | 5.896 / 5.515 ms | 0.0034 |
| APV, SSGI and SSR | 3.716 ms | 2.995 ms | 19.686 / 19.151 ms | 0.0109 |

The optional GI array costs 31.64 MiB per layer at this resolution, before alignment. The previous normalized path allocated 94.92 MiB for ambient and reflection irradiance. With RT direct the combined pass also needs a writable base diffuse target where the old graph could reuse emission.

**Classroom before folding APV into Lighting, 2026-12-14.** Windows Release, Vulkan, GeForce RTX 5060. A local Editor harness rendered Camera 1 at 3840 × 2160 with PRT, specular sky occlusion and one normalized reflection probe. Raster RT features, GTAO, TAA, FSR, motion blur and bloom were off. Each version ran three times with 72 warmup frames and 256 measured frames per run. The table pools the 768 GPU timestamp samples per version.

| Measurement | FAPV v5 (`403059fd`) | FAPV v6 |
| --- | ---: | ---: |
| Probe lighting, median / p95 | 6.705 / 7.333 ms | 2.235 / 2.597 ms |
| Camera GPU, median / p95 | 10.099 / 10.889 ms | 5.615 / 6.085 ms |
| Probes / bricks | 22,424 / 670 | 22,558 / 677 |
| Field file | 12,778,440 bytes | 6,722,584 bytes |

The v5 run loaded the existing field. The v6 run used a fresh bake with two subdivision levels and a maximum of 32,768 paths per probe. Placement changed along with lookup. At the final level, 3,327 of 17,642 leaves (18.86%) had differing visibility masks and 687 had no coverage. This fraction measures spatial disagreement among sampled subcell centers. It does not estimate the fraction of affected pixels. The cache training target was 5% RSE at every measured probe. 22,462 of 22,464 met it.

**Image differences.** Comparing the two Classroom stills gave a mean absolute difference of 1.05 per 8-bit RGB channel. 2.99% of pixels differed by more than 8 in at least one channel. To hold placement fixed, a separate comparison used the same v6 field and toggled the live TLAS diagnostic. The mean difference was 2.11 in Classroom and 0.15 in the two-room example. The fraction over 8 was 5.54% and 0.86% respectively. That v6 diagnostic traced opaque geometry from nominal lattice positions, so these numbers include differences from relocation and coverage as well as the UVW approximation.

### Historical measurements before FAPV v6

Release Vulkan, GeForce RTX 5060, 800 × 450, receiver X = 2.6, 4,096 maximum paths, validation enabled. Timings are sample measurements and depend on the hardware and workload.

| Measurement | Result |
| --- | --- |
| Static adaptive field | 4,452 probes, 84 bricks, 554 relocations, 1,485,000 payload bytes |
| Lighting paths excluding geometry and pilot passes | 15,060,608 of 18,235,392 |
| Bake or load preparation, static and sky plus sun | 0.126 s and 0.183 s for fresh bakes |
| Observed process peak working set during those runs | 430 MiB and 421 MiB, including the application and driver |
| Median GPU lookup over 40 frames | 0.030 ms legacy, 0.075 ms adaptive, 0.096 ms exact visibility |
| Changing sky, CPU scene commit including projection | 0.46 ms averaged over ten changes |
| Sky plus sun payload | 3,729,064 bytes with 4,452 probes and 85 bricks |

The right-wall RMS difference between seeds 0 and 7 was 1.11 in 8-bit display luminance, compared with 3.86 for the original 1,024-path uniform default. Both sampling and layout changed. In the indirect view the strip immediately right of the divider measured 0.05 RMS against live ray visibility, compared with 14.28 for fixed uniform sampling. The doorway measured 0.03 versus 7.10. The maximum adjacent column change across the back-wall test strip was 0.33 versus 5.77. These local checks exclude the sphere and the panel edge where the diagnostic rays can reject every neighbor. The full room crop still measured 6.86 RMS against the diagnostic.

Relative to fresh static bakes, the indirect view measured 1.11 RMS at the center sun direction and 1.51 halfway to the next direction. A cold load and a frozen relight each reproduced the respective source PNG byte for byte. The synthetic tests cover an unoccluded white environment, black enclosure, rotated directional environment, interpolated sun response, unsupported trajectory, corruption, cancellation and reset. These measurements predate the planned validity atlas.

## Target design

Bake an adaptive probe volume (APV) against static scene contributors. Static and moving surfaces sample the same world-space irradiance per pixel, including on devices without ray queries. Offer a fully static bake and a relightable bake for changing skies and a designated sun. Keep direct analytic lighting and shadows in the existing raster path.

The first end-to-end test is a bright room and a dark room separated by a thin wall. Light should enter through the doorway. A moving matte sphere should pick up the change in lighting without contributing a permanent shadow to the bake. Save the result, restart, and reproduce it with ray tracing disabled.

## Ownership and dependencies

**GPUScene owns all resident probe data.** The Rasterizer produces and samples it. Applications author the inputs and decide when to bake, save, load or discard a result.

| Owner | Responsibility |
| --- | --- |
| `Foundation_ResourceData` | CPU-owned probe asset, format version, validated blob encoding and decoding. No device or application pointers in the file. |
| `Foundation_GPUScene` | Versioned probe handles, residency, uploads, one active scene field, resolved irradiance, resource imports, synchronization and retirement. |
| `Foundation_Rasterizer` | Public bake and load helpers, placement, tracing, projection, relighting, raster lookup and debug views. Keep these under `Source/Renderer/Rasterizer` with shaders in the renderer shader target. |
| Renderer shader includes | Share camera-independent hit decoding, opacity, material texture reads, light sampling and shadow queries with Progressive PT. The Rasterizer owns a dedicated diffuse bake loop. Camera generation, film accumulation, picking and adaptive image sampling stay in Progressive PT. |
| Example and Editor | Use the same public entry points. Each supplies a committed GPUScene, contributor selection, volume settings and job scheduling. Only the Editor deals with documents, Undo, projects and cooking. |

Preserve the [target dependency direction](../CMakeLists.txt). Neither GPUScene nor Rasterizer needs to link the Progressive or Realtime PT targets. A minimal Rasterizer-only link test should catch accidental dependencies hidden by the existing Example helper library.

### GPUScene contract

1. Add a versioned `ProbeVolumeHandle` and overloads for upload, readiness checks and retirement. Follow the existing [GPUScene lifecycle](../GPUScene.hpp), including collection, reset, memory diagnostics and failure reporting.
2. Publish the active `GSProbeVolume` through `GPUSceneTables::probeField`. `RendererUBO` addresses zero or one descriptor.
3. Store brick indirection, validity, optional transport and resolved SH in GPUScene. Use paged buffers for indices, filtered 3D textures for lighting and integer loads for cell masks. Keep bulk allocations stable across ordinary table commits. Expose imports through `CreateGPUSceneRendererResources` and declare graph reads and writes even when accessed by device address.
4. Share one published result across all cameras. When lighting inputs change, resolve the field once before the first dependent view. Synchronize graph submissions across views and retain old storage until all submitted readers finish. Invalidate temporal lighting history when a bake changes. No probes should mean no extra dispatch, allocation or mandatory shader binding.
5. Keep transient ray batches, reductions and readbacks in the Rasterizer bake job. Publish a completed replacement at a frame boundary after successful upload. Cancellation, invalid data or allocation failure leaves the last good asset intact.

## Shared caller workflow

Proposed public surface in `Renderer/Rasterizer/ProbeBake.hpp`. Names are illustrative.

| Operation | Contract |
| --- | --- |
| `BeginProbeBake` | Validate capabilities, bounds, budget and contributor selection. Capture a stable bake snapshot from the committed GPUScene. Return a job or a diagnostic. |
| `AdvanceProbeBake`, `CancelProbeBake` | Submit bounded batches and poll completion. Report stage, progress, estimated bytes and errors. Release in-flight resources only after completion. A blocking helper drives the same job for batch callers. |
| `FinishProbeBake` | Return a portable CPU asset after readback. Reject publication if the source contributors changed during baking. |
| `SaveProbeVolume`, `LoadProbeVolume` | Round-trip the same versioned CPU asset through a file or memory blob. Loading validates the asset before any device allocation. |
| `UploadProbeVolume` | Upload the CPU asset through GPUScene and return a handle. The caller commits the ready handle with the rest of the scene. |

Use a GPUScene-owned snapshot of the selected static instance, material, light and emissive tables, with retained geometry and texture resources and a filtered acceleration structure. A bake may span many live scene commits. Never keep borrowed table spans or offsets from an earlier commit. The filtered light sampler, shadow rays and hit queries must agree on contributors. Exclude moving receivers, skinned meshes and dynamic lights by default. Treat unsupported contributor types explicitly.

The Example should demonstrate **bake → save → upload → commit → render** and **load → upload → commit → render** without an Editor document. The Editor advances the same job between frames and can cancel it while the last valid result remains available. Only baking requires inline ray tracing. Loading, relighting and sampling work without a TLAS.

## Progressive diffuse bake shaders

Use a small inline-ray-query compute path tracer. Progress is measured in paths per probe, independent of camera frames. The proposed kernels live in the renderer shader target and are dispatched by the Rasterizer bake job.

| Kernel | Work |
| --- | --- |
| `ECSProbeTrace` | Trace one path per lane for a bounded range of probes and samples. Emit initial direction, first surface distance and facing, accumulated radiance, and any sky escape direction and throughput needed by the selected mode. |
| `ECSProbeReduce` | Reduce the batch into per-probe FP32 sums and sample counts. Project against the initial direction, accumulate visibility moments and build transfer coefficients only for relightable bakes. Recycle the batch buffer. |
| `ECSProbeFinalize` | Normalize by the actual sample count and directional PDF, convolve the terms that are ready for diffuse shading, validate and pack results. Preserve signed SH and transfer coefficients. |

Start with 4,096 paths per probe, 64 paths per batch and up to four diffuse surface interactions as adjustable defaults. Seed a scrambled sequence by stable probe ID, bake seed and absolute sample index. Changing the batch size or pausing the job must preserve the sample set. Bound scratch memory by the active chunk. Keep reduction separate so each tracing lane need not carry a full transfer matrix. Cancel between submissions without publishing partial output.

### Path estimator

1. Sample the full sphere at the probe. There is no receiver normal yet. Static bakes use uniform directions. With a [PRT guide](#guided-prt-gathering), apply the reciprocal directional density to the SH projection. Record the first covered geometry hit for visibility even if it scatters no diffuse light. Ignore analytic light shapes for this distance.
2. At a hit, evaluate emission and textured diffuse reflectance. Use the raster convention of base color times the nonmetallic fraction for opaque surfaces. Sample a light explicitly and trace a shadow ray. Continue with a cosine-weighted hemisphere sample. For a Lambertian bounce the BRDF, cosine and sampling PDF simplify to a throughput multiplier of diffuse reflectance.
3. Sample analytic lights explicitly at surfaces only. Give emitters sampled by both light selection and path continuation complementary MIS weights. At the last allowed surface give the explicit sample full weight when continuation is disabled. For relightable sky transfer use escaping paths alone, with no HDRI-dependent sky sampling. Keep designated sun samples separate from the static light sampler.
4. Share low-level routines from [IPathTracing.slang](../Shaders/IPathTracing.slang) and [ISceneRay.slang](../Shaders/ISceneRay.slang). Preserve cutout coverage and geometric-normal ray offsets on both path and shadow rays. Use one documented coverage approximation for transmissive surfaces across all bake queries. Keep camera outputs, full BSDF sampling, denoisers, SHaRC and temporal history out of the bake shaders.

Diffuse receivers can still be lit by paths through mirrors or glass. This first integrator deliberately omits glossy and refractive bounces, caustics, subsurface scattering and volume scattering. Show that limitation in the Editor. Use matte scenes for numerical reference tests and a separate glass and metal scene to illustrate the approximation.

## What the bake stores

Use world-space real L2 SH for the resolved diffuse field. Store scene-linear irradiance divided by π, following Foundation's existing convention. Apply the receiver's diffuse albedo once at shading. Accumulate in FP32 and validate range and error before packing to FP16.

| Contribution | Bake rule | Runtime behavior |
| --- | --- | --- |
| Direct analytic lights, including the sun | Exclude primary analytic hits and the analytic sun on primary misses. | Existing raster direct lighting and shadow policy. |
| Direct sky | For unblocked primary escape directions, project scalar visibility into nine SH coefficients. | Multiply the directional visibility function by the rotated, tinted sky using the SH product, then apply diffuse convolution. |
| Bounced sky | For paths that scatter before escaping, accumulate an RGB transfer matrix from four L1 sky coefficients to nine L2 incident-radiance coefficients. | Apply the matrix to the current sky and convolve once. |
| Static local lighting | Accumulate light reflected from static surfaces and emission from visible emissive geometry. Exclude the separately modeled sky and sun. | Add the baked diffuse result. |
| Bounced sun | Bake the response to a unit directional light at each selected direction, after at least one surface interaction. | Interpolate neighboring responses along the authored sun path and scale by linear RGB intensity. |

Account for both explicit light samples and path hits with consistent PDFs and MIS weights. Bake transport independently of the current HDRI. For a sky escape, accumulate the outer product of the initial and escape SH bases weighted by path throughput and sampling probability. The zeroth input column reproduces the uniform-white-sky approximation after normalization. Keep this as a reference test. A designated analytic sun must be absent from the sky source to avoid counting it twice.

**Static mode** traces the chosen environment and sun directly and stores resolved irradiance, spatial lookup and probe validity. It needs no transfer matrices. Freezing a relightable volume at cook time retains its basis approximation and validity.

**Relightable mode** keeps the three sky and static terms plus optional sun samples. Preserve raw radiance SH alongside the existing convolved environment coefficients in [environment preparation](../../Resource/Precompute.cpp), GPUScene and the Editor environment cache. Refresh resolved probes on asset, sky, tint, rotation or sun changes. Changing the camera never triggers relighting.

For sizing, the three baseline FP16 terms cost 18 + 216 + 54 = 288 bytes per probe before alignment. Resolved RGB SH adds 54 bytes and each RGB sun response adds another 54. Budget visibility, indirection, padding, temporary memory and in-flight replacements separately. Expose the estimate before baking.

## Placement, interpolation and raster integration

Visibility depends on both endpoints. Two valid probes can be on opposite sides of a wall. Adaptive bakes use octant-to-corner visibility for subdivision and retain those same masks for shading. Runtime filtering softens transitions within a cell. Thin blockers can still leak, and adjacent cells can disagree on their shared face.

### Bake visibility at each level

1. Keep the existing [classification and bounded relocation](ProbeBake.cpp). Retrace moved probes before testing cells. Keep distance moments and offsets in bake scratch through placement. An unresolved interior probe is invalid. A valid probe with zero irradiance is still valid.
2. Before each `Subdivide` decision, use the [bake shader](../Shaders/ECSProbeTrace.slang) and existing TLAS. Dispatch one 64-lane group per cell. Lane `i` tests subcell center `i >> 3` against corner `i & 7`. Place centers at ¼ and ¾ along each local axis, transform to world space and trace a bounded segment to the relocated corner. Skip invalid targets, trim each endpoint by 1 µm and stop at the first accepted blocker. An octant center can sit less than 1 mm from a floor. Use the same contributor mask and material coverage as the bake, with repeatable sampling for partial coverage.
3. Reduce each group to eight 8-bit visibility masks. Score disagreement with `popcount(OR(masks) ^ AND(masks)) / 8`. Add this signal to the existing edge, openness, pilot, emissive and sky-opening scores. Identical masks can miss a thin occluder. All-zero masks receive the maximum refinement score for this signal and are counted separately as uncovered. Keep the two 3× steps, shared probes and deterministic cell order.
4. Repeat after refining and relocating each level. Report the number and fraction of final cells with disagreement, including those stopped by local subdivision limits. Return the masks alongside the score in the existing float4 readback. Store base cells first, then 27 cells per brick in brick order, including parents for level transitions and fallback. Each cell stores eight consecutive bytes. Both octants and corner bits use `x + 2*y + 4*z`.

5. After final placement, [test shared faces and missed surface probes](#shared-face-visibility) in the same bake graph. The receiver guide and runtime both consume the resulting table.

Moving receivers sample the same field at their current positions. Exclude moving geometry from baked blockers through the [contributor mask](../../../Editor/Scene.cpp), including objects moved only by scripts when identified by the caller. Moving occluders cannot update baked transport. Keep the live TLAS comparison as an optional diagnostic.

### Publish validity and lighting

- FAPV stores one packed validity bit per unique classified probe. The version participates in the scene hash. The Editor shows relocation arrows and detailed placement metrics for the current bake. On reload it shows nominal lattice locations and saved validity.
- At the end of the bake, `FProbeVolume::FinalizeSampling` intersects octant masks with probe validity. [GPUScene](../GPUScene/Probes.cpp) uploads the two original words followed by 12 bits of recovery data per octant. Separate probe validity bits serve the Validity view and live ray queries. Classified fields without octant tests use one validity byte per cell.
- Pack the nine scalar sky-visibility SH coefficients for relightable volumes into filterable 3D planes at the SH coordinates. Filter before evaluating the roughness-dependent reflection basis. Static and frozen volumes supply unit sky visibility. Relighting updates only the seven RGB planes and reuses the visibility data and sky planes.

### Full-resolution lookup

Apply a bounded normal bias relative to probe spacing. Resolve the volume, brick and local cell. Start with the octant containing the biased position. Project the G-buffer normal onto the three world-space cell edges so the test also works on oriented and skewed grids.

An octant center almost coplanar with the surface can have baked visibility from inside the solid. Test the center against a plane a small distance in front of the **unbiased** receiver. Use the length of the three normal projections divided by 1023 at the current level, retaining the existing 1e-5 world-unit tolerance. For cubic cells the margin is one cell width divided by 1023. This is a heuristic for 10-bit normal quantization and position reconstruction. It shifts only the plane test. If the center falls behind it, advance half a cell along the axis with the largest available gain in signed distance. A diagonal can require a second axis. Stay inside the volume.

Keep the interpolation position when changing octants within a cell. When crossing a cell boundary, resolve the destination brick and project the position onto the shared face or edge. A missing destination brick hands that level’s contribution to its parent. Fields without baked octants, the Validity view and exact ray queries keep their original selection.

For each axis, use `smoothstep(0.25, 0.75, f)` to blend the two octant centers. Outside that interval the axis contributes only one tap. Read two words from the destination cell and extract the bytes for the 1–8 taps. Apply the same receiver plane margin when filtering taps and testing shared faces. If the filter footprint has no front center, retain the forward selection above. Keep the filter within one cell because the same bit addresses different probes in adjacent cells.

Average each corner bit independently using the product of the three axis weights. Normalize over the accepted centers, including empty masks.

At upload, reflect each octant center across its three nearest faces. Ignore missing same-level cells and remap only the shared probes into local corner order. Cells containing an empty octant cache three four-bit face masks per octant. If the filtered footprint is empty, choose the nearest supported face within ¼ cell whose reflected center is in front of the receiver plane.

With no empty octants, a mask confined to the opposite face can hide a narrow strip of open space. Recovery requires an unambiguous filtered mask matching the selected octant and a distance below ¼ cell. Prefer a nearly tangential grid axis (`|dot(axis, normal)| ≤ 0.1`). A mapped normal can put the octant center in front of the receiver while all probes with nonzero weight lie behind it. Only then may a non-tangential face substitute for a missing tangential candidate. The reflected center and all borrowed probes must be in front of the receiver plane. The candidate's trilinear weight must exceed three times the local weight. Choose one mask before SH interpolation; do not blend lighting between neighbors.

Partial opposite faces require identical masks in all eight octants and no forward crossing. They use the same three four-bit face slots as empty cells. A complete opposite face identifies a unique axis, so its 12 bits can instead hold an eight-bit shared mask and four edge bits. After a forward crossing, the edge bits indicate which crossing axes had a blind reflected center in the original cell. This guards against borrowing through thin trim. Without a crossing, if the face center is blind, the four bits instead hold two shared probes for each possible diagonal. A second nearby tangential face may use the corresponding edge. A missing neighbor is not evidence of a blind center. Live ray queries bypass both recovery paths.

Multiply the resulting visibility by the ordinary trilinear weight at `f` to obtain each corner's weight `Wᵢ`. If `Σ Wᵢ < 1e-6`, hand the contribution to the parent level or sky.

When all nonempty taps agree, a 256-entry LUT maps the binary mask to disjoint groups of corners. Empty taps still affect total support. When different masks contribute, use the four-bit partition ID that GPUScene computed for the cell at upload. The shared table contains one word per binary mask and 16 partition words, each encoding up to four groups as bytes. Relighting reuses these data. FAPV stores only the original masks.

Each spatial array occupies one contiguous [GPUScene allocation](../GPUScene/Probes.cpp). [Probe lighting](../Shaders/ProbeLighting.h) resolves the array base through the page table and applies each pixel's word offset within that allocation. The [shared-face filter](../Shaders/ProbeFaceFilter.h) intersects the six baked side bits with the distance and tangency tests before computing the front-facing corners. An empty intersection skips the correction. Otherwise it visits only the surviving sides in axis order.

GPUScene tests candidate partitions in order of increasing group count. For each group, mask out the other corners across all octants. An axis has a fixed factor if either face is always empty or both faces match in every octant. Two fixed axes leave a single free axis, so any filtered blend remains separable after multiplying by the trilinear weights. Four parallel edges always suffice.

For each nonempty group, sample at `Σ(Wᵢ cᵢ) / Σ Wᵢ` over its corners `cᵢ`. Weight the result by the group's share of total support, then clamp after all groups have contributed. This preserves zero weights even for diagonal masks. It cannot remove leakage already present in the filtered visibilities. Brick transitions, priority, uncovered sky, [SSGI fallback](../Shaders/IRasterScreenIndirect.slang) and optional GTAO remain active.

## Inspector texture previews

The [Inspector](../../../Editor/ProbePreview.cpp) creates separate 2D targets on demand so a node can show both components at once. The [preview shader](../../../Editor/Shaders/EditorProbePreview.slang) reads the published GPU resources directly. The Editor checks the committed field hash, texture handle and preview controls before dispatching for a visible image. The controls are local to the Editor and stay out of the document, bake key and Undo. [User guide](../../../Editor/Manual/Nodes.md#inspect-baked-diffuse-lighting)

- **Irradiance** calls the rasterizer's `SampleVolume` for the scene field and world-space normal. It includes relighting, receiver bias, visibility and brick transitions. It excludes sky fallback and material response. Click a slice to evaluate the nearest base probe's SH over six faces.
- **SH atlas** shows the scene field's tiles in the physical 3D atlas. It reads the same RGB9E5 and RGBA16F textures as the lighting shader and exposes sky visibility coefficients for relightable fields. L0 uses the HDR display curve. Signed values center on gray.
- **Visibility** displays the number of contributing corners per octant or classified cell. Hover to read the unfiltered byte and its eight corner bits.
- **Reflection capture** shows a [six-face cube cross](REFLECTION_PROBE_PLAN.md#inspector-preview) with mip selection and exposure. The same display can inspect the prefiltered environment.
- **Checks.** Verify first and last slices on a nonsymmetric test volume, adjacent volumes, partial tiles and invalid corners. Test rebake, clear, undo and hidden or stale probes. A collapsed Inspector must add no per-frame pass or full-volume readback.

## Lessons from Unity's Enemies

Francesco Cifariello Ciardi's probe lighting section in *Probe-based Lighting, Strand-based Hair System, and Physical Hair Shading in Unity’s ‘Enemies’* (SIGGRAPH 2022, slides 5–57 and speaker notes) describes the 2022 implementation. The following comparisons use Foundation's FAPV v11.

The [rotunda wireframe](../../../Examples/Renderer/Probes/Bricks.cpp) follows the brick convention on slides 11–14. One box encloses 4³ nominal probe positions. Its side spans three probe intervals, including at the base level where [GPUScene](../GPUScene/Probes.cpp) duplicates shared faces and pads the last tile. A Unity *cell* on slides 13–24 groups many bricks for streaming. A Foundation `cells[i]` entry addresses a single base interpolation cell and can name its first refinement. The terms describe different scales.

The [default rotunda bake](../../../Examples/README.md#inspecting-brick-placement) on an RTX 5060 with seed 0 used 20,460 probes, 48 base tiles, 238 first-level bricks and 243 second-level bricks. Grouping the finest bricks by center height puts 95 at the steps and column bases (below 1 m), 26 along the shafts (1–3 m), 110 at the capitals and cornice (3–4.1 m) and 12 near the oculus (above 4.1 m). This gives a concrete case for testing local density control. The counts describe placement alone and say nothing about error at the moving receiver.

The [runtime lookup](../Shaders/ProbeLighting.h) groups surviving corner weights into separable samples. The 2022 talk describes warping one lookup per texture (slides 43–48). Unity SRP Core 17.7.0 offers both a warp and a grouped quality path. The [reflection controls](../../../Editor/Probes.cpp) already provide the attenuation-only option from slide 54.

### Placement and lighting experiments

1. **Refine near hard-to-sample surfaces** (slides 12–14). Unity uses an SDF to refine near surfaces and lets an artist request density locally. Compare [local cell selection](ProbeBake.cpp) with an authored minimum around a doorway or moving receiver. Measure coverage, leakage and light loss inside and outside the region before adding a separate distance field.
2. **Restrict thin-wall corrections to the affected side** (slides 49–53). A shared corner can be useful above a ceiling and leak below it. In [ProbeStressTest](../../../Examples/Renderer/ProbeStressTest.cpp), experiment with removing only the crossing corner bits from affected octants before finalizing sampling. Preserve physical validity and the unblocked side. Check shared-face recovery and empty support after the change. Compare both excess light and lost light with exact visibility across grid shifts. The notes on slide 49 say the manual invalidation feature went unused in *Enemies* itself.
3. **Reuse placement for different local lights** (slides 55–56). PRT already handles sky and sun motion. For a lamp switching between two states, lock the grid, brick indices, final positions and visibility first. Re-running placement can move bricks because the pilot and emissive scores depend on lighting. Blend two fixed SH arrays for matching probe IDs before atlas packing. Compare to a fresh bake and time the repack. If updates become expensive, measure dirty tiles before introducing the streamable pages from slides 18–24.

### Classroom2 floor discontinuities

**Test shared visibility before adding more bricks.** For this floor the largest recurring steps were between cells at the same spatial level. The red [Editor markers](../../../Editor/Shaders/EditorProbeGizmo.slang) include occluded invalid probes. They can appear over a surface that samples an entirely different set of corners.

#### What changed since the talk

The following observations use the installed Unity 6000.7.0a4 package `com.unity.render-pipelines.core` 17.7.0. Paths are relative to its `Editor/Lighting/ProbeVolume` and `Runtime/Lighting/ProbeVolume` directories.

- **Subdivision seams, slides 30–32.** The talk describes animated interleaved gradient noise in the tangent plane. In the package, `ProbeGIBaking.cs::FixSeams` also finds probes shared across levels and reconstructs their SH and occlusion from the largest adjacent brick. It filters by validity and rendering layers, interpolates in the encoded SH representation, then updates validity if it has support. Larger Unity subdivision indices mean larger bricks. At runtime `ProbeVolume.hlsl::AddNoiseToSamplingPosition` perturbs the view direction using camera right and up before lookup. `ProbeReferenceVolume.Binding.cs` supplies a TAA frame index when animation is enabled. Foundation's [BrickBlend](../Shaders/ProbeLighting.h) already fades the finer reconstruction over one fine interval, including edges and corners.
- **Dilation, slides 34–35.** In *Enemies* the team applied it to failures after virtual offset (slide 37 notes). The package defaults in `ProbeVolumeBakingProcessSettings.cs` enable offset and disable dilation. `ProbeGIBaking.Dilate.cs` selects targets by invalidity. `ProbeVolumeCellDilation.compute` gathers nearby data with inverse distance or inverse squared distance, without tracing through the intervening geometry. Defaults are one iteration over a 1 m radius with inverse squared distance and an invalidity threshold of 0.25. The SH path skips near-black L0. Foundation must preserve valid black probes. [FinalizeSampling](../../Resource/ProbeVolume.cpp) removes invalid corners from octant masks, so filling coefficients alone cannot restore their sampling weights.
- **Virtual offset, slides 36–39.** `ProbeGIBaking.VirtualOffset.cs` scales the search by local spacing. `VirtualOffset/TraceVirtualOffset.urtshader` tests 26 directions, prefers a nearby backface exit and breaks near ties using the face normal. The default search spans 0.2 of the local spacing. The selected ray advances 1.05 times the hit distance plus 1 cm when backface evidence exceeds the threshold. Foundation already [classifies and retraces](ProbeBake.cpp) using [256 rays and mesh shell information](../Shaders/ECSProbeTrace.slang). The nominal lattice stays fixed. The bake and the exact visibility check use final gather positions.

#### Floor scan on RTX 5060

The FAPV v11 bake had 32,762 probes, 260 L1 and 581 L2 bricks, a 14 × 13 × 8 base lattice, 8,192 paths and sky transfer. A standalone compute pass sampled `SampleVolume` at Y = 7.752037 m with an upward normal and 1 cm pitch. The desk region spanned X from −3.7 to 5.4 m and Z from −1.4 to 6.1 m. This scan includes hidden locations. It isolates indirect diffuse lighting from direct light, materials, AO and camera filtering.

A jump is an axis-adjacent pair with an absolute difference over 0.25 EV using `log2(max(linear luminance, 0.01))`. A long edge is a run of at least 20 consecutive parallel jumps along one grid line. Of 1,363,340 pairs, 5,705 jumped. For 4,863 of these, neither point had an L2 child. All 182 L1 interpolation cells under this region had eight valid corners. Of 3,435 jumping pairs crossing an L1 cell face without L2, 3,409 disagreed on visibility for a shared corner after remapping the raw masks to common IDs. In 2,695 of those pairs all disputed probes were unmoved.

At X = −0.525 m, Z = 0.905 and 0.915 m, the two cells share probes 5754–5757. The receiving octants have masks `0xc8` and `0xc4`. On the shared face one side accepts 5756 and 5757, the other only 5756. The weight sum drops from 0.524 to 0.079 and normalized luminance rises from 0.341 to 1.046. Pointwise visibility gives 0.341 and 0.335. The ray test itself changes sharply at Z ≈ 0.94 m, so smoothing every discontinuity would erase some real occlusion transitions.

| Isolated experiment | Jumps | Long edges | Mean absolute error | Mean excess | Mean loss |
| --- | ---: | ---: | ---: | ---: | ---: |
| Saved field, standard lookup | 5,705 | 128 | 0.12164 | 0.06665 | 0.05499 |
| Skip L2, keep receiver bias | 5,626 | 126 | 0.12811 | 0.07314 | 0.05497 |
| Fill invalid SH and PRT, keep masks | 5,705 | 128 | 0.12164 | 0.06665 | 0.05499 |
| Validity alone, bypass octant visibility | 0 | 0 | 1.43976 | 1.43470 | 0.00506 |
| Tangent noise, 2 cm, one sample | 29,082 | 1 | 0.12499 | 0.06829 | 0.05670 |
| Same noise, mean of eight samples | 7,297 | 15 | 0.12166 | 0.06661 | 0.05506 |
| Up to four X-pair samples, unchanged visibility | 5,681 | 128 | 0.12156 | 0.06661 | 0.05495 |
| Average shared corner visibility near the face | 2,528 | 21 | 0.11351 | 0.06404 | 0.04948 |
| Trace disputed corners from face quadrants | 3,690 | 27 | 0.11065 | 0.06153 | 0.04912 |
| Face rays plus 2 cm noise, mean of eight samples | 2,767 | 3 | 0.11090 | 0.06170 | 0.04921 |

The reference uses the same SH with per-point rays to valid gather positions against reconstructed opaque local glTF triangles. It measures visibility differences only. Errors are linear luminance differences over the 675,265 of 682,500 points with full reference support. Excess and loss average positive and negative differences separately over that same set. The noise test uses interleaved gradient noise to sample a tangent disk. The eight-sample result is a static average. Moving cameras, actual TAA history, normal maps and frame cost remain untested.

In the noise test the long edges became much shorter, while single-frame variation increased. The two face experiments modify only shared-corner weights in the outer quarter of L1 cells along X and Z. The ray variant samples the matching face quadrants at the upper or lower octant height and interpolates along the other tangent axis. Both use up to four X-pair samples to avoid reusing a partition built for different weights. The ray variant corrected the 5757 example but introduced 2,178 new jumps elsewhere. At 1,102 points excess light grew by more than 0.1. These are diagnostic variants.

#### Virtual offset check

The old tile center differed from the ray that measured the hit by 4.3°–15.1°. The [GPU regression](../../../Examples/Renderer/Probes/Checks.cpp) places a probe 2 cm inside and then 2 cm outside a unit cube. It checks the displacement along the actual nearest ray and the final sample position. Both paths retain 0.12 times the local spacing as clearance and 0.42 times the spacing as the displacement limit.

Three fresh Editor bakes used the same saved Classroom2 settings. The control reproduced the original grid, positions, validity and visibility masks exactly. Its SH and PRT differed from the saved field, so use the fresh control for the comparison below. Each row compares its own lighting with its own pointwise visibility reference. The scan measures only agreement with exact visibility.

| Placement | Probes | Invalid | Invalid after moving | Uncovered leaf cells | Jumps | Long edges | Mean absolute error |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Tile center, control | 32,762 | 1,557 | 227 | 1,368 | 5,681 | 126 | 0.12157 |
| Nearest ray, one move | 32,766 | 1,561 | 229 | 1,361 | 5,617 | 125 | 0.12290 |
| Nearest ray, second exit trial | 32,766 | 1,514 | 188 | 1,355 | 5,615 | 129 | 0.12271 |

The one-move fix recovered two probes and lost none at the 32,322 nominal positions shared with the control. Refinement changed elsewhere. The Z = 0.905–0.915 m step persisted. The extra exit trial retraced only probes still inside after moving and bounded the combined path length by the same cap. It recovered 41 probes at matching positions but increased the area with loss above 0.02 in the corner (8.60% to 10.19%) and blinds (19.61% to 21.27%) stress views. Keep one move. There is no consistent improvement in visibility error from changing placement alone.

#### Shared-face visibility

Run [ProbeStressTest with `--shared-faces`](../../../Examples/README.md#testing-shared-face-visibility) to compare a single static field with and without the correction. The comparison uses the regular raster lighting pass. Shared-face visibility defaults to on in the Editor and probe demo. Exact visibility bypasses the correction.

**Missed corners on a surface.** A thin slice of open space between a wall and a sloped roof may contain none of the eight octant centers. Even neighboring octants that agree can give the wrong answer there.

1. [Find cells](ProbeFaces.hpp) with a valid corner absent from all eight masks. Require a same-level neighbor with the same four probe IDs on a face containing that corner.
2. [Trace through the cell](../Shaders/ECSProbeTrace.slang) from each missed corner. Use two rays along each edge, inset by 1% and 3% of the cell, plus one body diagonal. Bias a front-facing hit by the same normal offset as shading and test the segments to all valid, relocated gathers. Keep negative observations to veto inconsistent planes.
3. Require one pair of nonparallel planes with at least two agreeing samples on each. One plane must separate all eight octant centers from the four shared corners. Both surfaces must see the same nonempty subset of one to three corners, all missed by the original octants. The two front half-spaces must predict exactly that subset on the original lattice. Ambiguous fits and inconsistent samples keep the usual lookup.
4. [Match the receiver](../Shaders/ProbeFaceFilter.h) before forwarding to a neighbor. The biased point must lie in the outer quarter next to the shared face. The original point must match either oriented plane and be in front of the other. Keep the original trilinear coordinates and require nonzero support. A miss leaves forwarding, recovery and the disagreement filter available. This path adds no runtime rays. The finite number of surface samples can still miss partial occlusion within a plane.

In the FAPV v15 shared-face table, a nonzero offset with zero side bits points to an extended record. Its descriptor contains the six original XOR side flags, eight corner bits and a three-bit side index. Two words store the planes, each with a 10+10-bit octahedral normal and a 12-bit distance from the unit cell center mapped from [-1, 1]. The XOR words follow. The reader accepts older v15 tables. Rebake to generate the new entries.

**Disputed corners across a seam.** This second correction operates on the original octant masks when no surface matches.

1. [Match corners](ProbeFaces.hpp) across each positive face at the same resolution, including adjacent bricks. For each quadrant, keep disagreements between facing octants only for valid probes with the same ID.
2. [Trace a guard segment](../Shaders/ECSProbeTrace.slang) between the two octant centers. A blocker leaves both masks alone. Otherwise trace from the face quadrant center to each disputed gather position once. Store a change only on the side that disagrees with the answer. The setup kernel reuses the bake contributor mask, alpha handling and the two existing upload and readback slots. The table uses a four-byte header per cell plus eight bytes per changed side in octant order.
3. [Filter in the outer quarter](../Shaders/ProbeFaceFilter.h) along nearly tangent axes. Keep nominal corners behind the receiver plane unchanged. Blend changes from each axis against the original weights. Fade removals as projected support on the face falls below 0.25, the weight of one of four equal corners. Preserve forward crossings, recovery and empty support. Changed weights use up to four X pairs for SH interpolation.

The following measurements describe the standalone prototype, before integration into the Editor. Its floor scan used reconstructed opaque Classroom2 geometry. Each row uses its own field's pointwise RT as reference. New jumps count pairs that were below the 0.25 EV threshold before correction.

| Field and lookup | Jumps | Long edges | New jumps | Mean absolute error | Excess | Loss |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Saved field, octants | 5,705 | 128 | — | 0.12164 | 0.06665 | 0.05499 |
| Saved field, shared faces | 2,719 | 39 | 682 | 0.11196 | 0.06360 | 0.04836 |
| Nearest ray, octants | 5,617 | 125 | — | 0.12290 | 0.06733 | 0.05556 |
| Nearest ray, guard segment alone | 3,391 | 42 | 1,278 | 0.11373 | 0.06471 | 0.04902 |
| Nearest ray, shared faces | 2,704 | 37 | 613 | 0.11337 | 0.06465 | 0.04872 |

On the nearest-ray bake, 9,230 of 24,273 disputed quadrants failed the guard. The remaining quadrants used 36,479 corner rays. The table occupied 143,052 bytes. Counting nonzero SH groups across sampled levels gave 1.740 per floor point before and 1.782 after. This excludes table reads, filtering and frame timing. All 682,500 floor points kept full support. The error averages cover the 675,267 points with full RT support.

The step at X = −0.525 m and Z = 0.905–0.915 m fell from 0.343 → 1.054 to 0.343 → 0.338, matching RT to three decimals. At Z = 0.945 m the correction still gives 0.340 while RT gives 0.875. The face test can miss a real visibility change a few centimetres inside a cell. Across the region 6,805 points lost over 0.1 more light and 599 gained over 0.1 more excess light.

**Gallery sweep on RTX 5060.** Seven cases at 384 × 240, 512 paths, seed 0, two refinement levels and a 16,384 probe cap used 21 diagonal grid shifts from −10 to +10 cm. Mean red excess changed from 0.076628 to 0.076583 and mean blue loss from 0.011605 to 0.011601. The guard alone increased the beam's area with blue loss over 0.02 from 8.62% to 17.43% at −7 cm. The receiver-plane check restored 8.62%. Mean blue loss still rose in 19 of 147 comparisons. For difficult thin geometry compare with the viewport switch off and with exact visibility. More samples inside a disputed cell could help localize a real occlusion edge.

**Noise and dilation.** The [opaque Lit shader](../Shaders/ECSLighting.slang) jitters the APV lookup along the surface using interleaved gradient noise. The Editor and both demo scenes use the [renderer default](../Shaders/RendererUBO.h) of 4 cm. A radius of zero disables noise. With TAA or FSR history, each 2 × 2 pixel quad shares one disk sample that varies each frame. Each pixel projects the sample onto its own tangent plane. A history reset uses per-pixel noise. Without temporal reconstruction the per-pixel pattern stays fixed. Volume selection and blending use the real receiver position. Exact RT and diagnostic views bypass the disk.

A single fill from up to eight valid neighbors within 1 m, weighted by inverse squared distance, changed all 1,557 invalid payloads and left the entire original scan byte-identical. Every scanned desk-region point had full support after fallback. Revisit dilation only for persistent holes after parent and sky fallback, with same-side donors and a separate flag for synthetic data.

## Planned experiments: selective APV visibility

**Keep APV as the lighting source.** Cache visibility, not irradiance. Neither fallback bakes SH into a surface atlas or switches the receiver into Lightmap mode. Changing the sky or sun must reuse visibility and update the same APV lighting as today. Keep octants as the default and as the last resort on non-RT devices. Start in [ProbeStressTest](../../../Examples/Renderer/ProbeStressTest.cpp), with transient buffers and opt-in shader variants. Defer file format and Editor changes until the measurements justify them.

### Lab 1 — Bake confidence, trace uncertain cells in hardware

1. **Establish the ceiling.** For each grid shift from −10 to +10 cm in 1 cm steps, bake once and reuse the field across modes. Record octants, full exact RT and an offline oracle that groups measured errors by original cell and level. At several error tolerances, report the minimum screen coverage of whole cells that must switch to exact to catch those errors. Never use test cameras to train the bake. Include an ordinary interior, a moving receiver and a camera traversing brick boundaries, not just the seven stress shots.
2. **Define the reference.** In [ProbeLighting.h](../Shaders/ProbeLighting.h), share the original biased receiver, valid corner IDs, actual endpoints and segment conventions between validation and exact shading. Audit blocker policy first: the live diagnostic forces opaque mesh hits, whereas baked visibility can respect contributor flags and material coverage. Start with matching opaque static blockers. Report mismatches separately; a moving blocker cannot be predicted by static confidence. Exact RT measures interpolation error, not ground-truth irradiance.
3. **Validate after final placement and mask processing.** In [ProbeBake.cpp](ProbeBake.cpp) and [ECSProbeTrace.slang](../Shaders/ECSProbeTrace.slang), sample independent receivers on intersecting surfaces, near faces, edges and thin blockers, plus stratified free space for moving objects. Include representative normals and offsets. Compare the complete octant path (including forwarding and recovery) with exact visibility. Align by probe ID, not local bit, and measure half the L1 distance between normalized weights. Track empty support, changes in parent fallback and high-error outliers separately. Mark undersampled cells uncertain. Compare against a disagreement-only classifier: identical masks can miss a thin wall. Retain continuous scores for threshold sweeps; deploy a single decision bit per original cell, including parents, for the first trial.
4. **Dispatch per contributing level before `ForwardOctant`.** For an uncertain cell use the original exact path for all valid, nonzero-weight corners. Otherwise leave octant handling unchanged. Preserve `AddLevel`, volume blending and sky fallback. Compile a no-ray-query variant requiring no TLAS. Compare the existing diagnostic loop against reconstructing a binary mask and using the 256-entry partition LUT in [Probes.cpp](../GPUScene/Probes.cpp). Verify equivalent weights before timing. Only try finer per-octant or per-corner decisions if whole-cell coverage is too high; never mix bits from different cells.
5. **Decision gate.** Plot residual red excess and blue loss (coverage above 0.02, mean and peak), missed high-error pixels, temporal jumps, fallback pixels, rays per pixel, GPU lighting time at 1080p/1440p, bake overhead and bytes versus threshold. Show classifier misses, selected source and ray count as overlays. Check forced-off matches octants and forced-on matches exact, including zero masks and mixed levels. Prefer the simplest classifier that improves both error tails on held-out views and costs less than full RT. If even the oracle needs near-full coverage, change granularity before tuning the classifier.

### Lab 2 — Surface visibility atlas, not a lighting atlas

1. **Reuse surface parameterization only.** Use [LightmapAtlas.cpp](../../../Asset/LightmapAtlas.cpp) and [LightmapBake.cpp](LightmapBake.cpp) for unique per-instance charts, coverage, positions and normals. Start with one volume, one level and static opaque geometry. Bake exact valid-corner visibility at covered texel centers using Lab 1 conventions. Try a dense atlas first, then restrict allocation to charts or tiles serving uncertain cells. Bind UVs and atlas independently of `RasterLightmap`. Keep movable, skinned and uncharted receivers on the ordinary APV path.
2. **Make lookup identity explicit.** An R8 mask is only the payload. A bit refers to one corner of one original cell. Start with a separate cell ID and invalid sentinel, with volume/layout identity in the binding. A valid zero mask is not a cache miss. Use integer point loads, chart-safe padding and no ordinary filtering or mip averaging. Reject uncovered, ambiguous, mismatched or stale entries. Test UV seams, subtexel blockers, opposite sides, mapped normals and bias-induced cell changes. Matching cell IDs do not guarantee agreement within a texel; measure that residual and flag mixed footprints using additional validation samples.
3. **Extend to adaptive fields.** Resolve each participating base, brick and child level independently with its own mask and identity, or explicitly miss unsupported levels/volumes. Recompute trilinear weights at the live position; reuse the binary mask partition path. For uncertain cells prefer a usable surface entry, then HW RT if enabled, then ordinary octants. Allow forcing atlas-only fallback without RT for comparison. Bypass static entries for known dynamic occlusion changes when live visibility is required.
4. **Decision gate.** Sweep texel density. Compare octants, atlas without RT, atlas plus RT, Lab 1 and full exact on the same field. Report hit and rejection reasons, residual leakage and loss, saved rays, binding/G-buffer cost, atlas bytes including IDs and padding, and GPU time. Verify sun/sky changes without rebaking, moving objects, stale data and non-RT runtime loading. Invalidate on changes to receiver geometry/transforms, UV packing, blockers, APV layout, probe positions/validity or visibility conventions, not on relighting alone. Only then design optional versioned persistence, cook/load checks and Editor diagnostics; old assets must still render with octants.

### Optional later lab — Non-RT scene queries

Defer until Lab 2 identifies enough unresolved receivers to justify a new representation, or another rendering feature needs it. Replay the same difficult segments against local voxel occupancy and distance fields, with HW RT as reference. Measure grazing rays, thin surfaces, self-hits, unresolved steps, bandwidth, storage and update cost on target hardware. Keep unknown results distinct from blocked segments. Evaluate a shared representation for other effects or dynamic GI separately: static blocker data alone cannot represent moving occluders or changing radiance. No software tracing dependency for Labs 1–2.

## Delivery and acceptance

1. **GPUScene and file round-trip.** Upload a synthetic constant field. Test handles, bounds, corrupt blobs, replacement under GPU load, reset, two views and the zero-probe path. Verify shader layouts and unchanged legacy callers.
2. **Static bake in both callers.** Add `ExampleRenderer_Probes` and basic Editor bake, cancel, load and clear controls. Use one uniform brick level. Verify a white environment, black enclosure, colored bounce, emissive lighting, direct-light exclusion and moving receivers against Progressive PT. Compare one large batch with multiple smaller batches including a partial final batch, allowing for FP32 reduction order. Verify a unit white sky yields unit diffuse response before albedo. Compare a fresh bake with a cold load on the non-RT raster path. Check Progressive PT for regressions after shader extraction.
3. **Adaptive placement and validity.** Test all 256 masks, zero surviving weight, tile boundaries and parent fallback. Compare wall leakage, doorway response and moving receivers with exact visibility. Record residual disagreement, resident bytes and full-resolution gather time. Use the two-room example and Classroom with the same camera and lighting per comparison.
4. **Sky and sun relighting.** Test L0 and L1 sky input against rotated HDRIs and PT. Test sampled sun directions and intermediate angles through a narrow window. Report errors separately for sampled and interpolated directions. Require an explicit supported sun trajectory and flag out-of-range requests. Verify unchanged frames skip resolution and multiple views share it.
5. **Persistence and shipping.** Store authoring settings and a portable derived-asset reference in `.fndoc`. Embed validated data in `.fscn` with a static freeze option. Hash stable contributor content, transforms, materials, lighting policy, bake parameters and format version. Include fixed lighting in static keys and exclude runtime relighting inputs from relightable keys. Report missing or stale assets and test save, reopen, cook and load. Record bake time, peak memory, resident bytes and GPU sampling and relighting costs.

**Scope.** The APV plan covers diffuse fields and their Inspector integration. [Local reflection captures and environment filtering](REFLECTION_PROBE_PLAN.md) and [static SH lightmaps and export](LIGHTMAP_PLAN.md) have separate plans. Lightmap UV generation, lightmap packing and a new shadow-map backend remain separate work.
