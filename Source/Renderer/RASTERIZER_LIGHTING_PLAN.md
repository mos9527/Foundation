# Rasterizer lighting: render queues, front layer and denoised direct radiance

**Status — proposal.** Baseline: `5723e1cb`. First prove direct-only reconstruction on opaque surfaces. Then use the same implementation, with separate inputs and history, for the nearest eligible transparent surface. Keep one Raster render graph per view.

**The reusable result is two RGB signals per receiver: direct diffuse and direct specular radiance.** A bright red light and a dim blue light can exchange visibility without changing the fraction of visible rays. A single shadow mask loses both intensity and color. Keep visibility for diagnostics; do not allocate per-light shadow histories or use average visibility to shade another surface.

The first experiment holds Light BVH, NEE-AT, candidate selection, light shapes and ray budgets fixed. Leave both path tracers and baking unchanged. Retain the current combined Raster RELAX path for comparison.

## Starting point

- [GPUScene](GPUScene/SceneTables.cpp) assigns each instance one [RasterQueue](Shaders/GPUSceneData.h). [DrawQueue](Rasterizer/DrawQueue.cpp) culls and compacts meshlets and optionally [sorts instances](Shaders/ECSQueueOrder.slang). [Transparency](Rasterizer/Transparency.cpp) currently builds and consumes one queue at a time.
- [RT direct](Shaders/ECSRasterDirect.slang) produces diffuse per unit diffuse albedo and material-weighted specular. The alpha channels carry a distance and mean shadow-ray visibility. Neither is a sample-validity flag. `RendererOutputs::directDiffuse/directSpecular` expose these **raw** buffers.
- [Screen resolve](Shaders/ECSRasterScreenResolve.slang) reads raw direct light at SSR/SSGI hits, then adds the receiver's direct light to the indirect signals. [RTScreenLighting](Rasterizer/RTScreenLighting.cpp) runs one optional combined RELAX at the larger active grid size. There is no separately readable, filtered direct result.
- [Forward shading](Shaders/ETransparency.slang) runs **after** that filter. It evaluates directionals and up to two local lights individually, otherwise samples one local light via the BVH. Each layer can issue shadow queries. Neither Forward nor AVBOIT reconstructs that noise before blending.

## Render queues and lighting ownership

Keep **draw order**, **shading model**, **lighting source** and **blend mode** separate. For example, the same forward lit shader can consume reconstructed direct light or shade the fragment itself. A front layer is a visibility pass over existing queues, not a fourth mutually exclusive material queue.

- **Opaque** — keep deferred shading, including stochastic alpha coverage. The winning surface owns the opaque depth, ID, Hi-Z, motion and screen-space hits. A coverage change can change the receiver; do not average the two surfaces' direct histories together.
- **Transmission** — retain the dedicated forward pass and opaque background tap. Transmission wins over blended alpha for a mixed material. Reconstruct only the interface's direct response; never filter the refracted background into its direct history.
- **Transparency** — keep back-to-front `ForwardReference` and `AVBOIT` as alternative compositors for blended alpha. Both can consume front lighting. Preserve the existing transmission-then-blended order; selecting the closest receiver does not solve interleaved refraction or correct sorting within a mesh.
- **Forward Unlit** — proposed shading model for effects. Skip BRDF, probe reads, light selection, shadow queries and front capture. Keep depth testing and optional fog. Do not infer unlit from emission, alpha or additive blending. Shadow casting is a separate policy.

For sorted blending, use one ordered stream for mixed lit and unlit draws. With premultiplied `One, OneMinusSrcAlpha`, ordinary alpha outputs `(alpha * C, alpha)` and pure additive outputs `(intensity * emission, 0)`. Apply fog transmittance to additive emission without adding fog scattering again. Nearer alpha layers still attenuate it. Sorting each PSO bucket independently can break that order. Share a compatible shader or issue ordered runs; specialize an all-unlit pass without lighting bindings or a light BVH refit solely for that queue.

For AVBOIT, pure additive contributes no optical depth or normalization weight. Accumulate its radiance weighted by visibility **in front of** the event and add it outside the alpha normalization. [OIT resolve](Shaders/ECSOITResolve.slang) currently skips zero-weight pixels; test pure additive and mixed stacks before exposing this mode. A future opaque `ForwardOnly` material needs depth/normal participation and a deferred-lighting exclusion, not a transparent blend.

## Direct radiance contract

Use view-local graph resources in `Foundation_Rasterizer`. Extend [RasterDirectSamples](Rasterizer/RTScreenLighting.hpp) and introduce two types so a consumer cannot accidentally bind raw samples in place of reconstructed radiance.

- `RasterReceiver` — domain (`Opaque` or `FrontLayer`), render extent, depth, receiver ID, normal, roughness, material response, validity and motion. Each domain supplies its own guides.
- `RasterDirectSamples` — noisy trace-grid estimates, sampling phase/validity and diagnostics. Preserve the raw debug views and [NEE-AT feedback](NEE-AT.hpp). Never feed filtered radiance back into light selection.
- `RasterDirectRadiance` — two scene-linear HDR textures at **render resolution**, with explicit validity and lobe coverage. Values include visibility, selection/PDF corrections and the receiver's material response, before camera alpha, fog or exposure. Valid black means zero light. Invalid means use the documented fallback. A missing lobe is not a black measurement.

Keep emission, APV, lightmaps, environment reflections, SSR, SSGI and transmitted background out of both direct textures. The values are outgoing radiance for this material and view, not a general incident-light cache. A consumer adds each covered lobe once, without another BRDF, albedo, shadow or PDF factor.

In [BuildRasterRenderGraph](Rasterizer.cpp), select raw, combined RELAX or native reconstruction explicitly. Stop using the presence of motion vectors as the mode switch. Without inline RT or with RT direct disabled, keep the existing base and forward lighting paths. A direct-only view must not require SSR/SSGI, and an indirect-only view must not allocate direct history.

### Filter representation

Filter in demodulated space, restore the material **once**, at the destination receiver after edge-aware upsampling. For opaque receivers use `D = rawDiffuse.rgb` and `S = rawSpecular.rgb / Fs`, then publish `Ld = D_filtered * diffuseAlbedo` and `Ls = S_filtered * Fs`. Reuse the bounded [specular factor](Shaders/IRasterScreenLighting.slang) and [diffuse convention](Shaders/IRasterScreenIndirect.slang). Preserve [baked diffuse ownership](Shaders/IRasterLights.slang); participating lights still supply live specular.

For the front layer derive the factors from the same [BSDF](Shaders/IBSDF.slang) as `LayerLight`, including transmission, IOR and dielectric reflection. The current opaque shader assumes zero transmission. Do not reuse that assumption for glass. Start with a material-weighted specular signal (`Fs = 1`) where a matching factor is unavailable. Validate the no-filter round trip against the forward BRDF before tuning blur.

### Sparse samples

Start at 100% shadow resolution and one local sample per texel. For periods `P = 2, 4`, the current estimator is `directional + active * P * local`, where `local` already contains the light PMF, emitter PDF and reservoir correction. Do not infer a hole from RGB, distance or visibility.

- Separate directional and local contributions **before** summing when their schedules differ. Preserve the compensated sum for raw output and the existing proposal feedback. For reconstruction, accumulate `local` without `P` only on scheduled texels; directionals update every shadow texel. Never divide the combined signal by `P`.
- A scheduled draw that contributes zero, including a blocked sample, counts. A skipped phase does not advance local moments or sample count. A receiver with no local lights must lose stale local energy. Keep the tiled path (`P = 0`) separate from this arithmetic.
- Maintain separate statistics for streams with different schedules, then sum by lobe. A single constant local light should converge to `L`, not alternate between `0` and `2L` or converge to `2L`. Test with a simultaneous steady sun.

## Reconstruction and frame dependencies

1. **Visibility.** Produce opaque guides as today. Prepare both post-opaque draw lists against opaque Hi-Z before either layer is shaded. Front capture depends on those lists and opaque depth, not on completed opaque color.
2. **Independent work.** Run direct tracing on compute where supported. Keep [SSR/SSGI Hi-Z tracing](Shaders/ECSRasterScreenTrace.slang) and base lighting independent of direct reconstruction. Build TLAS and light data once per scene update; declare graph reads and writes across queues.
3. **Temporal.** On each domain's own lighting grid reproject HDR color, luminance moments `E[Y]`, `E[Y²]` and valid sample count per lobe. Check receiver identity, expected previous depth, normal and roughness per tap before interpolation. Start with a 5×5 YCoCg neighborhood clip over observed samples and shorten history when it falls far outside the bounds. Bound HDR second moments against overflow. [Fractional shadow transmittance](Shaders/ISceneRay.slang) is not Bernoulli: use `max(E[Y²] - E[Y]², 0)`, not `mean * (1 - mean)`.
4. **Spatial and publish.** Try one rotated sparse bilateral pass, starting with four taps and more on newly exposed pixels. Gate by relative standard deviation and history age. Use plane distance, normal and a tighter roughness-dependent specular test. Fill holes from compatible neighbors only. Feed the temporal result, **not** the spatial output, into next frame. Use [the actual grid centers](Shaders/IRasterGrid.slang) at odd and fractional extents. Start with explicit full-resolution outputs; consider fusing their production only after profiling.
5. **Opaque hit lighting.** Resolve hits after both `hitPixels` and opaque direct radiance are ready. SSGI reads the hit's base diffuse plus `Ld`; SSR additionally reads base specular plus `Ls` (still a camera-view approximation). Retain the ambient term when the base aliases emission. Never read the current indirect resolve recursively. Filter indirect signals on the GI grid only; initially allow indirect-only RELAX or raw GI. Do not run combined RELAX on top of the new direct result.
6. **Compose.** Add direct once at the opaque receiver. Preserve [the existing replacement of ambient and environment](Shaders/ECSRasterScreenCompose.slang) by confidence-weighted screen lighting. With RT direct off, base lighting already owns direct. Apply fog, transmission and blended layers, then `AfterLighting` and postprocessing as today. Do not enable the fused opaque scene-color shortcut when a later writer would be bypassed.

**Missing data.** On a skipped phase retain valid reprojected local history without clipping it to zero. With no usable history, use spatial support even if a single observation gives zero estimated variance. If no tap survives, use a current raw estimate only for a matching receiver; otherwise omit the missing opaque term and flag the hole. Never substitute the other domain. With temporal filtering disabled, use current-frame samples only.

**History lifetime.** Allocate temporal resources per view, domain and grid. Use `IsPreviousValid`, frame continuity, the surface [reprojection key](GPUScene/SceneTables.cpp) and view reset epoch. Invalidate on cuts, projection or layout changes, incompatible material/geometry changes and layer replacement. Do not restart the entire view on every animated pose. Use [geometry motion](GeometryMotion.cpp) in previous-minus-current UVs, correcting for jitter once. Reject invalid or untracked movement. Keep direct history independent of FSR, TAA and NEE-AT.

## Front layer

**One winner per pixel across both post-opaque queues.** A pane in sunlight at 2 m must never fetch the shadowed wall's direct light at 10 m. A second pane at 3 m must not fetch the first pane's light either.

1. Split queue preparation from `BuildLayer()` in [Transparency.cpp](Rasterizer/Transparency.cpp). Reuse the same [compacted lists](Rasterizer/DrawQueue.cpp), LOD, deformation, face culling, jitter, alpha texture gradients and discard rules for front capture and final drawing. Preserve AVBOIT's depth events. Do not re-cull or re-sort for lighting.
2. Seed a private reverse-Z depth target from opaque depth. Clear the front ID to invalid. Only lit materials requesting sampled direct lighting compete. Discard zero coverage **before depth writes**. Record the winner's instance, primitive, facing-correct normal, base color, roughness, metallic, transmission and IOR or equivalent evaluated data. Mark occupied tiles after visibility. The [picking passes](Rasterizer/Transparency.cpp) illustrate depth seeding, but picking is on demand and must also see ineligible layers.
3. Run the direct producer on occupied tiles with front inputs, separate motion/history and separate proposal feedback if guiding is enabled. Start at full resolution with the forward reference's light set and shadow flags. Advance lighting samples independently of `rasterCoverageFrame`, which can freeze without TAA/FSR. For camera-only reprojection reject moving front surfaces until their own motion is available. Never shade from opaque depth, motion, light tile bounds or history. Do not overwrite opaque Hi-Z, screen-trace depth, picking or postprocess motion.
4. In the forward shader, point-load the front record at the same render pixel. Require eligibility, validity, matching instance and [primitive](Shaders/EMSBasic.slang), and a tight device-depth tolerance. These IDs identify a draw within a frame; use tracked identity or reject across table changes for temporal reuse. On a match, replace the corresponding `LayerLight()` terms. Keep emission, probe/sky, Fresnel transmission, `TransmissionTap`, fog and alpha compositing in the forward pass. Never light or blend the winner twice.
5. **Unmatched lit fragments** (deeper layers, unsupported materials or failed reconstruction) use the existing per-fragment forward lighting as the initial reference. This can still be noisy and still costs rays per layer. Do not reject deeper fragments against front depth. Keep reduced-resolution `oitGridShading` on the reference path until it has a verified mapping to full-resolution winners.

Start with **Off** and **Full** (both lobes). Try **Specular only** once a cheap diffuse fallback exists; computing the original stochastic loop just for diffuse saves no shadow rays. A later experiment can share shadow samples with fog and reconstruct a directional lighting volume for deeper layers. Keep that field independent of [AVBOIT's camera transmittance](FROXEL_PLAN.md#d-raster-avboit). Measure lost contact shadows, thin blockers and popping when the winning layer changes.

## Implementation and exit tests

All steps below are open. Keep the current presets until the comparisons pass.

- [ ] **A. Opaque direct only.** Split the direct producer from [screen lighting](Rasterizer/RTScreenLighting.cpp). Register native reconstruction in [Rasterizer](CMakeLists.txt) and [Slang](Shaders/CMakeLists.txt) without requiring NRD. Compare raw, existing RELAX, native bypass, temporal only and temporal + spatial. At full rate, bypass must reproduce raw remodulated direct within storage precision. Test Sun Only hard/soft, two unequal colored lights swapping occlusion, fractional blockers, glossy metal and moving lights.
- [ ] **B. Sparse and indirect consumers.** Extend [probe checks](../../Examples/Renderer/Probes/Checks.cpp) for periods 1/2/4, tiled reference, 25/50/100% and odd extents. Compare signed mean error per lobe over complete phase cycles. Exercise all direct/SSR/SSGI combinations with mismatched grids, APV, sky misses and full versus indirect-only lightmaps where supported. Check direct-only changes do not add energy twice. Measure any extra lag from filtering a hit lit by filtered direct.
- [ ] **C. Queue replay and front capture.** First visualize ownership without changing shading. Extend [OIT](../../Examples/Renderer/OIT.cpp) with overlapping lit panes, near-coplanar layers, two sides of one shell, holes, a foreground opaque blocker and a crossing transmission surface. Reverse and shuffle submission. Require one owner at distinct depths, no opaque depth/ID change and unchanged picking. Test moving glass against a static background, camera cuts and a rear layer becoming the front.
- [ ] **D. Front lighting and material variants.** Count matched fragments, fallback fragments and rays separately. Full matches issue zero forward direct queries. Compare each lobe against a frozen-pose multisample reference. Use the [FP64 source-over check](../../Examples/README.md#forward-transparency-and-avboit) separately for composition; it reuses shaded fragments and cannot validate lighting. Test unlit/additive behind alpha and fog, debug queue filters, disabled RT and NRD-off builds.
- [ ] **E. Controls and rollout.** Expose per-view reconstruction and front modes in the [Inspector](../../Editor/Inspector.cpp). Rebuild on active queue or eligibility changes, including changes that leave the queue mask unchanged. Preserve raw direct/visibility views; add filtered D/S, valid sample count, variance, rejection reason and front match views. Cover [document round trips](../../Editor/Tests/Document.cpp). No scene format change is required for the first experiments.

### Performance gate

- Compare quality at equal ray budgets, then cost at matched error. Record pre-tonemap per-lobe RMSE, temporal variance, edge profiles and frames to recover after a moving blocker. A tiled frame still samples finite emitters; use many frozen-pose samples for the reference.
- Measure warm median/p95 GPU time for the whole frame and the direct, hit resolve, front, fallback and composite passes. Account for async overlap. Test 1080p and 4K, native without AA, TAA and FSR, with no panes, sparse panes and full-screen stacks.
- Two full-size RGBA16F outputs alone cost 31.6 MiB at 1080p or 126.6 MiB at 4K per domain, before guides and histories. Report peak live bytes and tile coverage separately. Require no front work or allocations when disabled or no eligible queues exist. Promote a mode only if the complete path beats its baseline at comparable quality.

## References

- [MegaLights, SIGGRAPH 2025](https://advances.realtimerendering.com/s2025/content/MegaLights_Stochastic_Direct_Lighting_2025.pdf) and [UE front-layer translucency](https://dev.epicgames.com/documentation/unreal-engine/megalights-in-unreal-engine) — separate lighting before forward composition.
- [SVGF](https://cwyman.org/papers/hpg17_svgf.pdf) and [Call of Duty VRRT](https://advances.realtimerendering.com/s2026/index.html#vrrt) — variance, sparse histories and disocclusion. Defer paired temporal gradients and adaptive ray allocation until the fixed-budget tests expose a need.
- [URP pass tags](https://docs.unity3d.com/6/Documentation/Manual/urp/urp-shaders/urp-shaderlab-pass-tags.html) — forward-only materials in a deferred renderer.
