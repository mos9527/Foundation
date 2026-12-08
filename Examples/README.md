Examples
---
## Baked diffuse probes

Start in [Probes.cpp](Renderer/Probes.cpp) for the bake or load decision, optional save, and GPUScene upload and publication. The [preview and HUD](Renderer/Probes/Preview.cpp), [room geometry](Renderer/Probes/Rooms.cpp) and [regression checks and profiling](Renderer/Probes/Checks.cpp) live separately.

Build the `ExampleRenderer_Probes` target. From the executable directory, run these commands to bake the two rooms and load the saved lighting in a separate process.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png --no-rt
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png --no-rt
```

Omit `--capture` to open the interactive view. The moving sphere receives the baked lighting and is excluded from the bake. The default bake uses a 16 × 7 × 10 base grid, one adaptive level and at most 4,096 paths per probe. Baking requires inline ray queries. `--no-rt` switches off the raster view’s RT effects. An explicit `--exact` still requests ray queries for diagnostics.

The example uses probes alone for indirect diffuse lighting. SSGI stays off. **Lit** keeps direct lights and reflections, while **Bake Only** isolates the baked diffuse contribution with material color.

The interactive HUD shows FPS, field size, bake or load time and placement statistics. Click a view name to change diagnostics or **Visibility** to compare baked visibility with exact ray queries when available. Drag **Sphere X** to position and pause the receiver. Press **Space** to resume or pause motion and **H** to hide or restore the HUD. Relightable fields expose sky intensity and, with a baked arc and `--sun`, sun angle. Captures omit the HUD.

### Comparing quality and cost

- Use `--uniform` for the original grid or `--visibility-only` for the same grid with directional visibility. Set `--budget=4480` to cap the total number of probes. `--fixed` disables early convergence and `--no-filter` disables offline spatial filtering.
- Use `--seed=7` to repeat the bake with different samples. Use `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room.
- Use `--debug=1` to see coarse cells in blue and refined cells in orange, `2` for validity, `3` for the weight sum, `4` for irradiance and `5` for **Bake Only** with diffuse material color. `--exact` replaces the moment estimate with opaque mesh visibility in the current TLAS, including moving receivers.
- Run `--profile` for the median GPU lookup time over 40 measured frames. A relightable field also reports CPU scene commit time with a changing sky. Run `--test` for offscreen codec, GPUScene, visibility, sky and sun checks.
- Run `--reference --capture=pt.png --samples=512` for a Progressive PT comparison. Here the sample count is per pixel.

### Changing the sky and sun

```powershell
.\ExampleRenderer_Probes.exe --relight --sun=0 --save=day.fapv --capture=noon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --capture=afternoon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --freeze --save=fixed.fapv --capture=fixed.png
```

`--sky` scales environment intensity. The example sun moves along a fixed arc from −60° to +60° with responses every 30°. Keep `--sun` present on load for a sun bake. For an off-arc sun, direct light and shadows keep the authored direction. Bounced sunlight uses the nearest point on the arc, clamped at its endpoints. A sun perpendicular to the arc plane uses the middle response. Freezing stores this same approximation. Sky-only relighting works without a directional light.

### Editor

Pause playback and open **Render → Diffuse probes…**. Fit or edit the bounds, choose a probe cap and select **Bake**. The current field remains active during a replacement bake. Use **Relight sky** for changing environments. For a moving sun, set a nonzero half arc and use one directional light. **Freeze** stores the currently resolved lighting and removes the transfer data.

The viewport toolbar's **Bake** button uses the current settings and fits the scene on first use. Click the progress button to cancel, or the gear to open the settings. The camera button renders a still.

Use the three buttons beside the shading modes, **View → Diffuse probe gizmos**, or the **Viewport gizmos** section of the bake panel to toggle each overlay. Drag a mint face handle in perspective or orthographic view to resize the next bake. Press **Escape** to cancel a drag. The current field stays in place until you bake again.

**Probe spheres** show the resolved diffuse SH, including runtime relighting. Red marks invalid probes, with dim red visible through geometry. Gold rims and lines mark relocated samples. **Brick grid** draws the base lattice in blue and its 3× subdivisions in orange. Adjust the draw distance and sphere radius in the bake panel to inspect dense areas.

In **Lit**, enable **Screen-space indirect lighting** and adjust **Screen diffuse GI → Strength**. Visible hits replace a share of the local diffuse lighting based on strength and hit confidence. Misses retain the probe estimate inside the volume and the environment outside it. Set strength to zero to keep the baked look with live shadows and reflections.

In a raster viewport with a loaded field, use **APV** at the bottom right to select **Bake Only** (diffuse material color × probe lighting), **Irradiance** (before material color), or the brick, validity and weight views. **Lit** restores ordinary shading. Both lighting diagnostics include resolved sky and sun transfer and omit realtime AO, direct lights, reflections, emission and fallback sky.

For a field with a baked sun arc, enable light gizmos and select the directional light or turn on an APV overlay. Gold marks the five baked directions. The mint ring shows the direction used for bounced sunlight. An amber pointer shows the actual light direction when the two differ. Drag the ring along the arc to aim the light and its bounce together. Escape cancels the drag and Undo restores the previous direction.

Saving a document creates a content-addressed `probes-*.fapv` file beside the `.fndoc`. Copy them together. **Save…** and **Load…** also work with standalone fields. Cooking embeds the field in the `.fscn`. Rebake or clear stale fields before cooking.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
