Examples
---
## Mesh position packing

Static meshes use a 16-byte `FQVertex`. The cook fits SNORM16 positions to the mesh bounds. Store `positionBounds` with the packed bytes. Vulkan reads the normalized-to-object transform directly from the mesh header when building the BLAS.

Dynamic triangle meshes always use a 20-byte `FDynamicVertex` with object-space FP32 positions. Both formats use the same 32-bit tangent frame and FP16×2 UVs. CPU producers call `FDynamicVertex::Pack` and `UpdateDynamicMeshCPU`. GPU producers call `UpdateDynamicMeshGPU` and write `PackDynamicVertex(...)` through `GSGPUMeshOpen`. Neither path requires deformation bounds. With `KeepPositionHistory`, each previous mesh position takes 12 bytes.

[Dynamic.cpp](Renderer/Dynamic.cpp) updates tree branches on the CPU and leaves in a compute shader. Run `ExampleRenderer_Dynamic --test` to check visibility and motion vectors for both streams offscreen.

Rebuild shaders and recook older desktop scenes for FSCN v46. The editor regenerates rigid mesh products with APV topology data. Rebake diffuse probes into a single FAPV v15 field.

## Visibility buffer regression

Run [ExampleRenderer_VisbilityBufferDebug](Renderer/VisibilityBufferDebug.cpp) for a headless check of triangle IDs, barycentric reconstruction and material resolve. Run it again with `--no-occlusion` to exercise single-stage culling. Each run saves a log, PNGs and raw ID images under `Evidence`. Compare instance IDs and local triangle indices across runs. Task allocation order can change even when coverage is identical.

On Windows x64, build `ExampleRenderer_VisbilityBufferDebug_Package` from a Visual Studio developer shell to create a portable ZIP in the build directory. The main executable uses shader printf and bounds checks. The `Stock` folder uses the regular shaders. Both use the same per-primitive ID path.

## Raster material gallery

Build and run [ExampleRenderer_Materials](Renderer/Materials.cpp) on a Vulkan device with mesh shaders. The [scene](Renderer/Materials/Scene.cpp) generates all geometry, textures, labels and lighting locally.

| Keys | What to compare |
| --- | --- |
| **1** and **2** | Standard and Unlit share a striped texture. Turn **Light** down to zero to remove the directional lights. |
| **3** and **4** | Stochastic and Discard share graded holes. Try **T** for single-frame coverage and move **Cutoff** to change the hard mask. |
| **5** and **6** | Blended and unlit Additive surround opaque cores. Move **Alpha** and switch between Forward and AVBOIT with **B**. |
| **7** and **8** | Transmission and Cutout Glass refract the same striped chart. **Cutoff** also controls the holes in the glass. |

Click a number or press its key to isolate a sample. **R** or **0** restores the camera and stops rotation. **Space** toggles rotation, **H** hides the controls and **V** cycles through lit, base color, texture mip, five raw visibility channels and two material diagnostics. Drag to orbit, right-drag to pan and scroll to zoom.

The raw views show triangle IDs, instance IDs, barycentrics, facing and reactive coverage before forward layers. **Program** shows the actual resolve writer in blue for Standard and orange for Unlit. **Writes** shows one write in green, missing writes in red, unexpected or duplicate writes in magenta and background in black. These two diagnostics run the binned shaders with a per-pixel counter. The gallery has a full-screen backplate, so use the grid to inspect background pixels.

**G** switches to a grid of 32×18 spheres. **P** cycles through mixed, Standard and Unlit shading. All three use the same geometry, eight material indices, base colors and lights. Adjust density with `--columns=2..128`. Use `--help` for all options.

Run headlessly from the build's `bin` directory. A lit capture accumulates 48 frames by default. Debug views and `--single` default to one frame. Set `--frames=N` to override either default.

```powershell
.\ExampleRenderer_Materials.exe --capture=gallery.png
.\ExampleRenderer_Materials.exe --focus=8 --cutoff=0.75 --angle=30 --capture=glass.png
.\ExampleRenderer_Materials.exe --view=reactive --capture=reactive.png
.\ExampleRenderer_Materials.exe --scene=grid --view=program --capture=program.png
.\ExampleRenderer_Materials.exe --scene=grid --view=writes --capture=writes.png
.\ExampleRenderer_Materials.exe --scene=grid --bins --width=3840 --height=2160
.\ExampleRenderer_Materials.exe --test-materials
```

The [GPU checks](Renderer/Materials/Checks.cpp) read back opaque IDs, picking, reactive coverage and linear HDR results for both transparency methods. They check the effects of cutoff, zero alpha and lighting changes. At 513×289 the grid check compares mixed diffuse and specular pixels against the two single-program renders. A 2056×2048 stress case fills both lists, exercises multi-row dispatch and then clears the scene on the same graph. A failed check exits with an error.

`--bins` runs a separate diagnostic frame for the selected scene and resolution. It checks coverage, per-pixel ownership, both indirect commands and all tile masks. `extra_visits` counts additional program entries beyond the number of occupied tiles. `active` is the fraction of covered pixels among the 64 lanes per listed tile, excluding dispatch padding. You can combine this check with `--profile` to measure the uninstrumented path separately.

For a GPU timing comparison, keep the camera still and disable TAA. The following PowerShell command writes one CSV per shading mode.

```powershell
foreach ($program in 'standard', 'unlit', 'mixed') {
    .\ExampleRenderer_Materials.exe --profile --scene=grid --program=$program --single --width=3840 --height=2160 --frames=120 |
        Where-Object { $_ -like 'Materials,*' } | Set-Content "$program.csv"
}
```

`--profile` skips eight warm-up frames and reports the number of valid GPU samples, median and p95 in milliseconds for each pass. The `graph` row measures the span from the first pass through the final blit, excluding readback. `Material total` spans classification through the last indirect resolve. The individual rows separate classification, dispatch setup, Standard and Unlit. Use `Lighting` to see the downstream effects of Unlit.

## Stochastic order-independent transparency

Build and run [ExampleRenderer_OIT](Renderer/OIT.cpp). The example generates its own geometry and uses the renderer's existing alpha coverage tests. Each sample sees the nearest surface that passes its test. For independent tests, a layer with opacity `a` behind `n` equally opaque surfaces contributes with probability `a * (1 - a)^n`. The order along the view ray matters. The order of the instance table should only affect the sample pattern.

Select **Ribbons** and **Shuffle/frame**. The ribbons cross, so their depth order varies across the image. The colored numbers in the upper right show the first nine submitted layer IDs on wide windows. Compare **Single frame** with **TAA**, then try **Forward** and **Reverse** without moving the camera. Compare the converged colors, since reordering changes the blue-noise pattern. **Panes** shows a stack of cutouts. **Shells** includes both sides of each sphere. For 128 layers, try an opacity of 0.02.

**Space** starts or pauses rotation independently of shuffling. **R** restores the initial view and stops rotation. **H** toggles the HUD. Devices with inline ray tracing also offer **RealtimePT** and **ProgressivePT**. Raster and RealtimePT share a screen-space TAA resolve that shortens its history during movement. RealtimePT uses full-resolution samples with NRD and SHaRC disabled. ProgressivePT accumulates one sample per pixel each frame and restarts when the camera or geometry moves.

To capture a repeatable comparison, run from the executable directory. Captures default to 1280 × 720 with 96 frames for accumulation or one for `--single`. Add `--play` for a fixed 1/60 s animation step per captured frame.

```powershell
.\ExampleRenderer_OIT.exe --scene=ribbons --order=shuffle --single --capture=single.png
.\ExampleRenderer_OIT.exe --scene=ribbons --order=shuffle --frames=96 --capture=taa.png
.\ExampleRenderer_OIT.exe --scene=ribbons --order=reverse --frames=96 --capture=reverse.png
.\ExampleRenderer_OIT.exe --scene=shells --mode=realtime --layers=6 --alpha=0.15 --capture=shells.png
.\ExampleRenderer_OIT.exe --scene=panes --mode=progressive --frames=256 --capture=panes.png
```

## Forward transparency and AVBOIT

In [OIT](Renderer/OIT.cpp), use the Raster transparency button or `--transparency=stochastic|forward|avboit`. The default is stochastic. Forward sorts instance centers back to front. AVBOIT estimates front visibility from a reduced optical-depth grid and computes background transmittance at full resolution. Both keep the opaque depth for lighting and postprocessing. Editor picking resolves the nearest nonzero-alpha layer at full resolution. PT keeps its own alpha and transmission handling.

Set `GSMaterial::alphaMode` to `GSAlphaMode::Blended` or `GSAlphaMode::Additive` to use the Raster view's Forward reference or AVBOIT method. Additive stays transparent at unit alpha. The default `Stochastic` mode and `Discard` use the opaque queue. Discard rejects samples below `alphaCutoff` (default 0.5). `EndScene` gives transmission priority. Set `opaqueAlpha` on `UploadMaterialTexture` when the source texture is known to have fully opaque alpha. Rebuild the graph when the active queue mask or `HasRasterAdditive()` changes.

Use `--additive` for every pane or `--mixed-additive` for alternating Additive and Blended layers, starting with Additive. Both default to Forward. Add `--unlit` to see the layer colors without lighting. The reference capture uses negative alpha to identify additive fragments and compares against the sum of the two lighting buffers.

Use `--back-lighting=forward|indirect|unlit` to select shading behind the nearest eligible lit surface. The default `forward` keeps all layers fully lit. With `indirect` or `unlit`, the default front path captures only depth and shades the winner in forward. `indirect` skips the direct light loop while keeping sky, probes, Fresnel, emission, fog and refraction. `unlit` uses the material's unlit response, including base color, emission and transmission without Fresnel. Both modes work with `--front-full`. Use full-resolution shading without the capture diagnostics.

Use `--front-full` to reconstruct direct diffuse and specular lighting for the nearest lit layer. Use `--front-capture` to measure capture alone or `--front-match` to count matches without replacing lighting. Green is one match, black is empty, red is a missing or unexpected match and magenta is a duplicate. These modes require full-resolution shading. When enabled, rebuild on changes to `GetRasterFrontQueues()` as well. Run `--test-oit` separately for the automated checks and fragment-list reference.

Use `--alpha=1 --transmission=0.3` for transmission alone. Screen-space transmission reads the opaque lighting buffers before Blended alpha is composited. Offscreen and foreground refraction taps fall back to the original pixel. When a volume is present, each layer evaluates fog at its own depth.

Transmissive surfaces receive direct light without shadow rays by default. Use `--ray-shadows --transmission-shadows` to enable shadow reception in both forward and reconstructed front lighting. Blended surfaces still follow `--ray-shadows` alone. Shadow casting is independent of this setting.

```powershell
.\ExampleRenderer_OIT.exe --single --transparency=forward --fog --capture=glass.png
.\ExampleRenderer_OIT.exe --single --transparency=avboit --scene=ribbons --order=shuffle --capture=ribbons.png
.\ExampleRenderer_OIT.exe --transparency=avboit --scene=shells --front-full --ray-shadows --frames=32 --capture=front.png
.\ExampleRenderer_OIT.exe --transparency=avboit --scene=shells --back-lighting=indirect --ray-shadows --frames=32 --capture=indirect.png
.\ExampleRenderer_OIT.exe --transparency=forward --scene=panes --back-lighting=unlit --transmission=0.4 --single --capture=unlit.png
.\ExampleRenderer_OIT.exe --single --transparency=avboit --scene=shells --front-match --capture=matches.png
.\ExampleRenderer_OIT.exe --test-oit --transparency=forward --scene=ribbons
.\ExampleRenderer_OIT.exe --test-oit --transparency=forward --alpha=1 --transmission=0.3
.\ExampleRenderer_OIT.exe --test-oit --transparency=avboit --scene=ribbons --order=reverse
.\ExampleRenderer_OIT.exe --test-oit --transparency=avboit --scene=shells --fixed
.\ExampleRenderer_OIT.exe --test-oit --transparency=avboit --layers=1 --fog --ray-shadows
.\ExampleRenderer_OIT.exe --test-oit --transparency=forward --layers=1 --alpha=1 --additive --unlit
.\ExampleRenderer_OIT.exe --test-oit --transparency=avboit --layers=3 --alpha=0.5 --mixed-additive --unlit --fixed --oit-slices=1
```

- `--oit-tile=8 --oit-slices=128 --oit-range=128` control the independent transparency grid. Its default depth mapping compacts a 512-bin occupancy mask built from mesh bounds. `--fixed` disables compaction. Surfaces past the range share the last slice. `--oit-view=1..4` shows original versus compacted depth, estimated visibility, saturated cells and the minimum-weight guard.
- `--fog` adds two uniform fog banks. `--ray-shadows` requests inline shadows on supported hardware. Compare shuffled draws with shadows and TAA disabled to isolate order variance.
- `--test-oit` checks material routing, debug filtering, picking, APV lighting and shadow visibility. On devices with inline ray tracing, it also checks all three face culling modes in both path tracers. It then reads back the selected scene's transparent fragments and background, sorts by pixel, depth, layer ID and triangle, and reports scene-linear RGB RMSE against FP64 source-over and the largest absolute transmittance error. The default is a 321 × 181 single frame, Forward and no file output. The 2,097,152-fragment limit fails the test on overflow. Use `--width`, `--height` and `--capture` to override these choices. Forward is an accurate reference for separated panes. Intersections and nested shells require the per-pixel check.

## Froxel fog

[Volume](Renderer/Volume.cpp) opens a [Cornell box](Renderer/VolumeCornell.cpp) with two smoke plumes, black sky and a stationary camera. With inline ray tracing it starts in RealtimePT with sampled direct lighting and a phase-sampled gather. Select Raster to bake an adaptive probe volume (APV) and light the fog and opaque surfaces from the same field. ProgressivePT runs the independent path tracer.

| Key | Preset | What to look for |
|---|---|---|
| 1 | `--preset=mixed` | A ceiling emitter and a spotlight. Add `--lamps=7` to compare exhaustive and sampled direct light. |
| 2 | `--preset=bounce` | Two spots aim along the side walls. Both plumes are outside their cones. Look for red smoke on the left and green on the right. |
| 3 | `--preset=emitter` | Only the ceiling mesh emits. The gather or baked field is the only source of light in the smoke. |
| 4 | `--preset=glow` | The smoke itself emits. Use ProgressivePT to see the light transported back onto the room. |

Use **M** for the legacy march (`--march`), **I** for indirect light at the selected slice, **V** to cycle grid views, **P** to toggle Raster fog's probe contribution while keeping surface lighting, **Space** to play the clip, **R** to reset the camera and **H** to hide or restore controls. In Raster, **Panes** cycles through forward blending, AVBOIT, stochastic coverage and off. Forward and AVBOIT use the fog prefix at each pane's depth. Switching to march selects stochastic coverage. The AVBOIT controls toggle adaptive depth and cycle diagnostics. Raster accumulates pane coverage and shadows with TAA in the composite view.

```powershell
.\ExampleRenderer_Volume.exe --mode=raster --preset=bounce --apv-save=bounce.fapv --capture=with-fog-apv.png
.\ExampleRenderer_Volume.exe --mode=raster --preset=bounce --apv-load=bounce.fapv --no-fog-apv --capture=surfaces-only.png
.\ExampleRenderer_Volume.exe --transparency=avboit --oit-view=0 --capture=panes.png
.\ExampleRenderer_Volume.exe --mode=realtime --fog-lighting=3 --grid-view=12 --metrics --samples=64 --capture=cache.png
.\ExampleRenderer_Volume.exe --mode=progressive --preset=glow --spp=8 --samples=512 --capture=reference.png
.\ExampleRenderer_Volume.exe --test-cornell
.\ExampleRenderer_Volume.exe --test-froxel --slices=37 --tile=8 --fog-start=2.75
.\ExampleRenderer_Volume.exe --test-froxel-history --mode=raster --no-ray-shadows
.\ExampleRenderer_Volume.exe --test-froxel-history --mode=realtime --fog-lighting=1
.\ExampleRenderer_Volume.exe --test-froxel-thin --mode=raster
.\ExampleRenderer_Volume.exe --test-froxel-thin --mode=realtime --fog-lighting=1
.\ExampleRenderer_Volume.exe --test-froxel-depth --mode=raster --no-ray-shadows
.\ExampleRenderer_Volume.exe --test-froxel-depth --mode=realtime --fog-lighting=3
.\ExampleRenderer_Volume.exe --scene=plumes --mode=realtime --froxel --profile --width=1920 --height=1080 --samples=64 --capture=timing.png
```

### Cornell Raster lighting

The Cornell example keeps SSR, SSGI, GTAO and RELAX off in Raster so the probe field supplies the indirect diffuse lighting. Direct shadows use full-resolution ray queries with tiled light evaluation. Use `--no-ray-shadows` to disable live ray shadows independently. To isolate the field, run `--mode=raster --preset=emitter` for mesh lighting alone or `--mode=raster --preset=bounce` and press **P** to compare the two plumes.

| Bake quality | Base grid | Adaptive levels | Paths per probe | Bounces |
|---|---:|---:|---:|---:|
| `--apv-quality=high` (default) | 19³ | 2 | 32,768 | 6 |
| `--apv-quality=fast` | 10³ | 1 | 4,096 | 4 |

Use `--apv-samples=N` to override the path count. Raster bakes the static room once per lighting preset and blocker state in the current run. Smoke animation, camera motion and panes reuse the field. Glow and `--no-lights` skip the bake. Use `--no-apv` to disable all probes. A fresh bake needs inline ray tracing. A matching `--apv-load` file takes precedence over bake settings, including on devices without inline ray tracing. Preset, blocker and mixed light count must match. The HUD shows the active field's probe count and path count.

### Froxel controls and tests

- **Transport**. The preview integrates single scattering. For Raster, the fog shader uses the first three SH bands of the phase function with the baked field and uses sky ambient outside it. Analytic lights are evaluated separately. The field omits smoke and panes. The march uses direct light and sky. `--test-cornell` checks that the bounce preset has zero direct light in the plumes, the expected left/right colors, and zero source when only fog's APV is switched off.
- **Grid**. Cornell uses `--tile=6 --slices=144 --range=16` for nominal pixel width, slice count and axial range in metres. `--scene=plumes` keeps the original outdoor demo and its 16/64/48 grid defaults. Select `--froxel` to enable its grid. Custom density files, `--uniform` and `--slab` default to that scene. Raise `--fog-start` from zero to clip near fog without changing the far distance. Lower `--depth-scale=32` to concentrate more slices near the start. `--slab` substitutes two homogeneous emitting slabs. `--test-froxel` checks perspective and orthographic sweeps against explicit cubic or linear weights.
- **Memory**. `--fog-budget=384` limits fog textures per view in MiB, including device padding and history. Tile width increases only as needed to meet this budget and the device's 3D image limit. With history on, Raster and RealtimePT modes 0–1 use three full-size RGBA16F fields. Modes 2–3 use six for separate direct and gather histories. Without history all use two.
- **Occlusion**. Raster reuses the final farthest-depth Hi-Z. RealtimePT and Raster with `--no-occlusion` reduce full-resolution depth directly. `--no-fog-cull` keeps the complete volume. `--test-froxel-depth` checks the remaining cells against every pixel's resolve footprint through a narrow slit, including sky, camera motion and orthographic projection.
- **Reconstruction**. Raster and RealtimePT jitter lighting inside occupied cells, reproject the stable cell centers and accumulate before Z integration. `--fog-history-weight=0.9` caps reuse. `--fog-miss-samples=2` sets total lighting samples on a miss (1–4). `--no-fog-temporal` disables jitter and history. `--linear-fog` replaces the four-tap cubic XY resolve with one trilinear sample. `--test-froxel-history` checks camera jitter, motion, cuts, sun rotation and projection changes.
- **Raster fog lights**. `--raster-fog-lights=0` evaluates all lights. Mode 1 (default) evaluates all directional lights and samples one local light using the Light BVH at the scattering point. Without fog history it evaluates all lights. Mode 2 keeps only the main light (the first directional in this example). These modes preserve ambient lighting, APV and emission. Use `--uniform-lights` to switch the renderer's spatial proposal to uniform sampling.
- **Lighting**. `--fog-lighting=0` shades all analytic lights. RealtimePT mode 1 samples one directional and one finite light plus ambient sky. Mode 2 replaces ambient with a phase-sampled ray to the environment or a surface, using SHaRC and a diffuse direct-light fallback. Mode 3 interleaves rays across four groups and immediately refreshes invalid history. `--no-sharc` and `--no-denoise` disable the respective systems. `--lamps=N` adds N finite lights with fixed total power.
- **Views**. `--grid-view=0` composites fog. Views 1–9 show XY source, XZ extinction, occupancy, optical depth, cumulative transmittance, accumulated scattering, slice index, slice thickness and invalid values. Use `--slice` to choose Z. Views 10 and 11 isolate direct and indirect plus sky. View 12 shows gather outcome (red fallback, green cache hit, blue sky). View 13 shows rejected history in red and reuse in green (sample count for gather, weight otherwise).
- **Transparency**. `--transparency=none|forward|avboit|stochastic` selects panes. AVBOIT has a separate grid with `--oit-tile=8 --oit-slices=128`, optional `--fixed` and `--oit-view=0..4` for composite, depth remap, visibility, saturation or weight floor.
- **Measurements**. `--uniform` places the camera inside a constant-density box outdoors or fills the room with `--scene=cornell`. Use `--density=0` for vacuum or `--density=20` for early termination. The uniform default is 0.05. `--metrics` reads both fields, reports the occupied cells' RGB sum and checks finite values and nonincreasing transmittance. View 12 also counts gather outcomes. `--profile` sums fog pass GPU timestamps after eight warm-up frames. Measure these separately. Use `--width` and `--height` for offscreen dimensions.

## Scene statistics and path tracing

After `GPUScene::EndScene`, `QuerySceneGeometryStats` and `QuerySceneMaterialStats` copy cached CPU counts. Both return `InProgress` before the first publication and after reset. An empty published scene returns `Ready`. Geometry counts distinguish shared resources from placements. Primitive totals use the original mesh detail level and count each placement. Shader block and feature counts exclude unused material slots.

Progressive PT can omit subsurface scattering. Both path tracers can omit curve handling. If a graph survives edits, check `out.ptScene.RequiresRebuild(gpu, out.kind)` after publishing the new scene and rebuild before submitting an incompatible trace. Removing a feature can wait for the next graph build. Run `ExampleRenderer_OIT --test-oit` to exercise the counts and transitions.

## glTF viewer

Run [ExampleRenderer_Gltf](Renderer/Gltf.cpp) without arguments on desktop to choose a `.gltf` or `.glb` file. Cancelling closes the example. Pass a model path to open it directly. Android still opens the bundled Course scene by default.

The **Renderer** panel lets you switch between Rasterizer, Realtime PT and Progressive PT. Rasterization requires mesh shaders. Path tracing and ray-traced shadows require hardware ray queries. Use **Output** to inspect normals, base color or texture LOD. Rasterizer also offers meshlets and overdraw, and the path tracers can isolate diffuse or specular lighting.

Drag to orbit, right-drag to pan, scroll to zoom and use **WASD** to move. Press **R** to reset the camera and **H** to toggle the panel. Progressive PT restarts accumulation when the camera or render settings change.

## Adaptive probe volumes for glTF

The desktop [glTF viewer](Renderer/Gltf.cpp) can bake a static glTF or GLB without a lightmap UV set. Baking runs without a window and requires Vulkan inline ray tracing. Use rigid triangles, glTF lights, emissive materials and a constant sky. HDR environments, curves and skinned meshes are unsupported.

```powershell
.\ExampleRenderer_Gltf.exe scene.glb --bake-apv=scene.fapv
.\ExampleRenderer_Gltf.exe scene.glb --load-apv=scene.fapv
```

The second command checks that the field matches the imported scene, then opens the orbit viewer with the scene's lights and baked diffuse GI instead of screen-space GI. Add `--frames=0` for a CPU-only check. Rebuild the field after changing geometry, transforms, materials, textures or lighting.

- The grid covers the world bounds plus 1% of the diagonal on each side (at least 1 cm). By default the longest side spans 12 base cells. Use `--spacing=2` to limit base spacing to two metres instead.
- `--levels=0|1|2` sets the subdivision depth (default 1). Each cell refines independently within this depth. The APV `--budget` option has been removed.
- Defaults are `--samples=4096 --bounces=4` with sky transfer and a diffuse surface cache. Use `--no-prt` for static SH or `--no-surface-cache` to skip cache training.

Run `python Examples/Renderer/TestGltfAPV.py out/build/x64-Release/bin/ExampleRenderer_Gltf.exe` from the repository root. Append `--viewer` to exercise the raster preview too.

## Static SH lightmaps

Build [ExampleRenderer_Gltf](Renderer/Gltf.cpp) for desktop. The headless baker needs Vulkan inline ray tracing. Use a static glTF or GLB with material UVs in `TEXCOORD_0`. When no instance has `TEXCOORD_1`, Foundation unwraps each distinct mesh with xatlas and packs one rectangle per instance. The examples below run from the executable directory.

```powershell
.\ExampleRenderer_Gltf.exe scene.glb --bake-lightmap=scene.flm --size=1024 --samples=1024 --bounces=3 --export=preview
.\ExampleRenderer_Gltf.exe scene.glb --load-lightmap=scene.flm --export=delivery --output-size=2048 --exposure=1
```

The second command runs on the CPU. It verifies the scene against the saved field, then resolves the materials at the requested resolution. Omit `--export` to check the field alone. Use separate export folders for different bakes. Files with matching output names are replaced.

- Defaults are 512², 256 samples per covered texel and three diffuse bounces. The bake uses glTF lights, emissive triangles and a constant environment. The default sky is linear RGB (0.32, 0.38, 0.45). Use `EXT_foundation_environment` to change it. HDRI, curves and skinned meshes are unsupported.
- Add `--surface-cache` to share diffuse continuations across the atlas. `--training-samples=64` controls the initial paths per texel, `--target-cache-rse=0.05` enables per-cell refinement (zero disables refinement) and `--cache-cell-size=0` fits the grid to the receiver bounds. Zero bounces skip training.
- For adaptive gathering, try `--samples=16384 --min-samples=256 --target-gather-rse=0.02` with or without the cache. The absolute error floor defaults to `--absolute-gather-error=0.00005`. The saved sample count is the cap. For the original fixed reference, pass `--no-guided-gather` and omit `--surface-cache` and `--target-gather-rse`.
- Guided gathering and feedback are enabled by default, independently of adaptive gathering and the surface cache. The first 64 samples count toward the budget and guide subsequent rays. Pass `--no-guided-gather` to turn off both features.
- The guide updates after 256, 1024 and 4096 samples when another gather block remains. The default CLI budget of 256 samples ends before the first update. Try `--samples=4096` to use feedback, or add `--no-guide-feedback` to freeze the guide after the pilot.
- All triangle instances contribute to lighting. If any instance has UV1, the default keeps the authored layout and treats meshes without UV1 as contributors only. Supply unique charts inside [0,1] with room for two texels of dilation on each side. Overlap checks use texel centers.
- Use `--unwrap` to generate UV1 for every rigid receiver, including those with authored UVs. The cook optimizes FP32 LOD0, splits chart seams and adds an optional UNORM16×2 vertex stream. The baker packs unrotated rectangles into one square atlas (8 to 4096 pixels per side). It accounts for world-space surface area and reserves two texels around each rectangle. Very small rectangles can have less padding between internal charts. Use a larger `--size` if needed. Use `--grid` to tile existing UV1 layouts. The two options are mutually exclusive and apply only during baking.
- Lightmap assets use FLM v4. Generated layouts store per-instance scale and offset and fingerprint the cooked mesh. The CPU-only loader repeats the local cook from the original glTF and checks the fingerprint. Changes to the cook that alter UVs or topology require a rebake.
- `Irradiance.exr` contains linear RGB irradiance divided by π. `Direction.exr` is the companion **linear data** texture with a Unity-style directional fit in glTF world axes. Use [the decoding formula](../Source/Renderer/Rasterizer/LIGHTMAP_PLAN.md#unity-directional-export) and match the consuming normal basis.
- For generated UV1, `Receivers.glb` contains world-space static geometry with normals, material UV0 and final atlas UV1. Sample the EXRs with `TEXCOORD_1` directly. The mesh contains no material textures. `manifest.json` gives the original material and index range for each instance. Authored layouts keep scale and offset in the manifest.
- Full static bakes also export scene-linear `Unlit.exr`, a tone-mapped sRGB `Unlit.png` and a standalone `Unlit.glb` containing the flattened receivers. Use a viewer that supports `KHR_materials_unlit`. The opaque preview shows diffuse lighting and emission. Metallic surfaces may appear dark. `--exposure` sets the PNG and GLB exposure in stops. `--output-size` changes only the Unlit resolution. Both atlas dimensions are limited to 4096.
- Use `--indirect-only` when evaluating direct lighting at runtime. This omits the Unlit files. Avoid adding baked contributions again via probes or realtime lighting.

Run the GPU integration test from the repository root with `python Examples/Renderer/TestLightmap.py out/build/x64-Release/bin/ExampleRenderer_Gltf.exe`.

## Direct lighting reconstruction

Run `ExampleRenderer_Probes --test-direct` for a headless Vulkan check on a GPU with inline ray tracing. It checks 1/2/4 spp and tiled lighting, history reset, moving colored lights, the DIRECT debug channels and composition with screen-space GI. At 25%, 50% and 100% shadow resolution it compares the fused DIRECT pass to separate upsampling and composition on an odd-sized framebuffer. A pair of coincident red and blue lights tests stratification and the eight-frame error of STBN and PCG. A 16-light fixture reports mean pre-tonemap RGB, temporal variance and variance of eight-frame averages across sampling and filter modes. RELAX participates when built with NRD. See [DIRECT diagnostics](../Source/Renderer/RASTERIZER_LIGHTING_PLAN.md#direct-diagnostics) for the Editor controls.

## Baked diffuse probes

Build `ExampleRenderer_Probes` and launch it without arguments to explore the [rotunda](Renderer/Probes/Rotunda.cpp). Its stepped base, open colonnade and hollow roof surround a moving receiver. The default rotunda bake uses a 13 × 10 × 13 grid, two refinement levels and 1,024 gather paths per probe. The sun starts at −30°. For scripted runs, specify `--scene=rotunda` on both bake and load. Commands with arguments default to [the original rooms](Renderer/Probes/Rooms.cpp) for compatibility.

### Inspecting brick placement

Press **B** to toggle [brick outlines](Renderer/Probes/Bricks.cpp) over any raster view, even with the ImGui panel hidden. Under **Placement**, use the colored **Base**, **L1** and **L2** checkboxes to isolate levels. Here L1 and L2 indicate spatial refinement levels. Each full outline encloses 4 × 4 × 4 probes. The rotunda uses gold for the 3.6 m base tiles, blue for 1.2 m bricks and green for 0.4 m bricks. The wires follow the grid before probe relocation. They stop at solid surfaces. Drag **Z cut** toward zero to remove the front layers along the grid's positive Z axis without changing the bake.

From the executable directory, capture the same field with different overlays. Headless captures omit the controls and default to a clean image. Use `--bricks` or `--bricks=all` for all levels, `--bricks=base|l1|l2` for one, or `--bricks=off` for none. A `--brick-cut` between 0 and 1 enables the overlay unless explicitly disabled.

```powershell
.\ExampleRenderer_Probes.exe --scene=rotunda --bricks --width=1600 --save=rotunda.fapv --capture=bricks.png
.\ExampleRenderer_Probes.exe --scene=rotunda --load=rotunda.fapv --brick-cut=0.5 --width=1600 --capture=cut.png
.\ExampleRenderer_Probes.exe --scene=rotunda --load=rotunda.fapv --bricks=l2 --width=1600 --capture=detail.png
```

The header counts only refined bricks. **Base** counts the coarse atlas tiles, including partial tiles clipped to the field. Use `--levels=1` or `--levels=2` when baking to compare placement. The **Surface LOD** view (`--debug=1`) still shows the surface lookup, even when the outlines are off. See [the placement notes](../Source/Renderer/Rasterizer/APV_PLAN.md#lessons-from-unitys-enemies) for the comparison with Unity.

### Two-room comparison

Start in [Probes.cpp](Renderer/Probes.cpp) for baking, loading and saving. The [preview and panel](Renderer/Probes/Preview.cpp) share [ImGui setup and input handling](Renderer/ExampleImGui.hpp) with the glTF viewer. The [regression checks and profiling](Renderer/Probes/Checks.cpp) live separately. Use `--scene=rooms` to open the two rooms interactively, or run these commands to compare a fresh bake with a separate load.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png
```

The moving sphere receives the baked lighting and is excluded from the bake. The rooms use a 16 × 7 × 10 base grid, one adaptive level and 4,096 paths per probe. **Precompute Radiance Transfer (PRT)** is on by default. It stores sky visibility for specular occlusion and allows sky relighting. Use `--no-prt` for a smaller static diffuse bake. Baking requires inline ray queries.

The preview defaults to the Editor’s **Basic** lighting preset. **Lit** keeps unshadowed direct lights and environment reflections. **Bake Only** isolates the baked diffuse contribution with material color. Use `--rt` to enable ray-traced shadows, screen-space reflections and NRD RELAX where available. `--no-rt` takes precedence. Both modes use probes alone for indirect diffuse lighting, so SSGI stays off. The `--exact` visibility diagnostic works independently.

The ImGui panel shows FPS, field size, bake or load time and placement statistics. Select a diagnostic in **View** or toggle **Exact visibility (RT)** to compare baked visibility with live ray queries when available. Drag **Sphere X** to position and pause the receiver. Press **Space** to resume or pause motion, **R** to reset the camera and **H** to hide or restore the panel. Relightable fields expose sky intensity and, with a baked arc and `--sun`, sun angle. Captures omit the panel.

**Shared face visibility** defaults to on for fields with corrections. It blends disputed corners and recovers missed probes where the receiver matches a baked surface. Existing FAPV v15 files remain readable. Rebake to include surface masks. Toggle it in the panel or use `--no-shared-faces` to compare the original octants. **Noise** moves the opaque Lit APV lookup within a tangent disk. Rotunda and Rooms both default to a 4 cm radius (`--noise=0.04`). Set `--noise=0` to isolate the shared-face correction. Exact RT and diagnostic views skip noise.

The interactive Rotunda starts with **TAA** enabled. Use `--no-taa` for a fixed noise pattern. Rooms and headless captures require `--taa` to accumulate samples. TAA combines the glTF viewer's subpixel camera jitter with a new APV noise sample each frame. For a static comparison, pause the sphere or capture with `--taa --frames=8`. Camera and lighting edits reset the history. The resolve uses same-pixel history and neighborhood clamping, so an animated sphere can still trail. Diagnostic views bypass TAA. **GTAO** (`--gtao`) is independent and defaults to off.

### Comparing quality and cost

- For PRT, compare **Gather guide** modes with `--guide=uniform`, `--guide=transport`, `--guide=relit` or `--guide=receiver` (default). Transport learns from transfer coefficients. Relit estimates their contribution under two sky gradients and the baked sun positions using the scene's light scales. Receiver also traces 64 geometry rays per valid probe to estimate which directions matter to nearby surfaces. It falls back to Relit without surface support. Moving objects can favor different directions.
- The three experimental guides reuse the first 64 uniform lighting paths and update during gathering. They work independently of adaptive stopping and the diffuse surface cache. For example, compare `--sun=0 --visibility-only --samples=4096 --training-samples=2048 --guide=receiver` with the same command using `--guide=relit`. See the [PRT experiments](../Source/Renderer/Rasterizer/PATH_GUIDED_BAKE_PLAN.md#b-path-guiding-for-relightable-probes).
- Use `--uniform` for the original grid or `--visibility-only` for the same grid with classification and relocation. For static bakes (`--no-prt`), `--fixed` disables early convergence. To enable adaptive gathering for PRT or static lighting, use `--target-gather-rse=0.01 --samples=4096 --max-gather-samples=65536`. The gather continues from the minimum until each probe reaches 1% estimated RSE or its path limit.
- **Light sampler** defaults to **Light BVH** for probe baking, independently of the camera. Use **Uniform (reference)** or `--uniform-lights` to compare light selection. The separate `--uniform` option controls probe placement.
- The **Diffuse surface cache** is on by default for static and PRT bakes with at least one bounce. Each valid probe contributes extra paths to a shared cache before gathering. In path-budget mode, 4,096 gather paths give an automatic budget of 2,048 training paths. Set **Training paths (0 = auto)** in the Editor or pass `--training-samples=8192` to vary training independently of `--samples`. Zero restores half the gather budget, rounded up. Reuse can soften nearby lighting changes. For reference bakes, pass `--no-surface-cache` or uncheck it in the Editor. Sky and sun relighting still work after saving and loading.
- **Adaptive training** defaults to per-probe RSE with 1,024 initial paths per valid probe. For a fixed training budget with adaptive allocation, use `--adaptive-training --training-samples=2048 --initial-training-samples=1024 --target-cache-rse=0.1 --max-cell-samples=16384`. The baker shares the remaining budget across noisy surface cells. The Editor shows the mean cache relative standard error (RSE) at checkpoints. It weights measured cells by initial hit count. This estimate excludes spatial bias and cells without measurable energy.
- To train until the mean reaches a target, select **Adaptive training → Convergence criterion → Mean cache RSE** or use `--stop-at-rse --target-cache-rse=0.1` for 10%. This ignores the training path budget. The cell limit still applies, so the bake can finish above target. Gathering keeps its own path count. The Editor shows the stop reason under **Current bake**.
- **Per-probe RSE** uses a 64-ray pilot per valid probe to estimate the cache contribution to each probe's diffuse transfer. New volumes use this criterion with a 10% RSE target and an **Absolute training tolerance** of `5e-5` in diffuse transfer units. A probe can satisfy either target. Lower the absolute tolerance to refine dark probes more, or enter zero for relative-only stopping. Hover the bake progress bar to see converged, partially converged and unconverged groups of mapped probes. Set **Required convergence** to 99% to use the 99th percentile or 100% to require every mapped probe. For the example use `--per-probe-rse --required-convergence=99 --target-cache-rse=0.1 --absolute-training-tolerance=5e-5`. The live path count includes lighting pilots, refinement and gathering. Set **Cell sample limit** or `--max-cell-samples` to a positive count to cap refinement. Zero, the default, allows unlimited refinement per cell. Use `--fixed-training` for the fixed paths-per-probe baseline. Geometry and shadow rays are excluded.
- Use `--seed=7` to repeat the bake with different samples. Use `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room.
- Use `--debug=1` for the **Surface LOD** view (blue for coarse cells, orange for L1 and green for L2), `2` for validity, `3` for the weight sum, `4` for irradiance, `5` for **Bake Only** with diffuse material color and `6` for **Specular Sky Visibility**. Use `--no-specular-occlusion` to compare Lit captures of a relightable field. `--exact` traces from the biased receiver to final probe positions saved at bake time. All live mesh triangles in the current TLAS block these rays, including moving receivers.
- Run `--profile` for GPU timings over 40 frames after eight warm-up frames. It reports median and p95 for the graph span and material resolve, plus the median for Lighting or the selected probe debug pass. A relightable field also reports CPU scene commit time with a changing sky. Run `--test` for offscreen codec, GPUScene, brick layout, virtual offset, visibility, sky and sun checks. The visibility tests cover early and late winners, masked coverage, reactive bits, mip selection and lightmap UVs.
- Run `--reference --capture=pt.png --samples=512` for a Progressive PT comparison. Here the sample count is per pixel.

### Testing shared-face visibility

Build `ExampleRenderer_ProbeStressTest` for the seven opaque test scenes. It needs inline ray tracing. The default three panels show baked octants, pointwise RT and their error. Add `--shared-faces` for five columns comparing the production renderer with its shared-face filter off and on. The three-column baseline always uses uncorrected octants.

```powershell
.\ExampleRenderer_ProbeStressTest.exe --shared-faces --case=oblique --shift=0.01
.\ExampleRenderer_ProbeStressTest.exe --shared-faces --test --capture=faces.png
```

Read the five columns from left to right as **octants**, **shared faces**, **pointwise RT**, **octant error** and **shared-face error**. Orange shows excess exterior red and cyan shows missing interior blue. Both comparisons reuse the same baked lighting. In the window, **F** toggles the correction without rebaking, **C** returns to comparison and **Space** switches between the selected octant method and RT. Use **1–7** for window, beam, corner, blinds, oblique, relief and solid respectively.

`--test --shared-faces` round-trips the baked field through the FAPV codec before rendering. It prints linear FP16 error before tonemapping for each case. `--case=beam` selects one row. `--shift=-0.07` translates the grid along all three axes in metres. See the [Classroom2 and gallery measurements](../Source/Renderer/Rasterizer/APV_PLAN.md#shared-face-visibility).

### Changing the sky and sun

```powershell
.\ExampleRenderer_Probes.exe --sun=0 --save=day.fapv --capture=noon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --capture=afternoon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --freeze --save=fixed.fapv --capture=fixed.png
```

`--sky` scales environment intensity. The example sun moves along a fixed arc from −60° to +60° with responses every 30°. Keep `--sun` present on load for a sun bake. For an off-arc sun, direct light and shadows keep the authored direction. Bounced sunlight uses the nearest point on the arc, clamped at its endpoints. A sun perpendicular to the arc plane uses the middle response. Freezing stores this same approximation. Sky-only relighting works without a directional light.

### Editor

Choose **Hierarchy → Add → Probe Volume** to place a box at the view pivot or under the selected parent. To attach one to an existing object, use **Object → Components → Add Component → Probe Volume**. Filter the hierarchy with `t:probe`, or click a box edge in the viewport. Press **F** to frame the selection.

Use **Move (G)**, **Rotate (R)** and **Scale (Q)** to place the box. Each box follows its owner and parents. The scene has one world-aligned grid. The Editor combines all visible boxes at bake time.

The reader and writer support FAPV v15. Rebake older fields and recook scenes that embed them for FSCN v46.

Adaptive bakes store eight visibility masks per cell. Each mask records which corner probes the center of that octant can see. If the octant center is behind the surface, the lookup steps toward the front using the surface normal. Within the selected cell, diffuse lighting and sky occlusion share smoothly blended corner weights from centers on the receiver side. **Validity** shows probe classification. **Weights** shows the surviving interpolation weight. **Exact visibility (RT)** bypasses baked occlusion and tests valid probes at their final gather positions against the live scene. Thin or moving blockers and transitions between cells can still give different results.

Pause playback and open **Render → Diffuse probes…**. Fit or edit the bounds, choose the base spacing and select **Bake scene**. The current field remains active during a replacement bake. **Current bake** identifies the loaded field. Under **Next bake**, **Precompute Radiance Transfer (PRT)** defaults to on. Changing it takes effect when you bake again. For a moving sun, set a nonzero half arc and use one directional light. **Freeze** stores the currently resolved diffuse lighting and removes the transfer data, including specular sky visibility.

Set **Base spacing** for the scene. The grid snaps outward to multiples of this spacing along each world axis. Each cell intersecting a box participates in the bake. Each unique corner of the covered cells contributes one base probe. Empty distance adds no probe data. Every occupied tile of up to 3 × 3 × 3 cells uses a 4 × 4 × 4 atlas tile. Surfaces in uncovered cells use environment lighting.

For local detail, keep a broad scene box, choose **Add volume** and fit the new box around the surfaces of interest. Set **Minimum detail** to require subdivisions and **Maximum detail** to allow further adaptive placement. At the default 2 m base spacing, 3× gives about 67 cm and 9× about 22 cm. In overlaps the baker takes the finer of each limit. Neighboring bricks share probes. Enable **Occupancy** in **Viewport gizmos** to view base tile occupancy or the 3× and 9× bricks as translucent blocks. See [the authoring example](../Editor/Manual/Nodes.md#inspect-baked-diffuse-lighting).

The viewport toolbar's **Bake** button updates the whole scene and fits the scene on first use. Click the progress button to cancel, or the gear to open the settings. The camera button renders a still.

Use the four buttons beside the shading modes, **View → Diffuse probe gizmos**, or the **Viewport gizmos** section of the bake panel to toggle each overlay. Drag a mint face handle in perspective or orthographic view to resize the next bake. Press **Escape** to cancel a drag. The current field stays in place until you bake again.

**Probe spheres** show the scene’s resolved diffuse SH, including runtime relighting. Red marks invalid probes, with dim red visible through geometry. Gold rims and lines mark relocated samples during the bake session. Reloaded fields show the original lattice positions and saved validity. **Brick grid** draws the base lattice in blue, 3× subdivisions in orange and 9× subdivisions in green. Adjust the draw distance and sphere radius in the bake panel to inspect dense areas.

For a **PRT** bake, open **APV** at the bottom right and toggle **Specular sky occlusion** in **Lit**. It is on by default for each viewport. **Specular Sky Visibility** shows the mask independently of the toggle. Black blocks the environment reflection. White leaves it unchanged, including outside coverage and in static or frozen volumes. The mask follows the reflection direction and material roughness. It cannot supply a reflection of the surface blocking the sky.

In **Lit**, enable **Screen-space indirect lighting** and adjust **Screen diffuse GI → Strength**. Visible hits replace a share of the local diffuse lighting based on strength and hit confidence. Misses retain the probe estimate inside the volume and the environment outside it. Set strength to zero to keep the baked look with live shadows and reflections.

In a raster viewport with a loaded field, use **APV** at the bottom right to select **Bake Only** (diffuse material color × probe lighting), **Irradiance** (before material color), or the brick, validity and weight views. **Lit** restores ordinary shading. Both lighting diagnostics include resolved sky and sun transfer and omit realtime AO, direct lights, reflections, emission and fallback sky.

For a field with a baked sun arc, enable light gizmos and select the directional light or turn on an APV overlay. Gold marks the five baked directions. The mint ring shows the direction used for bounced sunlight. An amber pointer shows the actual light direction when the two differ. Drag the ring along the arc to aim the light and its bounce together. Escape cancels the drag and Undo restores the previous direction.

Saving a document records all authored volumes, including unbaked ones. The Editor caches each scene's APV and lightmap results under `Library/Baked/`. After a fresh checkout, rebake the lighting before cooking if the runtime needs it. **Save…** and **Load…** also work with standalone fields. Cooking embeds the available lighting in the `.fscn`.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
