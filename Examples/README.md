Examples
---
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
- Generated layouts use FLM3. The file holds per-instance scale and offset and fingerprints the cooked mesh. The CPU-only loader repeats the local cook from the original glTF and checks the fingerprint. Changes to the cook that alter UVs or topology require a rebake. Existing FLM1 and FLM2 files remain readable.
- `Irradiance.exr` contains linear RGB irradiance divided by π. `Direction.exr` is the companion **linear data** texture with a Unity-style directional fit in glTF world axes. Use [the decoding formula](../Source/Renderer/Rasterizer/LIGHTMAP_PLAN.md#unity-directional-export) and match the consuming normal basis.
- For generated UV1, `Receivers.glb` contains world-space static geometry with normals, material UV0 and final atlas UV1. Sample the EXRs with `TEXCOORD_1` directly. The mesh contains no material textures. `manifest.json` gives the original material and index range for each instance. Authored layouts keep scale and offset in the manifest. Legacy FLM2 exports retain their original `LightmapUV.bin` sidecar.
- Full static bakes also export scene-linear `Unlit.exr`, a tone-mapped sRGB `Unlit.png` and a standalone `Unlit.glb` containing the flattened receivers. Use a viewer that supports `KHR_materials_unlit`. The opaque preview shows diffuse lighting and emission. Metallic surfaces may appear dark. `--exposure` sets the PNG and GLB exposure in stops. `--output-size` changes only the Unlit resolution. Both atlas dimensions are limited to 4096.
- Use `--indirect-only` when evaluating direct lighting at runtime. This omits the Unlit files. Avoid adding baked contributions again via probes or realtime lighting.

Run the GPU integration test from the repository root with `python Examples/Renderer/TestLightmap.py out/build/x64-Release/bin/ExampleRenderer_Gltf.exe`.

## Baked diffuse probes

Start in [Probes.cpp](Renderer/Probes.cpp) for the bake or load decision, optional save, and GPUScene upload and publication. The [preview and HUD](Renderer/Probes/Preview.cpp), [room geometry](Renderer/Probes/Rooms.cpp) and [regression checks and profiling](Renderer/Probes/Checks.cpp) live separately.

Build the `ExampleRenderer_Probes` target. From the executable directory, run these commands to bake the two rooms and load the saved lighting in a separate process.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png
```

Omit `--capture` to open the interactive view. The moving sphere receives the baked lighting and is excluded from the bake. The default bake uses a 16 × 7 × 10 base grid, one adaptive level and 4,096 paths per probe. **Precompute Radiance Transfer (PRT)** is on by default. It stores sky visibility for specular occlusion and allows sky relighting. Use `--no-prt` for a smaller static diffuse bake. Baking requires inline ray queries.

The preview defaults to the Editor’s **Basic** lighting preset. **Lit** keeps unshadowed direct lights and environment reflections. **Bake Only** isolates the baked diffuse contribution with material color. Use `--rt` to enable ray-traced shadows, screen-space reflections and NRD RELAX where available. `--no-rt` takes precedence. Both modes use probes alone for indirect diffuse lighting, so SSGI stays off. The `--exact` visibility diagnostic works independently.

The interactive HUD shows FPS, field size, bake or load time and placement statistics. Click a view name to change diagnostics or **Visibility** to compare baked visibility with live ray queries when available. Drag **Sphere X** to position and pause the receiver. Press **Space** to resume or pause motion and **H** to hide or restore the HUD. Relightable fields expose sky intensity and, with a baked arc and `--sun`, sun angle. Captures omit the HUD.

### Comparing quality and cost

- For PRT, compare **Gather guide** modes with `--guide=uniform`, `--guide=transport`, `--guide=relit` or `--guide=receiver` (default). Transport learns from transfer coefficients. Relit estimates their contribution under two sky gradients and the baked sun positions using the scene's light scales. Receiver also traces 64 geometry rays per valid probe to estimate which directions matter to nearby surfaces. It falls back to Relit without surface support. Moving objects can favor different directions.
- The three experimental guides reuse the first 64 uniform lighting paths and update during gathering. They work independently of adaptive stopping and the diffuse surface cache. For example, compare `--sun=0 --visibility-only --samples=4096 --training-samples=2048 --guide=receiver` with the same command using `--guide=relit`. See the [PRT experiments](../Source/Renderer/Rasterizer/PATH_GUIDED_BAKE_PLAN.md#b-path-guiding-for-relightable-probes).
- Use `--uniform` for the original grid or `--visibility-only` for the same grid with classification and relocation. Set `--budget=4480` to cap the total number of probes. For static bakes (`--no-prt`), `--fixed` disables early convergence. To enable adaptive gathering for PRT or static lighting, use `--target-gather-rse=0.01 --samples=4096 --max-gather-samples=65536`. The gather continues from the minimum until each probe reaches 1% estimated RSE or its path limit.
- **Light sampler** defaults to **Light BVH** for probe baking, independently of the camera. Use **Uniform (reference)** or `--uniform-lights` to compare light selection. The separate `--uniform` option controls probe placement.
- The **Diffuse surface cache** is on by default for static and PRT bakes with at least one bounce. Each valid probe contributes extra paths to a shared cache before gathering. In path-budget mode, 4,096 gather paths give an automatic budget of 2,048 training paths. Set **Training paths (0 = auto)** in the Editor or pass `--training-samples=8192` to vary training independently of `--samples`. Zero restores half the gather budget, rounded up. Reuse can soften nearby lighting changes. For reference bakes, pass `--no-surface-cache` or uncheck it in the Editor. Sky and sun relighting still work after saving and loading.
- **Adaptive training** defaults to per-probe RSE with 1,024 initial paths per valid probe. For a fixed training budget with adaptive allocation, use `--adaptive-training --training-samples=2048 --initial-training-samples=1024 --target-cache-rse=0.1 --max-cell-samples=16384`. The baker shares the remaining budget across noisy surface cells. The Editor shows the mean cache relative standard error (RSE) at checkpoints. It weights measured cells by initial hit count. This estimate excludes spatial bias and cells without measurable energy.
- To train until the mean reaches a target, select **Adaptive training → Convergence criterion → Mean cache RSE** or use `--stop-at-rse --target-cache-rse=0.1` for 10%. This ignores the training path budget. The cell limit still applies, so the bake can finish above target. Gathering keeps its own path count. The Editor shows the stop reason under **Current bake**.
- **Per-probe RSE** uses a 64-ray pilot per valid probe to estimate the cache contribution to each probe's diffuse transfer. New volumes use this criterion with a 10% RSE target and an **Absolute training tolerance** of `5e-5` in diffuse transfer units. A probe can satisfy either target. Lower the absolute tolerance to refine dark probes more, or enter zero for relative-only stopping. Hover the bake progress bar to see converged, partially converged and unconverged groups of mapped probes. Set **Required convergence** to 99% to use the 99th percentile or 100% to require every mapped probe. For the example use `--per-probe-rse --required-convergence=99 --target-cache-rse=0.1 --absolute-training-tolerance=5e-5`. The live path count includes lighting pilots, refinement and gathering. Set **Cell sample limit** or `--max-cell-samples` to a positive count to cap refinement. Zero, the default, allows unlimited refinement per cell. Use `--fixed-training` for the fixed paths-per-probe baseline. Geometry and shadow rays are excluded.
- Use `--seed=7` to repeat the bake with different samples. Use `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room.
- Use `--debug=1` to see coarse cells in blue and refined cells in orange, `2` for validity, `3` for the weight sum, `4` for irradiance, `5` for **Bake Only** with diffuse material color and `6` for **Specular Sky Visibility**. Use `--no-specular-occlusion` to compare Lit captures of a relightable field. `--exact` queries opaque mesh visibility from nominal probe positions in the current TLAS, including moving receivers.
- Run `--profile` for the median GPU time over 40 measured frames for the combined Lighting pass or the selected probe debug pass. A relightable field also reports CPU scene commit time with a changing sky. Run `--test` for offscreen codec, GPUScene, visibility, sky and sun checks.
- Run `--reference --capture=pt.png --samples=512` for a Progressive PT comparison. Here the sample count is per pixel.

### Changing the sky and sun

```powershell
.\ExampleRenderer_Probes.exe --sun=0 --save=day.fapv --capture=noon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --capture=afternoon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --freeze --save=fixed.fapv --capture=fixed.png
```

`--sky` scales environment intensity. The example sun moves along a fixed arc from −60° to +60° with responses every 30°. Keep `--sun` present on load for a sun bake. For an off-arc sun, direct light and shadows keep the authored direction. Bounced sunlight uses the nearest point on the arc, clamped at its endpoints. A sun perpendicular to the arc plane uses the middle response. Freezing stores this same approximation. Sky-only relighting works without a directional light.

### Editor

Choose **Hierarchy → Add → Probe Volume** to place a box at the view pivot or under the selected parent. To attach one to an existing object, use **Object → Components → Add Component → Probe Volume**. Filter the hierarchy with `t:probe`, or click a box edge in the viewport. Press **F** to frame the selection.

Use **Move (G)**, **Rotate (R)** and **Scale (Q)** to place the box. Its bounds and probe lattice follow the owner and its parents. The **Probe Volume** section also gives you a precise offset, size and spacing. Hiding the owner turns off its field. After changing the transform, rebake to update the lighting.

Probe assets use FAPV v9. Rebake fields from earlier versions and recook scenes that embed them.

Adaptive bakes store eight visibility masks per cell. Each mask records which corner probes the center of that octant can see. If the octant center is behind the surface, the lookup steps toward the front using the surface normal. Within the selected cell, diffuse lighting and sky occlusion share smoothly blended corner weights from centers on the receiver side. **Validity** shows probe classification. **Weights** shows the surviving interpolation weight. **Exact visibility (RT)** bypasses baked occlusion and tests valid lattice corners against the live scene. Thin or moving blockers and transitions between cells can still give different results.

Pause playback and open **Render → Diffuse probes…**. Fit or edit the bounds, choose a probe cap and select **Bake selected**. The current field remains active during a replacement bake. **Current bake** identifies the loaded field. Under **Next bake**, **Precompute Radiance Transfer (PRT)** defaults to on. Changing it takes effect when you bake again. For a moving sun, set a nonzero half arc and use one directional light. **Freeze** stores the currently resolved diffuse lighting and removes the transfer data, including specular sky visibility.

New volumes use **World-space spacing**. A 2 m base target and 0.22 m minimum allow two 3× refinement steps within the 32,768 probe budget. The Editor rounds each axis up to a whole number of cells and places a probe at each vertex, including both ends. A 3.2 m span at 2 m spacing has two cells and three probes before subdivision. Explicit resolution counts probes per axis. Keep receiving surfaces inside the bounds. **Paths per probe** controls sampling noise.

For local detail, keep the broad scene bake and choose **Add volume**. Select the meshes you want to light and click **Fit selection**, then drag the bounds to include nearby receiving surfaces. Use a finer spacing and bake the selected volume. Higher **Priority** wins in overlaps. Later volumes win ties. **Edge blend** sets the inward transition distance in metres. Zero gives a hard switch. Priority and blending take effect without rebaking. **Clear** removes the selected bake and keeps its settings. **Remove** detaches the component and keeps the object. Delete a standalone volume in the hierarchy to remove its node too.

The viewport toolbar's **Bake** button operates on the selected volume and fits the scene on first use. Click the progress button to cancel, or the gear to open the settings. The camera button renders a still.

Use the three buttons beside the shading modes, **View → Diffuse probe gizmos**, or the **Viewport gizmos** section of the bake panel to toggle each overlay. Drag a mint face handle in perspective or orthographic view to resize the next bake. Press **Escape** to cancel a drag. The current field stays in place until you bake again.

**Probe spheres** show the selected volume’s resolved diffuse SH, including runtime relighting. Red marks invalid probes, with dim red visible through geometry. Gold rims and lines mark relocated samples during the bake session. Reloaded fields show the original lattice positions and saved validity. **Brick grid** draws the base lattice in blue, 3× subdivisions in orange and 9× subdivisions in green. Adjust the draw distance and sphere radius in the bake panel to inspect dense areas.

For a **PRT** bake, open **APV** at the bottom right and toggle **Specular sky occlusion** in **Lit**. It is on by default for each viewport. **Specular Sky Visibility** shows the mask independently of the toggle. Black blocks the environment reflection. White leaves it unchanged, including outside coverage and in static or frozen volumes. The mask follows the reflection direction and material roughness. It cannot supply a reflection of the surface blocking the sky.

In **Lit**, enable **Screen-space indirect lighting** and adjust **Screen diffuse GI → Strength**. Visible hits replace a share of the local diffuse lighting based on strength and hit confidence. Misses retain the probe estimate inside the volume and the environment outside it. Set strength to zero to keep the baked look with live shadows and reflections.

In a raster viewport with a loaded field, use **APV** at the bottom right to select **Bake Only** (diffuse material color × probe lighting), **Irradiance** (before material color), or the brick, validity and weight views. **Lit** restores ordinary shading. Both lighting diagnostics include resolved sky and sun transfer and omit realtime AO, direct lights, reflections, emission and fallback sky.

For a field with a baked sun arc, enable light gizmos and select the directional light or turn on an APV overlay. Gold marks the five baked directions. The mint ring shows the direction used for bounced sunlight. An amber pointer shows the actual light direction when the two differ. Drag the ring along the arc to aim the light and its bounce together. Escape cancels the drag and Undo restores the previous direction.

Saving a document records all authored volumes, including unbaked ones. Each distinct bake creates a content-addressed `probes-*.fapv` file beside the `.fndoc`. Copy them together. **Save…** and **Load…** also work with standalone fields. Cooking embeds visible baked volumes in the `.fscn`. Rebake or clear stale fields before cooking.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
