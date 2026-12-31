# Large-world streaming for Foundation

**Status** — Proposed. Start with the precision experiment in Stage 0. The measurements below describe one Tower export. All stages are open.

**Goal** — Keep an editable scene responsive when its finest geometry and baked lighting exceed the available GPU memory. A camera on the tower should see a stable skyline while resolving the ladder in front of it. A second viewport at street level should be able to request its own detail.

**Scope** — Stream cooked rendering data. Keep the existing scene document, object identity, authoring workflow and small-scene path. Gameplay partitioning, simulation, a new world coordinate system and a general-purpose virtual filesystem are outside this plan. Ship each stage independently. Stop when the measured scene fits its budgets at the required quality.

## What Tower tells us

| Observation | Implication for the first experiments |
| --- | --- |
| One building primitive spans about 3,897 m. Simulating the current [position packing](Source/Resource/Mesh.cpp) on seven building primitives gave horizontal steps of 45–59 mm and 702 newly degenerate triangles. | Compare source, cooked and locally quantized positions. These are estimates from the source export. Confirm the actual cooked output and identify the surfaces that flicker. |
| The probe bounds span roughly 4,007 × 457 × 3,980 m. At 2 m spacing filling the [world-aligned bounds](Editor/Scene.cpp) would require 2,005 × 231 × 1,992 = 922,604,760 base probes. | SH alone would exceed the [1 GiB file limit](Source/Resource/ProbeVolume.cpp). Separate boxes can omit the gaps. Fully covering these bounds would also require partitioning the bake. |
| [Meshlet LOD](Source/Renderer/Shaders/ECSCullMeshlets.slang) and [two-stage Hi-Z](Source/Renderer/Rasterizer.cpp) already reduce drawing work. The [overdraw view](Source/Renderer/Shaders/EPSOverdrawDebug.slang) normalizes by the frame maximum. | Measure resident bytes separately from visible work. Compare absolute fragment counts on a fixed scale across frames. |
| [Static ray LOD](Source/Renderer/GPUScene/StaticMeshLOD.cpp) uses one object-space error threshold. [Acceleration structure updates](Source/Renderer/GPUScene/AccelerationStructures.cpp) already skip clean dynamic BLASes and can reuse a clean TLAS when there is no dynamic geometry. | Measure instance preparation, TLAS work and BLAS work separately. Test a moving character against a large stationary background. |
| Extending fog range exposed unstable history for very small extinction in RGBA16F. | Keep the [thin-fog regression](Examples/Renderer/Volume.cpp) as a control. Decide on cascaded grids from spatial error after history is stable. |

An APV comparison needs a published probe field **and** coverage at the receiver. Record both. Without coverage, [raster lighting](Source/Renderer/Shaders/ECSLighting.slang) can fall back to sky irradiance. Keep that image as a separate baseline.

## Stage 0 · Establish a reference and test local precision

- [ ] Create a small procedural fixture with repeated facades, known gaps, a shared boundary and an intentionally coplanar pair. Place copies near the origin and several kilometres away. Keep Tower as an optional local stress scene. CI should run without its assets.
- [ ] Capture the same camera path with fixed resolution, exposure, jitter sequence and lighting. Include a stationary close-up, rooftop panorama, descent into an alley, fast turn, teleport and two separated viewports. Save the camera transforms, render settings, device, revision and cold/warm cache state.
- [ ] Compare unquantized positions, the existing mesh frame and 64 m / 256 m local frames **with all data resident**. Count newly degenerate triangles, maximum world-space error per axis, shared-edge mismatches and interior pixel ID changes under a small camera motion. Exclude expected silhouette changes.
- [ ] Keep infinite reverse-Z and D32F for the first comparison. Inspect duplicate faces and coplanar overlays separately. If translating the same fixture still changes visibility, test camera-relative vertex transforms, culling and previous-frame motion together before considering wider coordinates.

**Exit** — A reproducible report distinguishes asset overlap, position packing and projection error. A local frame must preserve the fixture's intended gaps without introducing boundary cracks. A precision fix can ship here even if paging never ships.

## Stage 1 · Page lifetime and budget accounting

Start with one sparse directory and a simulated page reader. Reuse the mapped product readers and frame-safe publication model from [asset and texture streaming](ASSET_STREAMING_PLAN.md). Keep the current texture scheduler operational throughout.

- [ ] Let each producer choose its spatial scale. A world cell indexes intersecting products. A product can span cells and a page can contain several bricks or meshlet groups. Deduplicate requests by product ID, revision, payload kind and page ID. Use signed coordinates and floor division across world zero.
- [ ] Store page bounds, byte range, decoded size, dependencies and a fallback reference in a versioned cooked directory. Validate ranges, dependency cycles and sizes before allocation. Keep existing resident products readable. Rebuild only products affected by a format change.
- [ ] Merge demand from all views once per scene frame alongside [GPUScene texture feedback](Source/Renderer/GPUScene/TextureStreaming.cpp). Reserve minimum coverage first. Rank optional detail by projected error, recent use, anticipated motion and secondary-ray demand. Limit promotions per frame and delay eviction to prevent oscillation.
- [ ] Track resident, pending and retiring allocations without double counting. Include pinned fallbacks, replacement overlap, atlas padding and BLAS storage. Budget CPU cache, staging, upload bandwidth and AS scratch separately. Reserve headroom for transient render targets. Expose the minimum footprint if pinned data alone exceeds the budget.
- [ ] Read and decode on workers. Publish a complete mapping at a scene frame boundary after upload and dependencies are ready. Retain old mappings until their last GPU use completes. Reject stale completions after unload, recook, undo or slot reuse. A failed read keeps the previous representation and reports the product and page.

**Exit** — Inject latency, out-of-order completion, failed reads and repeated scene replacement under a tiny budget. Require zero stale mappings, premature reuse, unbounded queues or device-wide waits during interactive streaming. An impossible minimum budget must fail explicitly.

## Stage 2 · Sparse APV cells

This is the first real paging consumer. Keep one logical diffuse field and the existing **1× / 3× / 9×** placement levels. Start with 9 m / 3 m / 1 m spacing in a street fixture. A streaming cell groups bricks. The existing [FProbeVolume](Source/Resource/ProbeVolume.hpp) interpolation cell has a different job.

1. **Sparse placement (resident).** [FAPV v15](Source/Renderer/Rasterizer/APV_PLAN.md) enumerates covered base cells and shares vertices across tiles. The placement test moves a disjoint box several kilometres away while keeping the same coverage and local detail levels. All occupied tiles remain resident. Paging and bounded baking are separate steps.
2. **Bounded bake.** Separate the total baked probe count from the per-batch working set and runtime resident budget. Bake tiles in batches with a shared border for placement, relocation, visibility and dilation. Give shared lattice vertices deterministic ownership. Keep required off-tile occluders and emitters available to bake rays. Record peak working memory and invalidate dependent neighbours after edits.
3. **Resident reference.** Compare a fully loaded tiled field with the same placement in the existing baker. Inspect validity, face continuity, missing support, leakage and lost light. Keep SH, PRT and visibility data for each brick at matching revisions.
4. **Runtime paging.** Pin coarse coverage for the visible district and skyline. Stream finer bricks into a bounded [probe atlas](Source/Renderer/GPUScene/Probes.cpp) through indirection. Fall back to a resident ancestor on a miss. Distinguish missing detail, uncovered space and invalid probes in the Editor. Measure dirty tile uploads during sky relighting.

**Exit** — With all pages loaded, reproduce the resident reference within the measured packing tolerance. Under pressure, crossing a cell boundary must retain coarse lighting with no uncovered frame inside pinned coverage. Add another subdivision level only if the finest resident spacing still misses a measured lighting target.

## Stage 3 · Raster geometry and HLOD pages

- [ ] Extend the [rigid mesh cook](Asset/Importer/Mesh.cpp) with independently readable page groups. Keep the DAG roots, bounds, error metadata and a complete coarse cut resident. Start with the existing meshlet hierarchy. Evaluate district proxies only if the sum of all roots is too large.
- [ ] Request the desired cut before clamping to residency. Render the finest complete resident cut. Keep a parent until every required replacement and shared dependency is ready. Test eviction in reverse. Reuse Hi-Z to prioritize requests and retain a conservative fallback through disocclusion.
- [ ] Apply the Stage 0 quantization result to page boundaries. Preserve consistent decoded border positions across materials, neighbouring pages and LOD transitions. Keep editor picking, material lookup and motion history tied to stable source identities across relocation.

**Exit** — Force one missing child, turn the camera rapidly and split the viewport. Require continuous coverage, no double drawing of replacement groups, correct picking and convergence to the resident cut when the budget permits.

## Stage 4 · Ray geometry and acceleration structures

- [ ] Use separate ray demand for shadows, reflection, GI and volume lighting. Keep an off-screen occluder and an emissive facade in the test. A raster visibility miss alone cannot evict their ray representation.
- [ ] Start with per-region static cuts and a conservative coarse BLAS fallback. Publish geometry, BLAS references, hit reconstruction data, material mappings and emissive sampling tables together. Retire the old set after all referencing TLAS submissions complete.
- [ ] Profile a static flythrough, rigid instance motion, one skinned actor and heavy churn. Count dirty BLASes, refits, rebuilds, instance bytes rewritten and TLAS timings. Try dirty instance ranges before splitting acceleration structures. Include traversal cost and shader complexity in that decision.

**Exit** — A moving actor leaves static BLASes intact. Streaming cannot open shadow holes, leave stale hit IDs or remove off-screen emitters. Compare full-detail ray hits and lighting against the original static cut at zero error.

## Cross-stage correctness and release checks

| Area | Required check |
| --- | --- |
| Progressive PT and baking | Pin a declared geometry and material detail set before accumulation. Restart accumulation if the set changes. Progressive PT may use an explicitly selected coarser reference. [Baking requires zero static mesh error](Source/Renderer/Rasterizer/BakeScene.hpp). Report insufficient capacity before starting a bake. |
| Temporal reuse | Track content changes separately from physical relocation. Update [surface and froxel history](Source/Renderer/GPUScene.hpp) when their inputs change. Check disocclusion, stale GI and fog trails. Count history resets during ordinary page churn. |
| Volumes | Run the [froxel tests](Examples/README.md) and compare near fog plus distant clouds at fixed memory against the [single-grid baseline](Source/Renderer/FROXEL_PLAN.md). Test cascades only if range and slice redistribution cannot meet both targets. Density texture paging is a separate decision. |
| Editor and runtime | Share residency decisions across views. Save and reopen with pages missing. Verify undo, selection, scene replacement and cancellation preserve authored objects. Keep physical page slots out of documents. |
| Small scenes | Run a fully resident indoor scene with streaming disabled and enabled. Compare output, startup time, steady-state CPU/GPU cost and memory before enabling defaults. |

For each stage, keep a **fully resident run**, a **budget that fits the working set** and a **forced-pressure run** on the same path. Record CPU and GPU frame times (median, P95, P99), peak bytes by state, bytes uploaded per frame, time to first complete coarse image, time to requested detail after a teleport and frames spent on fallback. Compare image error against the same renderer at full residency. Use Progressive PT separately to evaluate lighting quality.

Choose numeric performance targets from Stage 0 measurements on the test device and record them with each result. Default enablement requires a repeatable improvement under pressure, no correctness failures and an acceptable small-scene cost. Keep independent switches for APV, raster geometry and ray geometry until each passes.
