Examples
---
## Baked diffuse probes

Start in [Probes.cpp](Renderer/Probes.cpp) for the bake or load decision, optional save, and GPUScene upload and publication. The [preview and HUD](Renderer/Probes/Preview.cpp), [room geometry](Renderer/Probes/Rooms.cpp) and [regression checks and profiling](Renderer/Probes/Checks.cpp) live separately.

Build the `ExampleRenderer_Probes` target. From the executable directory, run these commands to bake the two rooms and load the saved lighting in a separate process.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png --no-rt
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png --no-rt
```

Omit `--capture` to open the interactive view. The moving sphere receives the baked lighting and is excluded from the bake. The default bake uses a 16 × 7 × 10 base grid, one adaptive level and 4,096 paths per probe. **Precompute Radiance Transfer (PRT)** is on by default. It stores sky visibility for specular occlusion and allows sky relighting. Use `--no-prt` for a smaller static diffuse bake. Baking requires inline ray queries. `--no-rt` switches off the raster view’s RT effects. An explicit `--exact` still requests ray queries for diagnostics.

The example uses probes alone for indirect diffuse lighting. SSGI stays off. **Lit** keeps direct lights and reflections, while **Bake Only** isolates the baked diffuse contribution with material color.

The interactive HUD shows FPS, field size, bake or load time and placement statistics. Click a view name to change diagnostics or **Visibility** to compare baked visibility with exact ray queries when available. Drag **Sphere X** to position and pause the receiver. Press **Space** to resume or pause motion and **H** to hide or restore the HUD. Relightable fields expose sky intensity and, with a baked arc and `--sun`, sun angle. Captures omit the HUD.

### Comparing quality and cost

- Use `--uniform` for the original grid or `--visibility-only` for the same grid with directional visibility. Set `--budget=4480` to cap the total number of probes. For static bakes (`--no-prt`), `--fixed` disables early convergence and `--no-filter` disables offline spatial filtering. PRT always traces the full budget and skips this filter.
- **Light sampler** defaults to **Light BVH** for probe baking, independently of the camera. Use **Uniform (reference)** or `--uniform-lights` to compare light selection. The separate `--uniform` option controls probe placement.
- The **Diffuse surface cache** is on by default for static and PRT bakes with at least one bounce. It trains a temporary cache with half as many extra paths as the selected gather budget. Compare 4,096 cached paths against 6,144 uncached paths for equal launch counts. Reuse can soften nearby lighting changes. For reference bakes, pass `--no-surface-cache` or uncheck it in the Editor. Sky and sun relighting still work after saving and loading.
- Use `--seed=7` to repeat the bake with different samples. Use `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room.
- Use `--debug=1` to see coarse cells in blue and refined cells in orange, `2` for validity, `3` for the weight sum, `4` for irradiance, `5` for **Bake Only** with diffuse material color and `6` for **Specular Sky Visibility**. Use `--no-specular-occlusion` to compare Lit captures of a relightable field. `--exact` replaces the moment estimate with opaque mesh visibility in the current TLAS, including moving receivers.
- Run `--profile` for the median GPU lookup time over 40 measured frames. A relightable field also reports CPU scene commit time with a changing sky. Run `--test` for offscreen codec, GPUScene, visibility, sky and sun checks.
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

Use **Move (G)** and **Scale (Q)** to place the box. The **Probe Volume** section also gives you a precise offset, size and spacing. Bounds stay world-aligned, even on a rotated object. Hiding the owner turns off its field. Moving or resizing keeps the previous bake in place until you rebake.

Pause playback and open **Render → Diffuse probes…**. Fit or edit the bounds, choose a probe cap and select **Bake selected**. The current field remains active during a replacement bake. **Current bake** identifies the loaded field. Under **Next bake**, **Precompute Radiance Transfer (PRT)** defaults to on. Changing it takes effect when you bake again. For a moving sun, set a nonzero half arc and use one directional light. **Freeze** stores the currently resolved diffuse lighting and removes the transfer data, including specular sky visibility.

New volumes use **World-space spacing**. A 2 m base target and 0.22 m minimum allow two 3× refinement steps within the 32,768 probe budget. Smaller spacing increases probe density. **Paths per probe** controls sampling noise. The Editor rounds each axis up to fit the bounds. Existing fields keep their explicit resolution until you switch to spacing.

For local detail, keep the broad scene bake and choose **Add volume**. Select the meshes you want to light and click **Fit selection**, then drag the bounds to include nearby receiving surfaces. Use a finer spacing and bake the selected volume. Higher **Priority** wins in overlaps. Later volumes win ties. **Edge blend** sets the inward transition distance in metres. Zero gives a hard switch. Priority and blending take effect without rebaking. **Clear** removes the selected bake and keeps its settings. **Remove** detaches the component and keeps the object. Delete a standalone volume in the hierarchy to remove its node too.

The viewport toolbar's **Bake** button operates on the selected volume and fits the scene on first use. Click the progress button to cancel, or the gear to open the settings. The camera button renders a still.

Use the three buttons beside the shading modes, **View → Diffuse probe gizmos**, or the **Viewport gizmos** section of the bake panel to toggle each overlay. Drag a mint face handle in perspective or orthographic view to resize the next bake. Press **Escape** to cancel a drag. The current field stays in place until you bake again.

**Probe spheres** show the selected volume’s resolved diffuse SH, including runtime relighting. Red marks invalid probes, with dim red visible through geometry. Gold rims and lines mark relocated samples. **Brick grid** draws the base lattice in blue, 3× subdivisions in orange and 9× subdivisions in green. Adjust the draw distance and sphere radius in the bake panel to inspect dense areas.

For a **PRT** bake, open **APV** at the bottom right and toggle **Specular sky occlusion** in **Lit**. It is on by default for each viewport and works with existing relightable fields. **Specular Sky Visibility** shows the mask independently of the toggle. Black blocks the environment reflection. White leaves it unchanged, including outside coverage and in static or frozen volumes. The mask follows the reflection direction and material roughness. It cannot supply a reflection of the surface blocking the sky.

In **Lit**, enable **Screen-space indirect lighting** and adjust **Screen diffuse GI → Strength**. Visible hits replace a share of the local diffuse lighting based on strength and hit confidence. Misses retain the probe estimate inside the volume and the environment outside it. Set strength to zero to keep the baked look with live shadows and reflections.

In a raster viewport with a loaded field, use **APV** at the bottom right to select **Bake Only** (diffuse material color × probe lighting), **Irradiance** (before material color), or the brick, validity and weight views. **Lit** restores ordinary shading. Both lighting diagnostics include resolved sky and sun transfer and omit realtime AO, direct lights, reflections, emission and fallback sky.

For a field with a baked sun arc, enable light gizmos and select the directional light or turn on an APV overlay. Gold marks the five baked directions. The mint ring shows the direction used for bounced sunlight. An amber pointer shows the actual light direction when the two differ. Drag the ring along the arc to aim the light and its bounce together. Escape cancels the drag and Undo restores the previous direction.

Saving a document records all authored volumes, including unbaked ones. Each distinct bake creates a content-addressed `probes-*.fapv` file beside the `.fndoc`. Copy them together. **Save…** and **Load…** also work with standalone fields. Cooking embeds visible baked volumes in the `.fscn`. Rebake or clear stale fields before cooking.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
