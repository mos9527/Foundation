# Rasterizer visibility, custom surfaces and direct lighting

**Status.** V1 and V2 landed together in `307c6ef4`. V3 added Discard, Additive and Unlit in `3897c0d2`. V4 bins opaque and masked visibility winners into indirect Standard and Unlit resolves. **V5 is on hold.** Auto uses DIRECT for RT shadows alone and combined RELAX when SSR or SSGI is active and NRD is available. V6–V7 remain separate from custom surface support.

- **Visibility and materials.** Decide coverage before depth commit. Bin surviving pixels by surface program, including views with only one program. Authors supply a precompiled compute entry point and generated property metadata.
- **Lighting.** Prove direct-only reconstruction on opaque receivers first. Reuse the algorithm with independent samples, inputs and history for the nearest eligible transparent interface at each pixel.

**Customization stops at the surface.** The engine owns geometry, coverage, depth, BRDFs, light selection, shadows, reconstruction and composition. Custom programs initially apply to opaque and masked surfaces. Transmission, blended alpha and additive effects keep the built-in GPU-driven forward shaders. Leave the path tracers and baking unchanged.

```mermaid
flowchart TD
    V[Solid and masked visibility] --> M[Classify 8x8 tiles by surface program]
    M --> S[Indirect material resolve]
    S --> O[Opaque receiver]
    O --> D[Reconstruct direct lighting]
    O --> B[Base lighting and screen traces]
    D --> H[Resolve screen hits]
    B --> H
    H --> C[Compose opaque color]
    B --> C
    D --> C
    V --> Z[Depth and Hi-Z]
    Z --> Q[Prepare Transmission and Transparency]
    Q --> F[Capture nearest eligible interface]
    F --> R[Resolve front receiver]
    R --> L[Trace and reconstruct front direct lighting]
    Q --> T[Replay transmission]
    Q --> A[Replay blended alpha and additive]
    C -->|Refracted background| T
    L -->|Matching fragment| T
    L -->|Matching fragment| A
    T --> A
```

**Each receiver gets two RGB signals for direct diffuse and direct specular radiance.** A bright red light and a dim blue light can exchange visibility without changing the fraction of visible rays. A single shadow mask loses both intensity and color. Keep visibility for diagnostics. Avoid per-light shadow histories and never use average visibility to shade another surface.

Hold Light BVH, NEE-AT, candidate selection, light shapes and ray budgets fixed when comparing reconstruction modes.

## Starting point

- [GPUScene](GPUScene/SceneTables.cpp) assigns each instance one [RasterQueue](Shaders/GPUSceneData.h). [DrawQueue](Rasterizer/DrawQueue.cpp) culls and compacts meshlets and optionally [sorts instances](Shaders/ECSQueueOrder.slang). [Transparency](Rasterizer/Transparency.cpp) currently builds and consumes one queue at a time.
- [RT direct](Shaders/ECSRasterDirect.slang) produces diffuse per unit diffuse albedo and material-weighted specular. The alpha channels carry a distance and mean shadow-ray visibility. Neither is a sample-validity flag. `RendererOutputs::directDiffuse/directSpecular` expose these **raw** buffers.
- In combined mode, [screen resolve](Shaders/ECSRasterScreenResolve.slang) reads raw direct light at SSR/SSGI hits, then adds the receiver's direct light to the indirect signals. [RTScreenLighting](Rasterizer/RTScreenLighting.cpp) runs one paired RELAX pass at the larger active grid size. With DIRECT, SSR and SSGI sample reconstructed direct radiance at hits. Only the active indirect signals need RELAX on the GI grid.
- [Forward shading](Shaders/ETransparency.slang) runs **after** that filter. It evaluates directionals and up to two local lights individually, otherwise samples one local light via the BVH. Each layer can issue shadow queries. Neither Forward nor AVBOIT reconstructs that noise before blending.

## GPU render queues and PSO buckets

Separate **draw order**, **coverage**, **surface evaluation** and **lighting source**. Use two kinds of buckets. A graphics PSO groups draws with compatible geometry, coverage and pipeline state. A compute PSO groups visible pixels that run the same surface program. Changing a material parameter or texture should create neither a new graphics PSO nor a new compute PSO.

### V3. Material routing

[`GSAlphaMode`](../Resource/MaterialData.h) supports `Stochastic = 0` (default), `Blended = 1`, `Additive = 2` and `Discard = 3`. The [Inspector](../../Editor/Inspector.cpp) offers Principled, Hair and Unlit as mutually exclusive Shader choices. Unlit uses the Principled path-tracing block. Alpha mode is independent of shader choice, with a cutoff for Discard. Old documents default to `alphaCutoff = 0.5` and `unlit = 0`. The [glTF importer](../../Asset/Importer/Gltf.cpp) maps MASK, BLEND and KHR_materials_unlit to these settings. Raster-only fields stay outside the bake hash.

| Draw list | Coverage or composition | Surface and lighting |
| --- | --- | --- |
| Solid | Guaranteed full coverage, depth and ID only | Built-in or custom opaque resolve |
| Masked | Discard below cutoff or stochastic coverage before committing depth and ID | Same compute programs as Solid |
| Transmission | Preserve ordered refraction and the opaque background tap. Respect cutout holes. | Built-in forward, eligible for front direct when lit |
| Transparency | Blended or Additive, sorted forward or AVBOIT | Built-in forward, eligible for front direct when lit |

Solid and Masked share `RasterQueue::Opaque`. [SceneTables](GPUScene/SceneTables.cpp) routes Additive to Transparency even at unit alpha. Transmission takes priority whenever `CanTransmit()` is true. [Meshlet culling](Shaders/ECSCullMeshlets.slang) conservatively routes possible holes to Masked and preserves [debug queue routing](Shaders/ICommon.slang). A texture known to be opaque can skip coverage work when the factor also guarantees a pass.

[Rasterizer](Rasterizer.cpp) draws Solid then Masked against shared targets in each Hi-Z stage. Evaluate `alpha = factor.a * texture.a` before visibility commits. For Discard, keep `alpha >= alphaCutoff` at full coverage. A rejection must expose the surface behind the hole, which would be lost if the resolve tried to discard. Apply the same cutoff in [raster shadow queries](Shaders/ISceneRay.slang), picking, front capture and forward replay. Keep stochastic coverage and its reactive mask for Stochastic. The final visibility winner owns opaque depth, ID, motion and screen-space hits.

**Unlit** uses base color plus emission, bypassing BRDFs, probe lighting, light selection and incoming shadows. Depth testing and fog still apply. Unlit transmission keeps the refracted background tap. Additive light casts no raster shadow. Other unlit surfaces still cast shadows according to coverage and transmission. Keep Unlit out of front capture in V6.

**Additive and lighting.** Use `Additive` with `unlit = 1` for glow, sparks and other self-lit effects, as in the [Materials gallery](../../Examples/Renderer/Materials/Scene.cpp). Alpha scales the added radiance. With the default `unlit = 0`, [Forward and AVBOIT](Shaders/ETransparency.slang) still evaluate surface lighting for each surviving fragment, including shadow queries when enabled. Keep these controls independent for effects that should respond to scene lights.

[Material resolve](Shaders/ECSMaterialResolve.slang) stores opaque unlit radiance in RT2 so the RT direct path can still alias RT2 as base diffuse. [Packing](Shaders/IRasterMaterial.slang) reserves code 1 of the 10-bit metallic channel for Unlit. Lit values that would round to that code become zero. This keeps both metallic endpoints, octahedral normals and the two reactive bits intact without another render target.

`ForwardReference` uses one back-to-front stream across lit, unlit, blended and additive draws. With premultiplied `One, OneMinusSrcAlpha`, ordinary alpha outputs `(alpha * C, alpha)` and Additive outputs `(alpha * C, 0)`. Nearer blended layers still attenuate additive light. Fog attenuates additive light without adding scattering again. The shared shader still binds lighting resources for all-unlit queues.

For [AVBOIT](FROXEL_PLAN.md#d-raster-avboit), Additive skips the optical-depth splat and contributes zero normalization weight. When `HasRasterAdditive()` is true, [Transparency](Rasterizer/Transparency.cpp) allocates an extra RGBA16F target at shading resolution for `V * alpha * (diffuse + specular)`. At 3840×2160 this target holds 63.3 MiB at full resolution or 0.99 MiB at 8 px grid shading, before allocation alignment and aliasing. [OIT resolve](Shaders/ECSOITResolve.slang) adds it to diffuse after blended-color normalization, including pixels with zero blended weight. Rebuild the graph when the queue mask or additive presence changes.

**Same-slice limitation.** The [exclusive scan](Shaders/ECSOITScan.slang) gives fragments in one XY tile and Z slice the same visibility `V` from nearer slices. [Shading](Shaders/ETransparency.slang) accumulates blended fragments with `max(alpha * V, 1e-6)` and sums their optical depths. Resolve normalizes color over the whole pixel. There is no depth ordering within the cell. Adaptive depth can reduce collisions. Neither adaptive mapping nor front lighting recovers the order of colliding fragments. Include collisions between blended and additive fragments in the tests.

**Blended baseline.** Run [OIT](../../Examples/Renderer/OIT.cpp) with `--test-oit --transparency=avboit --scene=panes --layers=3 --alpha=0.5 --width=321 --height=181 --oit-tile=8 --fixed`. With the V2 renderer, `--oit-slices=1` gave a linear RGB RMSE of 0.00905 against per-pixel sorted source-over. Reversing submission produced an identical PNG. At 128 slices the RMSE fell to 0.00295. Maximum background transmittance error was 0.000138 in both cases. This isolates sensitivity to slice count. The remaining error also includes coarse XY visibility and finite precision.

**V3 mixed layers.** Adding `--mixed-additive --unlit` puts a blended pane between two additive panes. Against the sorted reference, linear RGB RMSE was 0.000063 for Forward, 0.025526 for AVBOIT at one fixed slice and 0.009734 at 128. Maximum background transmittance error was zero for Forward and 0.000138 for AVBOIT. Reversing submission produced byte-identical PNGs for each AVBOIT setting. The blended-only baseline above reproduced at both slice counts.

**Deferred · low priority — AVBOIT silhouette errors.** On the same three blended panes, the tile-center splat misses the nearer pane along cutout edges. With 128 fixed slices the linear RGB RMSE for 8, 4, 2 and 1 px tiles was 0.002950, 0.001723, 0.001317 and 0.000114 respectively. The last two sizes required a test-only override of the [grid limits](Froxel/Grid.cpp). Doubling Z to 256 at 8 px gave an identical PNG. Keep the current grid for now. Revisit local refinement at coverage boundaries later, measuring memory and splat cost as well as error.

## Visibility buffer and material resolve

### Visibility record lifetime

Keep two independent mesh shader workarounds in place. On the RTX 5060, padded workgroups at the end of a multi-row draw must explicitly emit zero vertices and primitives to avoid stray triangles. On the Radeon 780M, even a single row of valid workgroups produced corrupt `SV_PrimitiveID` values. The mesh shader exports a flat per-primitive `uint` at location 4 for solid and masked visibility and location 6 for transparent and transmissive draws. Rebuild both sides together. The [build step](../slangc_per_primitive.py) adds the missing `PerPrimitiveEXT` decoration to fragment inputs compiled by Slang 2026.8.

[Instance culling](Shaders/ECSCullInstances.slang) appends tasks to one per-view table across both Hi-Z stages. Each task holds an absolute instance index, a first meshlet and a count. A lane selects the actual LOD meshlet or implicit group. The two compacted lists hold lane indices and can reuse their storage in stage two. The [mesh shader](Shaders/EMSBasic.slang) and [material resolve](Shaders/ECSMaterialResolve.slang) both address the original task table through [shared geometry decoding](Shaders/IRasterMeshlet.slang).

[Visibility](Shaders/EPSVisibility.slang) writes one `R32_UINT` per pixel. Zero means background. Bits 0-28 store `1 + (task * 64 + lane) * 96 + triangle`, bit 29 marks a back face and bits 30-31 preserve the winning reactive value for the packed normal target. The [compile-time bound](Rasterizer/DrawQueue.cpp) is 81,161 tasks times 64 lanes times 96 triangles, or 498,653,184 possible triangle IDs including tail padding. Each solid or masked draw range still caps at 1,000,000 meshlets. Curves share these limits.

The resolve reconstructs perspective-correct UVs and their derivatives from the winning clip-space triangle, samples textures with explicit gradients and applies directional lightmaps after normal mapping. Background pixels get zero G-buffer values and instance ID `~0u`. Picking and motion receive the original view-relative instance ID. The transient visibility word stays local to this frame.

### Inspecting visibility

The Editor's [Visibility Buffer](Shaders/ECSVisibilityDebug.slang) view replaces material resolve with a debug dispatch. It writes color and the same instance IDs used for picking. Triangle colors use instance, meshlet and local triangle indices, so task allocation order does not affect them. Barycentrics use the same clip-space calculation as material resolve. Facing and reactive mask read the packed bits directly. The default queue preserves opaque and masked coverage. Selecting additional debug queues routes those layers through visibility for diagnosis.

Two additional [diagnostics](Shaders/ECSMaterialDebug.slang) run the real bins with write tracking. Select **Surface Program** to distinguish Standard (blue) and Unlit (orange), or **Resolve Writes** for one write (green), missing (red), duplicate or unexpected (magenta) and background (black). The Editor rebuilds the graph only when crossing between raw and instrumented visibility channels. Use the existing **Texture LOD** view for the mip selected using the resolved gradients.

### V4. GPU material binning

[GPUScene](GPUScene/SceneTables.cpp) publishes a parallel [`GSRasterMaterial`](Shaders/MaterialBins.h) table indexed by `GSInstance.materialIndex`. Each entry has a runtime `programID` and a dense `parameterIndex` within that program. Standard and Unlit still read the shared [`GSMaterial`](../Resource/MaterialData.h) PBR data directly. V5 will use the parameter index for packed overrides. The path tracer retains its independent `shaderBlockID`.

1. [Classify](Shaders/ECSMaterialClassify.slang) visits each 8×8 tile after both Hi-Z stages. Each visible lane follows the task, instance and program binding. One 12-byte entry per distinct program holds the tile coordinates and a 64-bit pixel mask. Background lanes clear the G-buffer and picking ID. The classifier emits nothing for empty tiles.
2. [Dispatch setup](Shaders/ECSMaterialArgs.slang) produces a command per program, including `(0,1,1)` for empty bins. Counts above 65,535 use rows of 1,024 groups. The final row bounds check precedes tile reads.
3. [Rasterizer](Rasterizer/MaterialBins.cpp) registers both built-in resolve PSOs even for a Standard-only scene. Changing the material mix can activate an empty bin without rebuilding the graph. Each [resolve](Shaders/ECSMaterialResolve.slang) checks the lane mask before geometry and texture fetches. Missing material indices go to Standard, which preserves picking and shows a magenta diagnostic. The normal path allocates no per-pixel counter and issues no readback.

**Capacity.** Each bin reserves one entry per viewport tile. One thread group owns the tile and appends at most once per program, so both lists can fill together without an overflow path. At 3840×2160 this is 129,600 tiles per program, 2.97 MiB total for both lists and 31.6 MiB of visibility reads in classification. This allocation scales linearly with registered programs. Revisit the list layout before enabling many V5 programs.

Use the [Materials example](../../Examples/README.md#raster-material-gallery) with `--scene=grid --program=standard|unlit|mixed --single --profile` to keep eight material indices and all geometry fixed. Use `--bins` for a separate instrumented frame. The [checks](../../Examples/Renderer/Materials/Checks.cpp) reconstruct masks from coverage, resolved IDs and CPU material assignments and compare every GPU entry independently of append order.

**V3 baseline.** Windows x64 Release, RTX 5060, Vulkan, 3840×2160, 32×18 spheres, no TAA. These are GPU medians in ms over 120 frames per run after eight warm-up frames, using the command in the example above. The graph includes the final blit and excludes readback. All three runs use the shared resolve.

| Program mix | Material resolve | Lighting | Graph |
| --- | ---: | ---: | ---: |
| Standard | 0.987 | 1.205 | 2.869 |
| Unlit | 0.988 | 0.501 | 2.108 |
| Checkerboard | 0.988 | 0.784 | 2.463 |

**V4 measurement.** Same device, scene and sampling procedure. Material total measures the span from the start of classification through the end of the last resolve in each frame. This includes barriers. The median of that span can differ from the sum of individual medians.

| Program mix | Classify | Args | Standard | Unlit | Material total | Graph |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Standard | 0.201 | 0.003 | 0.980 | 0.002 | 1.196 | 3.027 |
| Unlit | 0.196 | 0.003 | 0.002 | 0.921 | 1.131 | 2.256 |
| Checkerboard | 0.193 | 0.003 | 0.494 | 0.459 | 1.161 | 2.724 |

In this workload, V4 added 0.14–0.21 ms to the material stage. A separate 4K checkerboard readback found 48,592 entries per program, 32,740 empty tiles, 324 tiles visited by both programs and 85.29% active lanes across listed tiles. At 513×289 the same geometry produced 1,380 shared tiles and 41.31% active lanes. Profile textured scenes separately before extrapolating these costs.

### V5. Precompiled surface programs

**Deferred.** Retain the [key/value API](#native-and-editor-api) and offline reflection design for a future custom material. The transparency work uses the built-in shaders.

The author writes a typed parameter struct and a surface function in Slang. The offline build combines them with the engine's resolve wrapper. It emits a **complete compute entry point** that the renderer can dispatch directly. Neither the Editor nor the runtime needs a shader compiler or linker.

```slang
struct PaintParams
{
    [Color("Coat tint", 1.0, 0.25, 0.1)] float3 tint;
    [Slider("Coat mix", 0.6, 0.0, 1.0)] float amount;
    [Map2D("Blend mask", "white", "linear")] uint mask;
};

SurfaceData PaintSurface(SurfaceInput input, GSMaterial m, PaintParams p)
{
    SurfaceData s = StandardSurface(input, m);
    float mask = p.mask == ~0u ? 1.0 : SampleMaterialTexture(input, p.mask, m.baseColorUV).r;
    s.baseColor = lerp(s.baseColor, p.tint, saturate(p.amount * mask));
    return s;
}
```

- **Engine inputs.** Supply world position, tangent frame, UVs, explicit UV gradients, material parameters and texture handles. Use [material sampling helpers](Shaders/IMaterialTexture.slang) for resident mips, anisotropy and feedback. Compute perspective-correct barycentrics and gradients from the winning triangle. Neighboring lanes can belong to different primitives or materials. Handle clipped and degenerate projections without NaNs.
- **Author output.** Return linear base color, tangent-space normal, roughness, metallic and scene-linear emission. The wrapper owns the winning pixel, normal orientation, reactive bits, lightmap policy and [G-buffer packing](Shaders/ECSMaterialResolve.slang). Custom code must preserve coverage, depth and the engine lighting model.
- **Parameters.** The typed `PaintParams` declaration belongs to Slang alone. Bind `StructuredBuffer<PaintParams> surfaceParams` once for Paint. The wrapper reads `surfaceParams[parameterIndex]` alongside the standard material. All Paint instances share a bin and a PSO.

#### Native and Editor API

Use a single sparse key/value map of overrides as the only authorable CPU representation of custom properties. Native code, Inspector edits and document transfer share this representation. Native callers need no generated header, per-program C++ type or knowledge of layout. A proposed call looks like this.

```cpp
auto paint = surfaces.Load("Paint.surface.json");
scene.SetSurface(materialIndex, paint, {
    {"tint", float3{1.f, .25f, .1f}},
    {"amount", .6f},
    {"mask", texture},
});
```

- **Resource and Editor** own the program asset reference and overrides. Resolve property names to stable IDs using the manifest. Values carry their type (scalars, vectors or texture references). Report unknown keys and type mismatches. Resetting a property removes the override so it follows the manifest default again. Store asset references for textures in documents.
- **GPUScene** publishes the material-to-program table and packed parameter buffers. On a changed binding, layout, override or texture slot, fill the record from defaults, apply the overrides at reflected offsets, and resolve texture references to bindless slots. Packed bytes are a derived upload cache. No property lookup runs per pixel.
- **Rasterizer** registers programs per device, verifies the shader interface, owns the PSOs and dispatches the bins. The scene passes opaque program handles. Parameter edits invalidate affected histories and update data without creating a new bin or pipeline.

#### Offline reflection and runtime assets

Declare `Color`, `Slider` and `Map2D` as shared Slang field attributes. [Compile offline](../slangc_compile.cmake) with scalar layout and `-reflection-json`. Extract the parameter fields and `userAttribs` from that build, then check member offsets and array stride against the emitted SPIR-V. The Slang declaration is the single source for all artifacts.

| Artifact | Consumer | Contract |
| --- | --- | --- |
| `Paint.spv` | Renderer | Complete resolve entry point. Preserve resource names for [RenderCore binding relocation](../RenderCore/Renderer.cpp). |
| `Paint.surface.json` | Loader and Editor | Generated manifest containing ABI version, program key, bytecode digest, entry point, group size, stride, property IDs, types, offsets, defaults, UI hints and texture semantics. Load once per program. |

Use [RenderCore reflection](../RenderCore/Shader.hpp) to check entry point, workgroup size and named resource types against the wrapper before building a pipeline. Reject incompatible ABI versions, stale manifest/bytecode pairs and invalid layouts. Keep the original visibility and show a diagnostic material on failure. The first version accepts trusted, precompiled programs conforming to this interface.

Build [Inspector](../../Editor/Inspector.cpp) controls from the manifest. Persist the program asset reference and overrides keyed by stable property IDs in [documents](../../Editor/DocumentTransfer.hpp). Store texture asset references. Runtime IDs, byte offsets and descriptor slots are transient. Use defaults for missing overrides and Standard for existing documents. Keep raster overrides independent of PT and bake hashes.

**Offline check.** A Paint experiment with Slang 2026.8 exported all three field attributes. The SPIR-V and a one-off C++ layout check agreed on offsets 0, 12 and 16 and a 20-byte stride. Use those values as a fixture for the V5 key/value packer. Custom dispatch, dynamic material editing and document round trips remain V5 tests.

## Direct radiance contract

[The opaque implementation](Rasterizer/DirectReconstruction.cpp) uses view-local resources in `Foundation_Rasterizer`. [RasterDirectSamples and RasterDirectOutput](Rasterizer/RTScreenLighting.hpp) describe the trace grid and the reconstructed signal. The front-layer work will need its own receiver inputs.

- `RasterReceiver` — domain (`Opaque` or `FrontLayer`), render extent, depth, receiver ID, normal, roughness, material response, validity and motion. Each domain supplies its own guides.
- `RasterDirectSamples` — noisy trace-grid estimates, observation validity and diagnostics. Preserve the raw debug views and [NEE-AT feedback](NEE-AT.hpp). Never feed filtered radiance back into light selection.
- `RasterDirectOutput` carries filtered diffuse and specular on the trace grid when `needsUpsample` is set. [DIRECT upsample and compose](Shaders/ECSRasterScreenCompose.slang) restores the receiver material response while combining with base lighting. This skips two full-resolution RGBA16F intermediates. SSR, SSGI and DIRECT diagnostics need separate scene-linear radiance textures, so those views publish both lobes at render resolution first. These values include visibility, light selection weights and material response before fog or exposure. Future front-layer consumers need explicit validity and lobe coverage to distinguish missing data from valid black.

Keep emission, APV, lightmaps, environment reflections, SSR, SSGI and transmitted background out of both direct textures. The values are outgoing radiance for this material and view, not a general incident-light cache. A consumer adds each covered lobe once, without another BRDF, albedo, shadow or PDF factor.

[BuildRasterRenderGraph](Rasterizer.cpp) defaults to Auto. For RT shadows with neither SSR nor SSGI active, Auto selects DIRECT even in builds without NRD. Active SSR or SSGI selects combined RELAX when available and Raw otherwise. Explicit Raw, RELAX and DIRECT overrides remain available for comparisons. Views without RT shadows allocate no direct history.

With DIRECT, [screen lighting](Rasterizer/RTScreenLighting.cpp) selects `NRD RELAX [Specular]` for SSR alone, `NRD RELAX [Diffuse]` for SSGI alone and one paired `NRD RELAX` pass when both are active. The single-signal resolve writes only the active lobe. Combined direct and path tracing still filter both lobes.

[GTAO](Rasterizer/GTAO.cpp) filters scalar visibility before lighting. With **Temporal accumulation** enabled, both DIRECT and RELAX use [shared geometry reprojection](Shaders/IRasterReprojection.slang) and a separate [half-resolution AO history](Shaders/ECSGTAOTemporal.slang) capped at eight frames. Raw mode and disabling temporal accumulation skip that history. The standalone pass and APV lighting use the same [bilinear upsample](Shaders/IGTAOUpsample.slang). One clamped sample preserves the even-pixel grid at odd extents but can blend visibility across silhouettes. AO does not add a radiance channel to either denoiser.

### Filter representation

DIRECT shares reprojection and neighborhood gathers across its two lobes, but retains separate radiance, moments and weights. SSGI reads only diffuse at the hit, while SSR also needs specular.

Filter in demodulated space, restore the material **once**, at the destination receiver after edge-aware upsampling. For opaque receivers use `D = rawDiffuse.rgb` and `S = rawSpecular.rgb / Fs`, then publish `Ld = D_filtered * diffuseAlbedo` and `Ls = S_filtered * Fs`. Reuse the bounded [specular factor](Shaders/IRasterScreenLighting.slang) and [diffuse convention](Shaders/IRasterScreenIndirect.slang). Preserve [baked diffuse ownership](Shaders/IRasterLights.slang); participating lights still supply live specular.

For the front layer derive the factors from the same [BSDF](Shaders/IBSDF.slang) as `LayerLight`, including transmission, IOR and dielectric reflection. The current opaque shader assumes zero transmission. Do not reuse that assumption for glass. Start with a material-weighted specular signal (`Fs = 1`) where a matching factor is unavailable. Validate the no-filter round trip against the forward BRDF before tuning blur.

### Direct visibility samples

Each valid opaque shadow texel receives one measurement every frame. [Trace](Shaders/ECSRasterDirect.slang) averages `N = 1, 2, 4` draws shared by directional and local lights. Each estimate includes the selection PMF, emitter PDF and any reservoir correction. Blocked samples and null draws count as zero. With a single eligible sun the light ID is fixed, and a delta sun needs only one draw. Tiled reference and Sun Only retain their own light loop.

- The renderer and the Balanced, High and Extreme presets default to 2 spp with STBN. At 50% shadow resolution per axis, this averages at most one visibility ray per two render pixels.
- [Light BVH](Shaders/ILightBVH.slang) mixes the directional and finite analytic subtrees by importance. Uniform uses the same two light index ranges. The sky and emissive clusters remain outside this draw. Replaying a guided ID uses the same subtree roots and mixture probabilities.
- Split the selection interval into `N` strata. With NEE-AT each stratum resamples up to eight candidates and sends at most one ray. The feedback reservoir selects one ID across all draws from unfiltered contributions. The number of feedback slots stays fixed.
- Raster and both path tracers specialize the one-candidate case. Changing between one and multiple candidates requires a graph rebuild when NEE-AT is enabled. Counts 2–8 share a pipeline. Sampled raster also specializes hard shadows.
- **Light sequence** switches between PCG and the existing scalar [STBN atlas](Shaders/ITables.slang) on the shadow grid. Light selection and the two emitter coordinates use separate translations of the mask. PCG jitters within each R8 rank so small intervals remain reachable. These translated axes approximate vector samples. Reservoir replacement keeps its own PCG draws. A missing atlas falls back to PCG.
- Reconstruction accumulates one combined observation per lobe per frame, regardless of the ray count. Debug histories use the same signal. Older scene periods of two or four migrate to 1 spp.

**Deferred — LTC and ray-traced soft shadows.** [Heitz, Hill and McGuire (I3D 2018)](https://casual-effects.com/research/Heitz2018Shadow/) reconstruct `U × filter(S_N) / filter(U_N)` using the same samples and filter weights for shadowed and unshadowed lighting. LTC can approximate one area light's unshadowed contribution. Our [direct lighting shader](Shaders/ECSRasterDirect.slang) shares its default 2 spp across directional and local lights, so the sum `U` still has light-selection noise if we evaluate only the sampled lights. Revisit this for a few area lights or a tiled path that already evaluates every contributing light. Keep the current many-light path unchanged. See the [SIGGRAPH talk, slides 43–49](https://advances.realtimerendering.com/s2018/s2018_real_time_correct_soft_shadows.pdf#page=43).

### DIRECT diagnostics

**Moving lights.** DIRECT and raster RELAX track the scene's selected main directional light per view. Auto uses the first submitted directional, including an extracted HDRI sun when present. Changes below about 0.57° per rendered frame can reuse history. Both filters [limit the number of previous frames](GPUScene/SceneTables.cpp) as the angle increases. At 0.002 radians, DIRECT's **History length** shows up to five frames including the current one. At a direction-vector distance of 0.01 or more, both filters restart. The probe atlas still updates for every sun movement. Other directional lights, power edits and camera cuts retain their existing reset behavior. Local light transforms preserve history, with a relative tolerance of 0.001% on area-light dimensions and power to absorb rotation roundoff.

In the Editor, select **Denoising → Rendered lighting → DIRECT**. Turn temporal accumulation and the direct spatial filter on or off independently. **Viewport → Display → DIRECT denoiser** runs an isolated DIRECT preview even when Rendered uses another mode. Its channel selector changes the [debug pass](Shaders/ECSDirectDebug.slang) without invalidating history. Red and cyan show diffuse and specular in the paired views. The channel tooltips give the other color keys.

- [Trace](Shaders/ECSRasterDirect.slang) averages the light selection PMF weighted by visibility over all draws. A draw contributes zero to this prior if it produces no light or an active guide lacks its ID. A multi-candidate reservoir has a different winner distribution, so it gets a conservative zero prior.
- [Temporal](Shaders/ECSDirectTemporal.slang) stores the mean and root mean square luminance of the frame estimates per lobe. **Observed confidence** displays `C = E[Y]² / E[Y²]`. To compare with the per-draw prior, estimate single-draw variance as `N * Var(Y)`, giving `C / (C + N * (1 - C))`. This is a heuristic for stratified or correlated draws and mixed soft directionals. It preserves the actual moments and keeps a higher sample budget from prematurely shortening history. Hybrid shifts from the prior to this estimate over eight frames. History confidence measures agreement with the current YCoCg neighborhood separately.
- [Spatial](Shaders/ECSDirectSpatial.slang) uses four rotated taps or eight for young histories. The [shared DIRECT upsampler](Shaders/IRasterDirectUpsample.slang) normalizes surviving weights per lobe and restores material response once. A debug output exists only for a view that requests it.

Run `ExampleRenderer_Probes --test-direct` on an inline ray tracing device. Two coincident colored lights test the eight-frame selection error and exact stratification against tiled lighting. After twelve warm-up frames, the 16-light fixture reports mean RGB, per-pixel temporal variance and variance of eight-frame averages over 64 frames on a 16×16 patch. Keep combined RELAX as the default while the motion and performance gates remain open.

## Reconstruction and frame dependencies

1. **Visibility.** Build the opaque receiver from the resolved G-buffer. Prepare both post-opaque draw lists against opaque Hi-Z as soon as depth is final. Front capture can overlap opaque material resolve and lighting when dependencies permit.
2. **Independent work.** Run direct tracing on compute where supported. Keep [SSR/SSGI Hi-Z tracing](Shaders/ECSRasterScreenTrace.slang) and base lighting independent of direct reconstruction. Build TLAS and light data once per scene update; declare graph reads and writes across queues.
3. **Temporal.** On each domain's own lighting grid reproject HDR color, luminance moments `E[Y]`, `E[Y²]` and valid sample count per lobe. Check receiver identity, expected previous depth, normal and roughness per tap before interpolation. Start with a 5×5 YCoCg neighborhood clip over observed samples and shorten history when it falls far outside the bounds. Bound HDR second moments against overflow. [Fractional shadow transmittance](Shaders/ISceneRay.slang) is not Bernoulli: use `max(E[Y²] - E[Y]², 0)`, not `mean * (1 - mean)`.
4. **Spatial and publish.** Try one rotated sparse bilateral pass, starting with four taps and more on newly exposed pixels. Gate by relative standard deviation and history age. Use plane distance, normal and a tighter roughness-dependent specular test. Fill holes from compatible neighbors only. Feed the temporal result, **not** the spatial output, into next frame. Use [the actual grid centers](Shaders/IRasterGrid.slang) at odd and fractional extents. Start with explicit full-resolution outputs; consider fusing their production only after profiling.
5. **Opaque hit lighting.** Resolve hits after both `hitPixels` and opaque direct radiance are ready. SSGI reads the hit's base diffuse plus `Ld`; SSR additionally reads base specular plus `Ls` (still a camera-view approximation). Retain the ambient term when the base aliases emission. Never read the current indirect resolve recursively. Filter indirect signals on the GI grid only; initially allow indirect-only RELAX or raw GI. Do not run combined RELAX on top of the new direct result.
6. **Compose.** Add direct once at the opaque receiver. Preserve [the existing replacement of ambient and environment](Shaders/ECSRasterScreenCompose.slang) by confidence-weighted screen lighting. With RT direct off, base lighting already owns direct. Apply fog, transmission and blended layers, then `AfterLighting` and postprocessing as today. Do not enable the fused opaque scene-color shortcut when a later writer would be bypassed.

**Missing data.** Every valid shadow texel carries a measurement, including black. At reduced resolution a render pixel can still lack a compatible tap. In that case omit the missing opaque term and flag the gap. Use only samples from the same domain. With temporal filtering disabled, use current-frame samples only.

**History lifetime.** Allocate temporal resources per view, domain and grid. Use `IsPreviousValid`, frame continuity, the surface [reprojection key](GPUScene/SceneTables.cpp) and view reset epoch. Invalidate on cuts, projection or layout changes, incompatible material/geometry changes and layer replacement. Do not restart the entire view on every animated pose. Use [geometry motion](GeometryMotion.cpp) in previous-minus-current UVs, correcting for jitter once. Reject invalid or untracked movement. Keep direct history independent of FSR, TAA and NEE-AT.

## Front layer

**Front lighting caches the nearest eligible transparent surface's own direct radiance.** Capture one owner per render pixel across Transmission and Transparency. A single mesh can own some pixels and be a deeper layer at others. Every layer, including the winner, stays in the GPU-driven forward stream for composition.

Consider sunlit glass at 2 m, a second pane at 3 m and a wall in shadow at 10 m. At a covered pixel `p`, the first pane owns the front record. The second pane evaluates its own forward lighting. At a hole in the first pane, the second can own the record.

| Data | Use at the first pane |
| --- | --- |
| Opaque depth and Hi-Z | Cull hidden geometry and seed the private depth test. |
| Scene lights, light BVH, TLAS and reconstruction code | Reuse scene data and algorithms. Evaluate light selection, visibility and the glass BSDF at the glass surface. |
| Front `Ld[p]` and `Ls[p]` | Supply only the matching fragment's direct diffuse and specular response during replay. |
| Opaque color at `q = TransmissionTap(...)` | Sample the lit wall for the refracted background, attenuated by `through` in [forward shading](Shaders/ETransparency.slang). This term stays out of front direct history. |

Opaque direct samples, shadow results, motion and lighting history belong to the wall. Even when `q == p`, the glass needs its own lighting. AVBOIT separately estimates camera transmittance for blending. A front match changes the fragment's lighting, leaving its compositing weight and the visibility of deeper layers unchanged.

### V6. Capture and replay

The [reference implementation](Rasterizer/FrontLayer.cpp) captures one eligible surface per pixel. In **Transparency → Diagnostics → Front diagnostic**, **Capture guides** records the nearest lit surface and occupied 8×8 tiles for GPU timing. **Replay matches** counts matching fragments in the forward draws using frame-local instance, primitive and a two-ULP device-depth tolerance. Black means no receiver, green means exactly one match, red means a missing or unexpected match and magenta means multiple matches. Both diagnostics temporarily use forward lighting on all visible layers. Choose **Off** to restore the authored front and back settings. These overrides stay local to the viewport. Reduced AVBOIT and the independent fragment-list reference bypass the diagnostics.

The private D32, two R32U IDs, two RGBA16F targets and RG16F IOR/coverage total 32 bytes per pixel before aliasing. Only the match diagnostic needs a further R32U counter and RGBA8 view. A zero instance tag is empty. An occupied pixel stores instance index plus one and the original primitive ID. The normal uses signed octahedral coordinates.

The visibility rule follows the first layer of [Cass Everitt, *Interactive Order-Independent Transparency* (NVIDIA, 2001)](https://www.eng.utah.edu/~cs5610/handouts/order_independent_transparency.pdf). We stop after the nearest eligible layer and replay all surfaces for compositing. [Daniel Wright, Krzysztof Narkowicz and Patrick Kelly, *Lumen: Real-time Global Illumination in Unreal Engine 5* (SIGGRAPH 2022), slides 189–190](https://www.realtimerendering.com/advances/s2022/SIGGRAPH2022-Advances-Lumen-Wright%20et%20al.pdf#page=189) describe a front-layer G-buffer for translucent reflections. Here the guides will feed direct lighting in V7.

Compare a private front VBuffer that stores only the winning ID, facing and depth, then resolves built-in interface parameters on occupied tiles. Reuse geometry decoding and the receiver contract. Preserve transmission and IOR even though the custom opaque surface has neither field. Measure the extra capture and replay cost against the forward work saved.

1. Split queue preparation from `BuildLayer()` in [Transparency.cpp](Rasterizer/Transparency.cpp). Reuse the same [compacted lists](Rasterizer/DrawQueue.cpp), LOD, deformation, face culling, jitter, alpha texture gradients and discard rules for front capture and final drawing. Preserve AVBOIT's depth events. Do not re-cull or re-sort for lighting.
2. Seed a private reverse-Z depth target from opaque depth. Clear the front ID to invalid. Only lit materials requesting sampled direct lighting compete. Discard zero coverage **before depth writes**. Record the winner's instance, primitive, facing-correct normal, base color, roughness, metallic, transmission and IOR or equivalent evaluated data. Mark occupied tiles after visibility. The [picking passes](Rasterizer/Transparency.cpp) illustrate depth seeding, but picking is on demand and must also see ineligible layers.
3. Replay both queues against opaque depth. Verify ownership with an ID match view before changing any lighting. Keep opaque Hi-Z, screen-trace depth, picking and postprocess motion intact.

#### V6 Classroom check

RX 9070 XT, Vulkan Release Editor, 3840×2160 at 100%, FSR, APV, 50% shadow scale. Two runs per mode in opposite order, 72 warmup frames then 256 measured frames each. Values show the range of run medians and p95s for camera GPU time. Match counts came from separate diagnostic runs of 38 frames per scene. The second scene restores Blended on material 139 in a copy to exercise AVBOIT alongside transmission.

| Scene | Off median / p95 (ms) | Capture median / p95 (ms) | Median occupied pixels / tiles |
|---|---|---|---|
| Classroom | 19.73–20.05 / 20.25–20.50 | 19.80–19.92 / 20.15–20.17 | 1.78% / 2.24% |
| Classroom + Blended | 21.40–21.44 / 21.77–21.77 | 21.85–21.87 / 22.14–22.17 | 8.63% / 9.37% |

Both scenes had zero missing or duplicate matches. The original scene's frame delta changed sign across runs. The two-queue case added 0.40–0.47 ms. The original transmission pass still cost about 3.35 ms with capture enabled. V7 must measure how much of that work a front match can actually skip. Capture alone reserves up to 253.1 MiB of full-resolution guide payload at 4K before tile flags, alignment or aliasing.

### V7. Front direct reconstruction

Under **Transparency → Layer lighting → Front layer**, **Forward** is the default. Choose **Temporal direct** to reconstruct front lighting. The document stores `raster.frontDirect`. Older benchmark tables call these modes Off and Full. Reduced AVBOIT and the independent fragment-list test retain the forward reference.

1. [Front direct](Shaders/ECSFrontDirect.slang) launches one group per 8×8 tile. Empty groups exit before reading guides. Each valid pixel evaluates the [shared forward light loop](Shaders/ILayerDirect.slang) at the front world position with its own normal, base color, roughness, metallic, transmission and IOR. The producer uses the same distant lights, small local lists or analytic BVH sampler and shadow flags as forward. It tests incident energy at the front receiver. It does not use opaque tile bounds, NEE-AT feedback or opaque motion. The sample index advances with the graph frame even when `rasterCoverageFrame` is fixed.
2. [History](Rasterizer/FrontLayer.cpp) retains the previous instance tag, primitive, depth and normal, plus two RGBA16F direct signals with ages. The cleared instance tag guards reads from unwritten pixels. Reproject a static receiver into the previous jittered camera. Reject moving, new and deforming surfaces, mismatched IDs, depth or normal discontinuities, camera resets, scene key changes and frame gaps. Diffuse history caps at eight samples. Specular history caps at one to eight depending on roughness. This first version uses a single temporal tap and no spatial filter.
3. [Replay](Shaders/ETransparency.slang) checks the V6 identity and requires positive ages for both lobes. A hit adds both signals and skips all forward direct queries. Invalid results and deeper fragments use the original per-fragment loop. Emission, probes, sky, Fresnel, `TransmissionTap`, fog and compositing stay in forward. `frontStatistics` enables optional counts of hits, fallback fragments, shadow visibility calls, accepted histories and produced receivers.

#### V7 Classroom check

RX 9070 XT, Vulkan Release Editor, 3840×2160 at 100%, FSR, APV, 50% shadow scale. The benchmark process was restricted to two logical CPUs. Each timing run discarded 72 warmup frames and measured 256 frames without counter atomics. The second scene uses the same material 139 change as V6. Pass times may overlap.

| Scene | Off median / p95 (ms) | Full median / p95 (ms) | Front direct (ms) | Transmission Off → Full (ms) |
|---|---|---|---|---|
| Classroom | 19.64 / 19.93 | 20.69 / 22.15 | 0.63 | 3.34 → 3.25 |
| Classroom + Blended | 21.05 / 21.25 | 22.17 / 23.39 | 1.06 | 3.31 → 3.21 |

The queue schedule also changed. On the original camera the median overlap of opaque RT direct and Lighting fell from 1.88 ms to zero. The median start of screen hit resolve shifted from 9.34 to 9.54 ms. The reduced RT pass duration in isolation therefore overstates any savings. Compare the complete camera interval.

In separate 38-frame diagnostic samples, the produced and matched counts agreed every frame. Classroom had about 148k matches, 180k fallback fragments, 301k front and 458k fallback shadow queries per frame (medians). The Blended variant had about 715k matches, 290k fallbacks, 1.44M front and 679k fallback queries. AVBOIT shading fell from 1.07 to 0.60 ms, but the full frame got slower in both scenes. Full moves the winner's shadow work to compute and still pays for the deeper layers.

At 4K the current guides, previous receiver data and double-buffered signals total 84 bytes per pixel or 664.5 MiB of nominal payload before tile flags, alignment and aliasing. This is not a peak allocation measurement. Investigate compact storage and cheaper deeper-layer lighting before promoting the mode. A specular-only experiment needs a diffuse alternative that avoids the shadow loop.

### V8. Back-layer lighting experiments

**Transparency → Layer lighting → Back layers** controls only lit fragments strictly behind the nearest eligible surface. Depth ties within two ULPs keep full lighting. Missing V7 ownership data and failed front reconstruction fall back to forward lighting. Authored unlit materials still bypass lighting. AVBOIT coverage, ordered transmission, fog, emission, picking and composition stay on their original paths.

| Back layer lighting | Direct light | Sky, probes and Fresnel | Transmission |
|---|---|---|---|
| Forward (default) | Forward reference | Yes | Original |
| Indirect only | Skipped | Yes | Original |
| Unlit | Skipped | No | Unlit transmission with base color and emission |

With **Front layer → Forward**, choosing either cheaper mode captures only D32 depth, about 31.6 MiB at 4K before alignment. The winner uses the original forward light loop. No evaluated guides, occupied tiles, direct buffers or temporal history are needed. **Temporal direct** uses the V7 winner and the same cheaper back-layer options. Reduced AVBOIT, fragment-list capture and front diagnostics bypass these options. The document stores `raster.backLayer`. When building a custom graph, check changes to `GetRasterFrontQueues()` whenever `UsesFrontLayer()` is true.

**Transmission receives RT shadows** defaults to off, including in older documents without `raster.transmissionShadows`. The forward draw uses the existing non-RT shader. Temporal direct tests the receiver queue in mixed scenes and uses the non-RT shader when only transmission is eligible. Direct illumination and refraction remain active on lit surfaces. Enabling this option also requires **Raster lighting → Ray-traced shadows**. Blended receivers and shadow casting keep their own rules. The V7–V8 timing tables below predate this change and used shadowed transmission when RT shadows were enabled.

- [ ] **Deferred.** Reuse directional incident lighting or per-light visibility in occupied froxels. See [the shared lighting proposal](FROXEL_PLAN.md#shared-lighting-for-deeper-transparent-surfaces).

#### V8 Classroom check

Same hardware, document, camera and settings as V7. Each cell gives camera GPU median / p95 in ms over 256 frames after 72 warmup frames. Timings exclude counter atomics and readback. The first three rows keep the nearest lit surface in forward.

| Front | Back | Classroom | Classroom + Blended |
|---|---|---:|---:|
| Off | Full forward | 19.89 / 20.12 | 21.40 / 21.65 |
| Off | Indirect only | 18.87 / 19.17 | 20.03 / 20.30 |
| Off | Unlit | 18.86 / 19.86 | 20.02 / 20.28 |
| V7 Full | Full forward | 20.72 / 20.92 | 22.17 / 22.45 |
| V7 Full | Indirect only | 19.68 / 19.88 | 21.09 / 21.25 |
| V7 Full | Unlit | 19.61 / 19.89 | 21.02 / 21.20 |

With front lighting off, **Indirect only** saved 1.02 ms and 1.37 ms. Reversing the order of the three runs reproduced the savings at 1.02 ms and 1.38 ms. Screen-space transmission fell from 3.35 to 2.21 ms in Classroom and from 3.32 to 2.19 ms in the Blended variant. The latter also reduced AVBOIT shading from 1.07 to 0.86 ms. The depth copy took 0.05–0.06 ms and each depth draw took about 0.03 ms. These pass intervals can overlap.

In separate 38-frame diagnostics both cheaper modes reported zero deeper shadow queries in every frame with front lighting off. The two scenes had about 180k and 290k deeper fragments per frame. The [OIT regression](../../Examples/Renderer/OIT.cpp) crosses a blended pane and a transmissive pane, checks direct queries, and isolates direct, ambient and unlit contributions in separate RGB channels.

On frame 40, the share of pixels with any display RGB channel differing from the forward reference by more than 8/255 was 0.30% / 0.28% for Indirect only and 1.09% / 1.65% for Unlit (original / Blended). Repeating the reference gave about 0.02% in either scene. Check the right windows, where Unlit brightens the glass. These are single-frame output differences with postprocessing. Motion and other scenes still need review.

Prefer **Off + Indirect only** for further testing. Unlit saved an additional 0.005–0.144 ms across both orders and scenes. Keep the default unchanged until the quality tradeoff is better understood.

### V9. G-buffer direct shadow casters

**Raster lighting → Direct shadow casters** changes the inline shadow queries of [Raster RT direct lighting](Rasterizer/RTScreenLighting.cpp) only. Forward transparent shading, front-layer lighting, fog, probe baking and path tracing keep their own visibility rules. The document stores `raster.rasterShadowCasters` and defaults to Full. The two diagnostics save as Full.

| Policy | How the query handles geometry |
|---|---|
| Full | Existing alpha, stochastic coverage and continuous transmittance |
| Cutout only | Keep opaque, discard-tested and stochastic coverage. Ignore Blended, Additive and Transmission queues inside the candidate loop. |
| Opaque only | Cull non-opaque intersections. This drops foliage and character alpha cards too. |
| Force opaque (debug) | Treat every triangle as solid, including windows and transparent holes. |
| Skip traversal (debug) | Return unit visibility while still evaluating direct lighting. |

[ShadowVisibility](Shaders/IRasterLights.slang) uses separate compiled variants for both light samplers and both direct reconstruction paths. Opaque only and Force opaque keep the biased ray and first-hit query. They remove candidate confirmation, material records, geometry pages and the material sampler. Receiver flags can still read the instance table. Light selection, STBN, BSDF evaluation, signal writes and NEE-AT feedback can still run. Skip traversal also removes the TLAS binding. The [OIT tests](../../Examples/Renderer/OIT.cpp) check receiver visibility behind glass and additive panes for each policy with camera colors and picking held fixed.

#### Classroom measurements

Desktop Classroom, camera 1, 5366 nodes, 6098 instances, two APV volumes. RX 9070 XT, Vulkan Release, 3840×2160, 1920×1080 shadow grid, two local draws, BVH + NEE-AT, front lighting off, unlit back layers. The benchmark used a project copy and two logical CPUs. Each run warmed up for 72 frames and measured 256. Direct columns report median Commands time in ms. The last two columns cover the complete Rendered camera GPU interval. Readback and counters ran separately.

| Casters | RT direct view | Rendered direct | Camera median / p95 | Reverse-order camera median |
|---|---:|---:|---:|---:|
| Full | 4.068 | 7.787 | 20.746 / 21.263 | 20.628 |
| Cutout only | 3.945 | 7.630 | 20.608 / 21.118 | 20.568 |
| Opaque only | 2.853 | 6.270 | 19.385 / 19.929 | 19.126 |
| Force opaque | 3.311 | 6.826 | 19.785 / 20.479 | 19.867 |
| Skip traversal | 0.898 | 4.260 | 17.230 / 17.785 | 17.449 |

The async Rendered interval spans graphics work including GTAO, Lighting and screen tracing. With a single queue the Rendered direct medians were 4.690, 3.058 and 0.879 ms for Full, Opaque only and Skip traversal. Corresponding camera medians were 21.184, 19.614 and 17.380 ms. These experiments change both traversal and the visibility-dependent NEE-AT feedback. Pass differences cannot isolate the cost of divergence.

Four instrumented Full frames in Rendered showed about 4.18M shadow queries per frame. About 845k queries encountered at least one non-opaque triangle. Of 933k candidate evaluations, about 201k were material 98 (fir twigs). A separate Wave64 diagnostic counted whether each shaded lane encountered any candidate across all lights. About 25.4% of shaded lanes did. About 71.4% of waves with shaded lanes contained both cases. This measures uneven coverage across a wave, not instruction-level utilization.

On frame 64, the share of Rendered pixels with a display RGB channel changing by more than 8/255 from Full was 3.80% for Cutout only and 6.64% for Opaque only. A second Full capture differed by 0.009% at that threshold. Inspect the character and the right windows. Keep Full as the reference. Opaque only is a speed/quality choice. Before promoting Cutout only, test filtering the blended and transmissive queues with a dedicated TLAS mask to avoid entering their candidate code.

## Implementation and exit tests

Keep lighting fixed for V3–V5 and the resolved G-buffer fixed for opaque reconstruction tests A and B. V6 can start with the current forward reference. V7 needs both validated direct reconstruction and V6 ownership.

**Deferred optimization.** A pure additive queue has zero optical depth and unit visibility. If revisited, compare lit and unlit [OIT panes](../../Examples/Renderer/OIT.cpp) at fixed resolution, coverage, layer count and shadow settings before adding a dedicated path. Mixed stacks still need attenuation by nearer blended layers.

### Visibility and surface shaders

- [x] **V1. Split coverage.** Both Hi-Z stages use solid and masked lists. [Probes checks](../../Examples/Renderer/Probes/Checks.cpp) switch opacity on overlapping panels and read back the winning instance, material and reactive bits.
- [x] **V2. Standard surface prototype.** Resolve static meshes, dynamic meshes, curves and lightmap variants into the existing G-buffer. Tests exercise reused draw slots across stages, odd extents, background IDs, UV transforms, mip choice and mirrored lightmap receivers.
- [ ] **V2 validation.** Stress the list limits. Check UV seams and normal maps at grazing angles and count coverage invocations on dense foliage. Compare whole-frame cost with fixed captures from the prior revision.
- [x] **V3. Discard, Additive and Unlit.** [Probes](../../Examples/Renderer/Probes/Checks.cpp) checks alpha below, at and above the cutoff in both Hi-Z stages. [OIT](../../Examples/Renderer/OIT.cpp) checks picking, shadows, perforated glass, unit-alpha additive textures and both layer orders in Forward and AVBOIT, including reduced shading. The [V3 measurements](#v3-material-routing) cover one and 128 fixed slices. Additional runs cover lit effects, fog and transmission.
- [x] **V4. Unified binning.** [Materials](../../Examples/Renderer/Materials/Checks.cpp) verifies Standard, Unlit and mixed tiles, shared programs, odd extents, picking, background, one writer per visible pixel and identical mixed HDR output against single-program references. A 2056×2048 masked foreground over a solid rear plate fills both lists to 65,792 entries, including multi-row dispatch padding. An empty scene on the same graph then produces two zero-width dispatches. Twelve fixed captures matched V3 byte for byte, including the five raw visibility channels, gallery, grid, AVBOIT, single frame and TAA.
- [ ] **V5. Precompiled Paint (deferred).** Mix Standard and Paint in one visibility draw. Compare with direct evaluation at fixed inputs. Test native and Inspector edits, texture rebinding, undo, save/reload and old documents. Validate missing programs, layout mismatches and stale manifests. Changing parameters should affect only the intended material and its histories, without adding a program bin.

### Direct reconstruction and front lighting

- [x] **A. Opaque direct prototype.** Separate the direct producer from [screen lighting](Rasterizer/RTScreenLighting.cpp). Compare raw, existing RELAX, full-rate native bypass, temporal only and temporal + spatial in [Probes](../../Examples/Renderer/Probes/Checks.cpp).
- [ ] **A validation.** Extend the native checks to fractional blockers, soft Sun Only, skinned receiver motion, and per-lobe comparisons against a converged reference.
- [x] **B. Local sampling and indirect prototype.** Compare 1/2/4 spp with PCG and STBN, keep tiled reference, and publish DIRECT radiance to SSR/SSGI. The odd-extent checks sample 25/50/100% shadow resolution and a mismatched GI grid.
- [ ] **B validation.** Compare signed mean error per lobe over complete STBN cycles. Exercise all direct/SSR/SSGI combinations with mismatched grids, APV, sky misses and full versus indirect-only lightmaps where supported. Check direct-only changes do not add energy twice. Measure any extra lag from filtering a hit lit by filtered direct.
- [x] **V6. Queue replay and front capture.** [OIT](../../Examples/Renderer/OIT.cpp) checks overlapping panes, near-coplanar layers, a double-sided shell, holes, an unlit foreground, an opaque blocker and moving glass crossing a pane. It checks tile occupancy and one match per owner, including after a camera cut. Forward and AVBOIT preserve opaque depth/ID, pick depth/ID and both composite buffers byte for byte under normal, reversed and shuffled submission.
- [x] **V7. Front lighting.** [OIT](../../Examples/Renderer/OIT.cpp) checks single and stacked panes, fallback and front shadow query counts, history reuse, a changed winner and a camera cut. A black backdrop isolates the red channel of each lobe under a finite sun. Over 32 frozen-pose frames the mean diffuse and specular values differed from forward by 0.13% and 0.17% respectively. Both the default AVBOIT run and the Forward run built without NRD passed, including the stacked checks with ray shadows disabled and enabled. With a hard sun, changing only the opaque backdrop changed the refracted composite while both center-pixel direct values stayed fixed.
- [ ] **V7 validation.** Compare the optional front VBuffer at equal coverage and ray budgets, measure per-pixel error and variance against converged references, and profile moving occluders and full-screen stacks.
- [x] **Opaque controls.** DIRECT reconstruction and confidence modes in the [Inspector](../../Editor/Inspector.cpp), [document round trips](../../Editor/Tests/Document.cpp), raw direct/visibility and DIRECT diagnostics.
- [x] **V6 front controls.** Capture guides and Replay matches rebuild on queue or eligibility changes, including changes that leave the queue mask unchanged.
- [x] **V7 front controls.** Temporal direct rebuilds the graph on mode changes. The document history and save/open tests cover persistence.

### Performance gate

- Use a fixed Classroom camera at 4K Native AA, Balanced, with baking idle. Also measure low-overdraw geometry, dense masked foliage and a mixed-program scene. Record the camera, build, active queues and program counts. Compare the complete visibility cost including culling, both Hi-Z stages, classification, geometry fetch, texture feedback and material writes. [Pass timestamps](../RenderCore/Renderer.cpp) include transitions and can overlap. In the [Editor profiler](../../Editor/Manual/Guide.md#inspect-the-render-graph), enable Async Compute to compare Setup, Commands and the other queue's work, then repeat with Async Compute off. Use whole-frame deltas for savings.
- Compare quality at equal ray budgets, then cost at matched error. Record pre-tonemap per-lobe RMSE, temporal variance, edge profiles and frames to recover after a moving blocker. A tiled frame still samples finite emitters; use many frozen-pose samples for the reference.
- Measure warm median/p95 GPU time for the whole frame and the direct, hit resolve, front, fallback and composite passes. Account for async overlap. Test 1080p and 4K, native without AA, TAA and FSR, with no panes, sparse panes and full-screen stacks.
- Two full-size RGBA16F outputs alone cost 31.6 MiB at 1080p or 126.6 MiB at 4K per domain, before guides and histories. Report peak live bytes and tile coverage separately. Require no front work or allocations when disabled or no eligible queues exist. Promote a mode only if the complete path beats its baseline at comparable quality.

## Decisions for the next review

1. How much overdraw and material complexity justify fetching the visible triangle again in compute?
2. For mixed surfaces, how sparse must tile occupancy become before pixel compaction pays for its extra storage and dispatches?

## References

- [MegaLights, SIGGRAPH 2025](https://advances.realtimerendering.com/s2025/content/MegaLights_Stochastic_Direct_Lighting_2025.pdf) and [UE front-layer translucency](https://dev.epicgames.com/documentation/unreal-engine/megalights-in-unreal-engine) — separate lighting before forward composition.
- [SVGF](https://cwyman.org/papers/hpg17_svgf.pdf) and [Call of Duty VRRT](https://advances.realtimerendering.com/s2026/index.html#vrrt) — variance, sparse histories and disocclusion. Defer paired temporal gradients and adaptive ray allocation until the fixed-budget tests expose a need.
- [URP pass tags](https://docs.unity3d.com/6/Documentation/Manual/urp/urp-shaders/urp-shaderlab-pass-tags.html) — forward-only materials in a deferred renderer.
