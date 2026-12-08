# Rasterizer baked diffuse GI

**Status** — The first two milestones have a working static implementation. Adaptive placement, visibility weighting, relighting and scene cooking are planned.

## Current implementation

The [two-room example](../../../Examples/Renderer/Probes.cpp) and **Render → Diffuse probes…** in the Editor use [ProbeBake](ProbeBake.hpp). See the [run instructions](../../../Examples/README.md#baked-diffuse-probes). The remaining sections describe the target architecture.

- Version 1 of `.fapv` stores a uniform, cell-centered grid. Each 56-byte probe stores nine RGB half-float SH coefficients convolved with the cosine kernel and divided by π. The last half is reserved. The asset contains the fixed sky, visible emission and diffuse bounce lighting from all committed lights. Direct analytic light remains live.
- `ProbeBake::Begin` borrows the committed GPUScene and copies the mesh selection into a GPU mask. Keep the scene and its resources alive and unchanged until finish or cancellation. A change to the tracked scene tables cancels the job. Each `Advance` waits for one batch of up to 2,048 probes and 64 paths per probe. The compute shader reduces SH contributions per workgroup. The CPU accumulates FP32 sums and packs the final field. Independent scene snapshots and asynchronous readback remain future work.
- Use `BakeProbeVolume` for blocking jobs, or `Begin`, `Advance`, `Finish` and `Cancel` for interactive jobs. Use the [asset codec](../../Resource/ProbeVolume.hpp) for files and memory. Upload the result through `GPUScene::Upload`, put its handle in `BeginScene`’s `probeVolumes` span, then call `EndScene`. Rebuild the raster graph when switching between zero and nonzero volumes. Retire replaced handles through GPUScene.
- Rasterizer trilinearly samples the first containing volume, falls back to environment diffuse outside it, and disables screen-space diffuse GI for that view. No probe pass runs without a committed field. Thin walls can leak and moving receivers do not cast baked shadows. The Editor keeps a manually loaded field for the current scene session. Rebuild after changing geometry, materials, lights or sky.

## Target design

Bake an adaptive probe volume (APV) against static scene contributors. Static and moving surfaces sample the same world-space irradiance per pixel, including on devices without ray queries. Offer a fully static bake and a relightable bake for changing skies and a designated sun. Keep direct analytic lighting and shadows in the existing raster path.

The first end-to-end test is a bright room and a dark room separated by a thin wall. Light should enter through the doorway. A moving matte sphere should pick up the change in lighting without contributing a permanent shadow to the bake. Save the result, restart, and reproduce it with ray tracing disabled.

## Ownership and dependencies

**GPUScene owns all resident probe data.** The Rasterizer produces and samples it. Applications author the inputs and decide when to bake, save, load or discard a result.

| Owner | Responsibility |
| --- | --- |
| `Foundation_ResourceData` | CPU-owned probe asset, format version, validated blob encoding and decoding. No device or application pointers in the file. |
| `Foundation_GPUScene` | Versioned probe handles, residency, uploads, committed volume records, resolved irradiance, resource imports, synchronization and retirement. |
| `Foundation_Rasterizer` | Public bake and load helpers, placement, tracing, projection, relighting, raster lookup and debug views. Keep these under `Source/Renderer/Rasterizer` with shaders in the renderer shader target. |
| Renderer shader includes | Share camera-independent hit decoding, opacity, material texture reads, light sampling and shadow queries with Progressive PT. The Rasterizer owns a dedicated diffuse bake loop. Camera generation, film accumulation, picking and adaptive image sampling stay in Progressive PT. |
| Example and Editor | Use the same public entry points. Each supplies a committed GPUScene, contributor selection, volume settings and job scheduling. Only the Editor deals with documents, Undo, projects and cooking. |

Preserve the [target dependency direction](../CMakeLists.txt). Neither GPUScene nor Rasterizer needs to link the Progressive or Realtime PT targets. A minimal Rasterizer-only link test should catch accidental dependencies hidden by the existing Example helper library.

### GPUScene contract

1. Add a versioned `ProbeVolumeHandle` and overloads for upload, readiness checks and retirement. Follow the existing [GPUScene lifecycle](../GPUScene.hpp), including collection, reset, memory diagnostics and failure reporting.
2. Add a dedicated `GSProbeVolume` table, separate from fog volumes. Extend `BeginScene` with a default-zero probe count, resolve handles into the new rows, and publish ranges and revision through `EndScene`, `UpdateResult` and `RendererUBO`. Include bounds, world-to-grid mapping, subdivision levels, flags and references to resident data.
3. Store brick indirection, probe offsets and validity, interpolation visibility, optional transport and resolved SH in GPUScene. Use its paged buffers for indexed data and its texture pools for filtered atlases. Keep bulk allocations stable across ordinary table commits. Expose imports through `CreateGPUSceneRendererResources` and typed shader access through `IGPUScene.slang`. Declare graph reads and writes even when accessed by device address.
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

Start with 4,096 paths per probe, 64 paths per batch and up to four diffuse surface interactions as adjustable defaults. Seed a scrambled sequence by stable probe ID, bake seed and absolute sample index. Changing the batch size or pausing the job must preserve the sample set. Bound scratch memory by the active batch. Keep reduction separate so each tracing lane need not carry a full transfer matrix. Cancel between batches without publishing partial output.

### Path estimator

1. Sample the full sphere uniformly at the probe. There is no receiver normal yet. Record the first covered geometry hit for visibility even if it scatters no diffuse light. Ignore analytic light shapes for this distance.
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

**Static mode** traces the chosen environment and sun directly and stores only resolved irradiance plus the spatial lookup and visibility data. It needs no transfer matrices. Allow a relightable volume to be frozen at cook time as well. That result retains its basis approximation.

**Relightable mode** keeps the three sky and static terms plus optional sun samples. Preserve raw radiance SH alongside the existing convolved environment coefficients in [environment preparation](../../Resource/Precompute.cpp), GPUScene and the Editor environment cache. Refresh resolved probes on asset, sky, tint, rotation or sun changes. Changing the camera never triggers relighting.

For sizing, the three baseline FP16 terms cost 18 + 216 + 54 = 288 bytes per probe before alignment. Resolved RGB SH adds 54 bytes and each RGB sun response adds another 54. Budget visibility, indirection, padding, temporary memory and in-flight replacements separately. Expose the estimate before baking.

## Placement, interpolation and raster integration

- Start with a uniform layout in the final brick format. Use 4 × 4 × 4 probes per brick, sharing three cell intervals on each axis. Subdivide by three near static geometry and where independent validation samples show high reconstruction error. Bound depth and storage. Preserve shared boundary values and test coarse-to-fine transitions. Start with one authored axis-aligned volume and support multiple non-overlapping records in the scene table.
- Classify probes using backface and clearance tests, relocate within bounded offsets, then retrace. Mark unresolved probes invalid. Store directional first-hit distance moments in a filtered octahedral atlas, initially 8 × 8 interior texels with seam borders. Normalize distances to a finite local range before squaring and packing.
- Weight eight neighbors by spatial interpolation, validity, surface orientation and estimated visibility from each relocated probe to the biased receiver. Normalize surviving weights. Prefer a valid coarser neighborhood if local coverage fails. Flag holes in debug views and avoid injecting unoccluded sky into enclosed spaces. Blend to existing lighting at the outer boundary. Compare against exact ray visibility in a debug-only mode.
- Integrate a shared diffuse lookup in [base raster lighting](../Shaders/ECSLighting.slang) and [deferred composition](../Shaders/ECSRasterScreenCompose.slang), including [screen lighting helpers](../Shaders/IRTScreenIndirect.slang). APV replaces diffuse environment lighting in coverage. Initially select APV or SSGI per view. Preserve direct RT shadows, SSR, specular IBL and emissive surface appearance. Keep GTAO optional and limited to short-range detail. Check for double darkening.

## Delivery and acceptance

1. **GPUScene and file round-trip.** Upload a synthetic constant field. Test handles, bounds, corrupt blobs, replacement under GPU load, reset, two views and the zero-probe path. Verify shader layouts and unchanged legacy callers.
2. **Static bake in both callers.** Add `ExampleRenderer_Probes` and basic Editor bake, cancel, load and clear controls. Use one uniform brick level. Verify a white environment, black enclosure, colored bounce, emissive lighting, direct-light exclusion and moving receivers against Progressive PT. Compare one large batch with multiple smaller batches including a partial final batch, allowing for FP32 reduction order. Verify a unit white sky yields unit diffuse response before albedo. Compare a fresh bake with a cold load on the non-RT raster path. Check Progressive PT for regressions after shader extraction.
3. **Adaptive placement and visibility.** Add subdivision, relocation, distance moments and visualization of bricks, validity, weights and indirect-only output. Measure wall leakage, doorway response, boundary discontinuities and storage against a uniform grid and the exact-visibility reference.
4. **Sky and sun relighting.** Test L0 and L1 sky input against rotated HDRIs and PT. Test sampled sun directions and intermediate angles through a narrow window. Report errors separately for sampled and interpolated directions. Require an explicit supported sun trajectory and flag out-of-range requests. Verify unchanged frames skip resolution and multiple views share it.
5. **Persistence and shipping.** Store authoring settings and a portable derived-asset reference in `.fndoc`. Embed validated data in `.fscn` with a static freeze option. Hash stable contributor content, transforms, materials, lighting policy, bake parameters and format version. Include fixed lighting in static keys and exclude runtime relighting inputs from relightable keys. Preserve older scenes, report missing or stale assets and test save, reopen, cook and load. Record bake time, peak memory, resident bytes and GPU sampling and relighting costs.

**Review boundary.** Milestones 1–2 exercise the full ownership and bake cycle in both clients. The remaining milestones complete APV. Future lightmapping can reuse the integrator and job scheduling with surface receivers. UV generation, atlas packing, reflection probes and a new shadow-map backend are outside this plan.
