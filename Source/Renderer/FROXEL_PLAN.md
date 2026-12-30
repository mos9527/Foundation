# Froxel lighting and adaptive voxel-based transparency

**Status — prototype.** All four paths are available in the [examples](../../Examples/README.md#forward-transparency-and-avboit) and Editor. Renderer defaults are froxel fog and stochastic coverage. The [Cornell example](../../Examples/README.md#froxel-fog) enables the grid and selects RealtimePT gather or Raster with an automatic APV bake. The sampled grid bounds direct draws and gather rays per frame. It cannot guarantee a constant GPU time. The checklist below describes the full rollout. A box stays open when only some of its requirements have been tested.

| Stage | Depends on | First result to demonstrate |
|---|---|---|
| A. Grid and diagnostics | — | Inspect a synthetic slab at any depth in either renderer, including on a device without ray queries in Raster. |
| B. RealtimePT volume lighting | A | A moving light illuminates fog directly and through a colored wall bounce. Measure both costs separately. |
| C. Raster forward transparency | Existing Raster | Draw the same panes with stochastic coverage or deterministic forward blending. Establish a per-pixel reference for intersections. |
| D. Raster AVBOIT | A and C | Shuffle the transparent draw order without changing the image beyond rounding. Use B's fog integration for the combined test. |

Develop C independently of B. D can run with no fog, no SHaRC and no ray tracing. Only the mixed fog and transparency case requires the fog prefix from B. Keep [ProgressivePT](Shaders/EPathTracingProgressive.slang) as an independent transport reference.

## Prototype results

These measurements predate the per-view memory budget, adjustable slice distribution, depth culling, temporal lighting and cubic resolve. The old doubling rule can give a different grid at the same requested tile width.

**2026-12-21, Vulkan Release, Radeon RX 9070 XT, Windows driver 32.0.32015.12012.** These are smoke tests on one machine. Run [Volume](../../Examples/Renderer/Volume.cpp) with `--scene=plumes --profile --width=1920 --height=1080 --samples=64 --capture=frame.png` on the original two plumes. The table sums the fog passes' GPU timestamps over 56 frames after eight warm-up frames. Times exclude the surface renderer, tonemapping, readback and the SHaRC update shared with the surface tracer. The march uses 25% scale and 48 steps. The grid uses 16 px and 64 slices. The images differ in spatial detail, especially near thin plumes. These timings do not establish equal-quality speedups.

| Renderer | Analytic lights | Fog path | Median ms | p95 ms |
|---|---:|---|---:|---:|
| Raster, no ray shadows | 1 | March | 0.3110 | 0.3542 |
| Raster, no ray shadows | 1 | Grid, exhaustive | 0.0750 | 0.0832 |
| Raster, no ray shadows | 8 | March | 1.0137 | 1.1656 |
| Raster, no ray shadows | 8 | Grid, exhaustive | 0.1285 | 0.1388 |
| Raster, no ray shadows | 64 | March | 7.0458 | 7.1482 |
| Raster, no ray shadows | 64 | Grid, exhaustive | 0.2872 | 0.3000 |
| RealtimePT | 8 | March | 1.0444 | 1.0651 |
| RealtimePT | 8 | Grid, exhaustive | 0.1767 | 0.1909 |
| RealtimePT | 8 | Sampled direct + ambient | 0.1737 | 0.1767 |
| RealtimePT | 8 | Sampled direct + gather | 0.1884 | 0.1926 |
| RealtimePT | 8 | Sampled direct + interleaved gather | 0.1820 | 0.1974 |

Use `--mode=raster --no-ray-shadows` or `--mode=realtime`. One sun plus `--lamps=0|7|63` gives the light counts above. For exhaustive lighting use `--raster-fog-lights=0` in Raster or `--froxel --fog-lighting=0` in RealtimePT. For sampled lighting use `--raster-fog-lights=1` or `--fog-lighting=1|2|3`, respectively. Separate readback with `--metrics` found **1,467 active cells out of 522,240** at 1080p. The two RGBA16F fields occupy 8,355,840 bytes before allocation padding and history. This sparse scene explains why the incremental cost of gathering is small. In a 720 × 480 full-update capture at frame 64, 294 active cells produced 112 SHaRC hits, 19 fallback estimates and 163 environment misses. Interleaving updated 71 cells on that frame. Invalid history forces a refresh, so a cut can still refresh all active cells.

The jittered analytic slab test at 64 slices measured maximum absolute errors of 0.00122 in perspective and 0.00094 in orthographic projection. Every stored transmittance was finite and nonincreasing. The original plumes Raster march and single-frame stochastic OIT captures were byte-identical to the pre-change PNGs. The SHaRC update now applies the existing infinite-light MIS weights on BSDF misses. This also changes the shared surface cache when froxel fog is off.

**Cornell showcase.** The Raster grid samples the same visibility-filtered APV as the opaque surfaces. The [fog evaluator](Shaders/ProbeLighting.h) replaces the three diffuse SH band factors with the corresponding Henyey–Greenstein factors. Analytic direct light stays live. At 720 × 480, `--test-cornell` found 4,199 occupied cells in the wall-bounce preset. The isolated direct term was zero. The left plume was predominantly red and the right green. Disabling only fog's probe contribution brought the total source to zero. The same check passed with a saved field and `--no-ray-shadows`.

For a separate 1080p run of the mixed Cornell preset on the same GPU, use `--profile --width=1920 --height=1080 --samples=96 --capture=frame.png`. The 256-cell axis limit coarsens the requested 6 px tiles to 12 px, yielding 160 × 90 × 144 cells. The table reports the fog chain over 88 frames with live ray shadows. Raster uses the high APV preset, full-resolution tiled direct shadows and no SSR, SSGI, GTAO or RELAX. Bake time is excluded. With a warm pipeline cache, the static bake took 1.91 s for the wall bounce, 2.61 s for the mesh emitter and 2.87 s for mixed lighting. The legacy march has no indirect light in this room. These comparisons include differences in lighting and resolution.

| Renderer | Additional switches | Median ms | p95 ms |
|---|---|---:|---:|
| Raster | `--march` | 0.1932 | 0.1961 |
| Raster | `--no-fog-apv` | 0.1456 | 0.1627 |
| Raster | Grid with APV (default for Cornell Raster) | 0.1576 | 0.1636 |
| RealtimePT | `--march` | 0.1973 | 0.2004 |
| RealtimePT | `--fog-lighting=1` | 0.2567 | 0.3070 |
| RealtimePT | `--fog-lighting=2` | 0.2650 | 0.5295 |

The [OIT reference](../../Examples/Renderer/OIT.cpp) captures the shaded fragments before blending. With nine layers at alpha 0.24 and 321 × 181, the table reports scene-linear RGB RMSE against CPU per-pixel sorting in FP64 over the entire frame. Shading and fog are identical inputs to the reference and the tested compositor.

| Scene | Forward | Adaptive AVBOIT |
|---|---:|---:|
| Separated panes | 0.000087 | 0.001808 |
| Crossing ribbons | 0.039447 | 0.009802 |
| Nested shells | 0.042032 | 0.011140 |
| Panes and two fog banks | 0.000098 | 0.001540 |

Fixed-grid ribbons measured 0.010199. Reversing or shuffling the adaptive ribbon draws changed the tonemapped RGB channels by at most one 8-bit code value. FP16 addition still depends on order. The low-resolution splat can miss silhouettes and cannot order fragments in one cell. The grid uses a Q16 optical-depth cap of 32, an exclusive prefix, a weight floor of 1e-6 and full-resolution background attenuation. Raster shadow rays accumulate fractional transmittance through post-opaque layers.

A second 1080p run used `--uniform` to place the camera inside a constant medium. The grid covered 48 m along the camera axis, while the march ran to the surface or box exit. All 522,240 cells were active at density 0.05. At density zero none were active. Neither case reported invalid cells. With 8 analytic lights in RealtimePT, the fog chain measured as follows.

| Uniform medium | Median ms | p95 ms |
|---|---:|---:|
| March | 1.4610 | 1.4688 |
| Grid, exhaustive | 0.3295 | 0.3383 |
| Grid, sampled direct + ambient | 0.3114 | 0.3177 |
| Grid, sampled direct + gather | 0.4356 | 0.4765 |
| Grid, sampled direct + interleaved gather | 0.4152 | 0.4350 |

At high extinction (`--uniform --density=20`, Raster, one sun, no ray shadows), early termination narrowed the median gap to 0.1004 ms for the march versus 0.0814 ms for the grid. At 3840 × 2160 the default plumes with the same Raster settings occupied 5,813 of 2,073,600 cells. The grid took 0.1832 ms median over 32 warm frames. A fixed tile size still scales with resolution.

**Remaining checks.** Test animated lighting and media, camera cuts, multiple views, mesh shader hardware without ray queries, saturation and matched-error 4K measurements. The current history key rejects whole-scene shading and volume edits. This favors correctness over reuse during animation. The fallback at a gather hit is diffuse. The gather traces triangle geometry, and the sky baseline uses L0. There is no multiple scattering or feedback from the fog into surface GI. Ray and density-tap counters, a strict refresh quota and finer history rejection remain open.

## Baseline paths

- [Raster](Rasterizer.cpp) builds the froxel field before Lighting when that pass writes the final opaque color. Lighting samples the field for both surfaces and sky. Screen lighting, fog inspection views and the legacy march retain a separate composite. The Volume profiler excludes work fused into Lighting.
- [View culling](FogVolume.cpp) tests the transformed volume box against the jitter-expanded frustum and optional grid range on each camera update. Only camera rays use this mask. Offscreen volumes can still cast shadows, and IDs above 127 retain the original traversal. [RealtimePT](RealtimePathtracer.cpp) calls it after surface denoising, with inline shadows enabled. [MarchFog](Shaders/ECSFogVolume.slang) marches from the nearest volume entry to the farthest exit before the first surface. At each occupied step it loops over contributing media and analytic lights. The ambient term is uniform sky or environment L0. The [scaled path](Shaders/ECSFogVolumeCompose.slang) stores one final radiance and transmittance pair per low-resolution pixel.
- [Raster coverage](Shaders/EPSVisibility.slang) uses [a stochastic test](Shaders/IScreenSpace.slang) before writing depth and visibility. Only the winning fragment reaches deferred lighting. A forward pass needs the other fragments and the opaque depth behind them. Adding a resolve to the existing G-buffer cannot recover either.

## A. Grid and debug views

### Shared contract

Add a view-local grid descriptor and graph builders under `Source/Renderer/Froxel/`, plus shared Slang coordinate and integration helpers under [Shaders](Shaders). Register sources and entry points in [Renderer CMake](CMakeLists.txt) and [shader CMake](Shaders/CMakeLists.txt). Keep grid construction independent of scene lights, materials, SHaRC and RT capabilities.

| Shared implementation | Fog instance | Transparency instance |
|---|---|---|
| View transforms, XY tile bounds, depth edges and inverse mapping | Start with 16 × 16 pixels, 64 slices | Start with 8 × 8 pixels, 128 slices |
| Optional occupancy, depth remap and diagnostics | Fixed distribution first. Test compaction for separated local volumes. | Adaptive distribution over transparent bounds in D |
| Ordered column traversal, identity, boundary queries and partial intervals | Accumulate in-scattering and transmittance | Accumulate optical depth and sample visibility ahead of the fragment |
| Resource lifetime, counters and slice viewer | Current medium, lighting history and integrated RGBA | Atomic scratch, visibility lookup and full-resolution blend targets |

These sizes are starting points for experiments. Give each field its own extent, depth range, format and lifetime. A room full of fog must leave the transparency occupancy unchanged. Share the coordinate code and tests even if the fastest scan kernels differ.

[FogLayout](Froxel/Grid.cpp) fits the 3D image limit and a per-view budget using device memory requirements before aliasing. With temporal filtering, Raster and RealtimePT ambient lighting reuse the source as history (three RGBA16F fields including integration). Full and interleaved gathers track direct and indirect separately (six fields). Disabling history leaves two full-size fields. The two 2D slice-limit images also count toward the budget. The AVBOIT buffer has its own limits.

Perspective edge `i` is `start + (range - start) * (2^(i/S) - 1) / (2^(slices/S) - 1)`. The scale `S` defaults to 32 and is bounded below by `slices/16` for numerical stability. Orthographic edges stay linear. The first edge is exactly the requested start, including zero.

- [x] **A1. Mapping.** Use render extent before upscaling. Round XY up and distribute the view uniformly over the resulting cells. Define positive view distance along the camera axis, independent of reversed device Z. Use explicit slice edges, logarithmic spacing for perspective and linear for orthographic. Store the inverse mapping. Handle sky depth zero, a camera inside fog, the eye-to-near interval, finite fog range and out-of-range samples. Use the [camera transforms](Renderer.hpp) consistently for jittered depth reads and unjittered grid coordinates. Compute optical path length along the ray from reconstructed endpoints, including off-axis rays.
- [x] **A2. Prefix queries.** Return identity before the first interval and the completed prefix after the last. [FogAtDepth](Shaders/IFroxelFog.slang) samples far-edge integrals at the pixel's depth. Cubic XY uses four trilinear taps for a positive 4×4 B-spline kernel; linear uses one. The first interval blends from identity. Interpolation in slice space approximates partial Beer-Lambert integration, especially for thick slices. For a constant source per metre `j` and extinction `sigma_t`, use the following front-to-back convention. Accumulate in FP32 and validate storage precision separately.

      Tseg = exp(-sigma_t * ds)
      Lseg = j * (1 - Tseg) / sigma_t       (limit j * ds at zero)
      (L, T) <- (L + T * Lseg, T * Tseg)    starting at (0, 1)

  Composition is associative and order sensitive. Start with one thread per column. Compare a parallel scan only after measuring it. D needs only an additive scan of optical depths. A surface contributes a discrete step, so it needs a different within-slice rule from continuous fog.
- [x] **A3. Resources and diagnostics.** Allocate per view only for an active consumer or a requested test view. Declare clears, writes, reads and history dependencies in the render graph. Rebuild on layout or mode changes. Cap field dimensions and cell counts before allocating. Add an XY slice, XZ cross-section, slice index and thickness, occupancy, optical depth, cumulative T and radiance to the examples and [Editor inspector](../../Editor/Inspector.cpp). Show active and allocated cell counts, bytes and invalid values with `--metrics`. B adds lighting views. D uses a separate transparency selector.

**Exit tests.** Compare CPU and GPU round trips at tile and slice edges, odd extents, wide FOV, orthographic views and jitter. Check vacuum, a uniform emitting slab, two disjoint slabs and a surface inside a slice against analytic values. T starts at one, stays in [0,1] and never increases. Test resize, two cameras, empty ↔ populated transitions and Vulkan validation. With both consumers off there must be no grid passes, allocations or change in output.

## B. RealtimePT volume lighting

Expose an opt-in fog backend in [RendererConfig](Renderer.hpp). Keep [the current march](FogVolume.cpp) selectable. Pass the current view's TLAS, light tables, depth, and optional resolved SHaRC resources explicitly from [RealtimePathtracer.cpp](RealtimePathtracer.cpp). Read the cache after resolve. Composite after denoising at the existing fog insertion point. Preserve trace debug views, pause behavior and the [diffuse/specular AOV contract](Shaders/IFogComposite.slang).

### B1. Establish a matched lighting baseline

- [ ] Mark conservative volume bounds, then sample live density in active cells. Reuse [volume transforms, clipping and frame interpolation](Shaders/IFogVolume.slang). Build candidate lists or use the existing bounds queries, count overflow and fall back to a complete candidate traversal. Keep empty cells at identity. A foreground depth in one pixel must not truncate fog visible through its neighbors.
- [ ] For medium i set `sigma_i = densityScale_i * density_i`. Accumulate `sigma_t = sum(sigma_i)` and `j = sum(sigma_i * (emission_i + albedo_i * incident_i))`. Each incident term includes its own Henyey–Greenstein (HG) phase and self-shadow policy. Share light draws and geometry visibility across media in a cell. For a medium with self-shadowing off, subtract only its own optical depth from the total on the light segment. Never drop a medium just to meet a sample budget.
- [x] First reproduce all analytic lights plus sky L0, with temporal filtering off. Integrate and sample at full-resolution surface depth. Compare with the old march using the same light and shadow settings. Inspect thin smoke, animation and light leaks before adding stochastic lighting. Keep the march for small or poorly resolved volumes.

### B2. Budget direct light sampling

Raster's **Light sampler** keeps all directionals and draws one local light per scattering sample. It uses the same [finite analytic tree](Shaders/ILightBVH.slang) as RealtimePT. The spatial proposal sees the jittered position and the full sphere. The integrand applies the phase function and transmittance after selection. Use `--uniform-lights` to compare at the same sample count. Fog history stores lighting only, with no surface light feedback.

- [x] Keep an exhaustive reference. For the sampled variant, start with one directional and one finite analytic draw per occupied cell when those groups exist. Evaluate a lone sun deterministically. For multiple suns sample the directional set with a known probability. Exclude environment slot zero and emissive clusters from both groups.
- [ ] Use [the finite analytic subtree](Shaders/ILightBVH.slang) with the current refit and a full-sphere `LightSampleContext(p, 0, false)`. Support uniform selection when BVH sampling is disabled or unavailable. Check proposal support against exhaustive lighting. Surface tile lists can miss lights that only reach the medium.
- [ ] For each group average `Li * HG * visibility * Tlight / (selectionPMF * light.pdf)` over its draws, using [the analytic sampler](Shaders/IAnalyticLight.slang). Preserve hard-shadow overrides, per-light shadow flags, other volumes' extinction and the existing self-shadow option. Track selection, shadow rays and density taps separately. A fixed shadow-step count applies per intersected medium.

### B3. Gather sky and indirect light

- [x] Choose one scattering medium i with probability `p_i` proportional to the luminance of `sigma_i * albedo_i`. Skip a zero total. Sample its direction with [SampleFogPhase](Shaders/IFogVolume.slang) and trace geometry from the cell. The HG factor cancels against its PDF. Add `sigma_i * albedo_i * Tsegment * Li / p_i` directly to the source `j` without multiplying by density or albedo again. Evaluate transmittance to the first hit or escape with the selected medium's exclusion policy. Keep this estimator separate from B2.
- [x] **Miss.** Evaluate the environment alone. The [PT infinite miss helper](Shaders/IPathTracing.slang) also adds directional lights. B2 already owns them. Replace the old ambient term when the gather is active.
- [ ] **Hit.** Reuse [RealtimePT hit decoding and material demodulation](Shaders/EPathTracingRealtime.slang). Query [SHaRC](Shaders/ISharc.slang) at the hit position with its geometric normal. Add local mesh emission exactly once. On a cold, invalid or disabled cache, estimate reflected direct light at the hit with one explicit light sample and a visibility test. Use the full estimator weight when there is no competing BSDF continuation. Count these extra rays. A blocked cache miss must never turn into unoccluded sky.

This remains single scattering in the medium. Surface bounce light can illuminate fog. The cache still approximates surface radiance and omits fog on earlier path segments. Multiple volume events, fog feedback into surface GI and fog along refracted or reflected camera paths remain outside this change.

### B4. Stabilize and verify

[Froxel lighting](Shaders/IFroxelTemporal.slang) uses Halton (2, 3, 5) offsets for light visibility within the clipped medium, but samples density at the stable clipped midpoint. The previous camera projects the unjittered cell center into the previous 3D lighting field. Filtering the extinction-weighted source before normalizing it avoids darkening at empty neighbours. Invalid history costs up to four lighting samples per occupied cell. A slow primary sun rotation lowers the fog history weight without changing surface history policy.

[Depth culling](Shaders/ECSFroxelDepth.slang) takes the farthest surface over the full linear or cubic support, including projection jitter. Raster uses the final reversed-Z Hi-Z; views without it reduce primary depth directly. Sky keeps the whole column. Hidden cells clear their source and history, and reprojection checks the previous frame's limit. `--test-froxel-depth` checks all required taps against the original depth buffer through a narrow opening.

- [x] Reproject in both lighting shaders. Use `--test-froxel-history` to check jitter, motion, cuts, primary sun rotation and projection changes. Recompute extinction without temporal filtering. Keep the sampled gather independent so one in four cell groups can refresh each frame.
- [ ] Bound the total refresh cost and refine rejection for overlapping media, moving blockers and moving local lights.
- [ ] Add direct, indirect, sky, cache hit/miss, history age and rejection views. In [Volume](../../Examples/Renderer/Volume.cpp) test an enclosed black room under a bright sky, a colored wall with a moving lamp, a mesh emitter, a moving blocker, overlapping media with different anisotropy and self-shadow flags, and a camera cut. Disable SHaRC and NRD independently. Check static means against exhaustive direct lighting, and use ProgressivePT for controlled comparisons with matching transport. Record bias separately where paths differ.

## C. Raster forward reference

Materials default to `GSAlphaMode::Stochastic`. `Blended` materials use `ForwardReference` in C or `AVBOIT` in D. Keep PT alpha handling unchanged. C owns the shared transparent draw and shading code. It must run without a froxel allocation in scenes without fog.

- [x] **C1. Route geometry once.** [EndScene](GPUScene/SceneTables.cpp) tags instances as Opaque, Transparency or Transmission. Transmission takes priority. [GPU queues](Rasterizer/DrawQueue.cpp) cull meshes and curves against opaque Hi-Z, select meshlet LODs and compact the visible list. Screen-space transmission samples opaque lighting before blended alpha. Both AVBOIT passes consume the same meshlets.
- [x] **C2. Forward shade.** Exclude selected blend geometry from opaque depth, G-buffer and Hi-Z writes. Depth test it against opaque geometry with depth writes off. Share material texture sampling, normals, emission, BRDF and light evaluation between C and D. Start with the example's analytic lights and sky, then check local lights and optional RT shadows. Never cull forward lights using only [opaque receiver bounds](Shaders/IRasterLights.slang). Freeze stochastic shading in order tests.
- [x] **C3. Blend.** For separable layers sort draws back to front with stable IDs. Preserve that order through GPU submission. Use premultiplied linear color with `One, OneMinusSrcAlpha`. Resolve after opaque lighting and before `AfterLighting` features, TAA and upscaling. Guard the [fused scene color path](Rasterizer.cpp) against bypassing transparency. Resolve picking on separate full-resolution ID and depth targets. Preserve split AOVs, use separate coverage/reactive data where needed and test FP16 and packed HDR.
- [x] **C4. Establish ground truth.** Draw sorting breaks down for intersecting ribbons, self-overlap and nested shells. In small offscreen tests capture every visible forward fragment with positive view depth, stable primitive ID, opacity and linear color. Sort per pixel on the CPU and compose in FP64. Report list overflow as a failed reference capture. Reuse this reference for D. Keep material and lighting errors separate from ordering error.

**Exit tests.** Extend [OIT](../../Examples/Renderer/OIT.cpp) with a transparency selector independent of its existing `--mode` and `--order`. Compare forward, reverse and shuffled submission with TAA off. Verify zero and unit opacity, one layer, the opaque sphere inside the stack and `T = (1 - alpha)^n` for identical panes. Sorted panes must match the per-pixel result within target precision. Record the draw-sort failure on ribbons. Rerun the [stochastic captures](../../Examples/README.md#stochastic-order-independent-transparency) unchanged.

## D. Raster AVBOIT

The optional **Shade at visibility resolution** setting (`--oit-grid-shading` in OIT and Volume) uses the same XY grid for splatting and shading. Both draws test the opaque depth at the tile center and use matching material gradients. Resolve bilinearly samples the accumulated layers over a full-resolution background. Thin geometry can vanish or bleed across depth edges. The default and the `--test-oit` reference retain full-resolution shading.

Follow [Drobot, SIGGRAPH 2025, basic steps](https://advances.realtimerendering.com/s2025/content/AVBOIT_SIG2025_MDROBOT-final.pdf#page=48) and [adaptive depth distribution](https://advances.realtimerendering.com/s2025/content/AVBOIT_SIG2025_MDROBOT-final.pdf#page=95). Deliver scalar, straight-ray alpha first. RGB transmission needs its own weights, precision tests and memory budget. Refraction changes the camera path and requires separate transport.

1. **Fixed-grid control.** Clear a low-resolution optical-depth buffer. Rasterize C's transparent list at reduced resolution. Reject opaque-hidden fragments conservatively at discontinuities. Accumulate `tau = -log(max(1 - alpha, epsilon))` into the fragment's cell. Start with saturating fixed-point atomics in a linear uint buffer. Define the saturation threshold, handle fully opaque fragments explicitly and count saturation. The [overdraw shader](Shaders/EPSVisibility.slang) and [Vulkan feature request](../RHIVulkan/Device.cpp) provide a starting point. Check the actual storage, blend and filtering capabilities. Fall back to C if unsupported.
2. **Visibility.** Scan columns front to back. Use the exclusive prefix `V_i = exp(-sum(tau before slice i))` as the first estimate of visibility in front of a fragment. All fragments in one slice share that estimate. Test self-attenuation at slice boundaries, XY leaks and thin geometry missed by the prepass. Retain the fixed-grid control for comparisons.
3. **Full-resolution draw and resolve.** Draw C's geometry in arbitrary order against opaque depth. Accumulate weighted color, weight and total surface optical depth at full resolution. Use additive `One, One` for values already weighted in the shader. [GetAdditiveBlending](../RHICore/PipelineState.hpp) scales source RGB by alpha. Specify blend factors explicitly. Use the full-resolution background transmittance for normalization even when the low-resolution grid misses a fragment.

       w_i  = alpha_i * V_i
       S    = sum(w_i * C_i)
       W    = sum(w_i)
       Tbg  = product(1 - alpha_i)                via summed optical depth
       Cout = (1 - Tbg) * (S / W) + Tbg * Cbg

   Empty pixels pass through exactly. Preserve a positive weight floor for nonzero opacity when estimated visibility underflows, count those pixels and guard division. Treat opaque alpha as zero background transmission. A single ordinary layer must reduce to source-over.
4. **Adaptive depth.** Bin clipped transparent bounds into a virtual Z occupancy mask. Prefix-sum occupied bins, skip gaps and fit the virtual resolution to the physical slice budget. Share one monotone depth warp and its boundary rules between splat and query. Avoid interpolation across a gap. Test empty, fully occupied, camera-enclosing and far-clipped bounds. Fall back to a defined fixed mapping when compaction cannot help. Display virtual versus physical slices, collisions, accumulated depth, visibility, weight and saturation.
5. **Mixed fog and transparency.** Expose B1's fog prefix in Raster for both C and D with analytic lighting and sky, including the existing no-RT shadow option. Keep the two grids independent. For each surface at depth z use `C_i = Lfog(z) + Tfog(z) * Csurface` with straight RGB before opacity weighting. Fog the opaque background once at its own depth. Use surface-only visibility for `V_i`. Applying fog again in the weight or after resolve would double-count attenuation. For a disabled fog field use identity. Keep the legacy endpoint-only march available with stochastic coverage.

**Exit tests.** For scalar alpha and exact visibility the mixed formula matches an ordered integration of alternating fog segments and surfaces. Test this identity on the CPU, including two fog banks separated by glass. Compare GPU output with C's sorted fragment capture before tonemapping. Report order variance separately from error against that reference. Sweep layer count, coplanar and crossing layers, subpixel edges, fixed versus adaptive slices and moving cameras. Show the known same-slice error and verify that shuffling never produces order-dependent popping. Profile both geometry draws and resolve. Test no-RT Raster and assert the OIT grid is absent from RealtimePT.

## Can the volume cost be fixed?

**Budget lighting samples, measure frame time.** For a render extent W × H, fog scale s per axis, N march steps and grid tiles b × b with Z slices, the first-order counts are

    P = ceil(W*s) * ceil(H*s)                 current fog rays
    G = ceil(W/b) * ceil(H/b) * Z             allocated froxels
    A <= G                                    occupied, unculled froxels
    M <= A                                    history misses; K samples per miss
    direct draws <= (A + M*(K-1)) * (Kdirectional + Kfinite)
    indirect rays <= (updated cells + M*(K-1)) * Kgather

For 1920 × 1080 at the current [25% scale](Renderer.hpp) and [48 steps](Shaders/RendererUBO.h), P × N is 6,220,800 potential sample positions. With 16 × 16 pixel tiles and 64 slices, G is 120 × 68 × 64 = 522,240 cells. In a full-screen, fully occupied, single-medium example the dense grid has **8.4% of the march's potential positions**. One directional and one finite sample per active cell allow up to 1,044,480 direct draws. Updating one quarter of the dense grid with one gather each costs 130,560 gather rays before cache fallback. Actual quality and GPU time require measurement.

For a strict sample budget, cap physical dimensions, direct draws and total gather updates including invalidations. With valid history and at most one fallback shadow ray per gather, the example above issues at most 1,305,600 fog geometry rays per frame. A cut can instead trigger four samples on every active cell. This excludes volume candidate queries, density taps and the main surface tracer.

| Work | What controls it |
|---|---|
| Grid storage, clears and dense prefix integration | G. A single RGBA16F field here is 3.98 MiB. At 8 × 8 pixels and 128 slices, one 32-bit OIT field alone is 15.82 MiB at 1080p. Count history, scratch and full-resolution targets separately. |
| Injection and shadow transmittance | Candidate count, overlaps, density texture fetches, shadow steps and intersected volumes. Geometry traversal, BVH depth and cache hit rate also vary. |
| Direct and indirect sampling | Fix per-cell draw counts and the update quota for a predictable ray budget. Count cold starts, invalidation bursts and fallback shadow rays. More lights or higher variance can require more samples for the same error. |
| Final composition and AVBOIT | Full-resolution pixels, two transparent draws, fragment overdraw and atomic contention. AVBOIT performance is a separate measurement from fog. |

Fixed pixel tiles still scale with resolution. A hard cap on physical dimensions and refresh count trades spatial or temporal quality for a bound on sampled work. The old march already rejects empty rays, stops at geometry and exits at low transmittance. A tiny plume, a dense near occluder or one cheap sun can favor it. Never use the dense ratio as a forecast of speedup.

### Measurement and rollout

- [x] Build `Foundation_Shaders`, `ExampleRenderer_OIT` and, when [volume baking is enabled](../../Examples/Renderer/CMakeLists.txt), `ExampleRenderer_Volume`. Add deterministic headless tests, scene-linear readback and selectable render extent. The default volume capture uses 720 × 480. Document new switches in [Examples](../../Examples/README.md) as they land. Expose mode choices in the Editor and round-trip settings with old-document defaults.
- [ ] At 1080p and 4K capture empty, small plume, separated banks, full-screen, overlapping and animated scenes. Sweep 1, 8 and 64 lights, shadows and self-shadowing. Compare legacy march, B1, B2 and B2 + B3/B4 separately. Keep camera, light placement, exposure, denoising, sampling seeds and animation fixed. Compare equal quality as well as equal time. Run C and D with fog off and on.
- [ ] Use [GPU pass timestamps](../../Examples/Renderer/Probes/Checks.cpp) over repeated runs after warm-up. Report GPU, driver, build, median and p95 milliseconds for setup, injection, lighting, history, integration, composition and the whole frame. Record peak transient and persistent bytes, foreground coverage, active cells, rays, density taps and fallback counts. Separate cold frames and camera cuts from steady state. Collect instrumentation overhead separately.
- [ ] Publish linear RGB and T RMSE, edge crops and temporal sequences alongside timings. Compare the median and p95 of the complete fog pass chain at matched error against the same high-step reference. Report the incremental cost and improvement of indirect lighting separately. Keep explicit backend selection until data identifies where each wins. Any automatic selection needs hysteresis and a history reset on transition.

## Shared lighting for deeper transparent surfaces

- [ ] Deferred until the [back-layer lighting experiments](RASTERIZER_LIGHTING_PLAN.md#v8-back-layer-lighting-experiments) establish a cost and quality baseline.
- [ ] Mark cells from transparent geometry even in views without fog. Expand the active set for filtering and depth discontinuities. Keep AVBOIT camera transmittance separate from shadow visibility.
- [ ] Share incident lighting or visibility before applying phase, density, medium albedo or the camera integral. Compare four stable directional visibility channels in RGBA8 plus aggregate local lighting against RGB L1 SH. Retain a fallback for unrepresented lights. Invalidate history on slot reassignment and light edits.
- [ ] Charge extra fields and histories to the grid budget. At 3840×2160 with 16 px tiles and 64 slices, one RGBA8 field costs 7.91 MiB and three RGBA16F fields cost 47.46 MiB before alignment or history. Measure populated cells, shadow queries, whole-frame time, contact shadows and grazing highlights with fog both enabled and absent.
