Examples
---
## Baked diffuse probes

Build the `ExampleRenderer_Probes` target. From the executable directory, run these commands to bake the two rooms and load the saved lighting in a separate process.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png --no-rt
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png --no-rt
```

Omit `--capture` to open the interactive view. The moving sphere receives the baked lighting and is excluded from the bake. The default bake uses a 16 × 7 × 10 base grid, one adaptive level and at most 4,096 paths per probe. Baking requires inline ray queries. `--no-rt` switches off the raster view’s RT effects. An explicit `--exact` still requests ray queries for diagnostics.

### Comparing quality and cost

- Use `--uniform` for the original grid or `--visibility-only` for the same grid with directional visibility. Set `--budget=4480` to cap the total number of probes. `--fixed` disables early convergence and `--no-filter` disables offline spatial filtering.
- Use `--seed=7` to repeat the bake with different samples. Use `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room.
- Use `--debug=1` to see coarse cells in blue and refined cells in orange, `2` for validity, `3` for the weight sum and `4` for indirect light alone. `--exact` replaces the moment estimate with opaque mesh visibility in the current TLAS, including moving receivers.
- Run `--profile` for the median GPU lookup time over 40 measured frames. A relightable field also reports CPU scene commit time with a changing sky. Run `--test` for offscreen codec, GPUScene, visibility, sky and sun checks.
- Run `--reference --capture=pt.png --samples=512` for a Progressive PT comparison. Here the sample count is per pixel.

### Changing the sky and sun

```powershell
.\ExampleRenderer_Probes.exe --relight --sun=0 --save=day.fapv --capture=noon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --capture=afternoon.png
.\ExampleRenderer_Probes.exe --load=day.fapv --sky=4 --sun=15 --freeze --save=fixed.fapv --capture=fixed.png
```

`--sky` scales environment intensity. The example sun moves along a fixed arc from −60° to +60° with responses every 30°. Keep `--sun` present on load for a sun bake. Outside the arc the rasterizer retains direct sunlight and omits the unsupported bounce. Sky-only relighting works without a directional light.

### Editor

Pause playback and open **Render → Diffuse probes…**. Fit or edit the bounds, choose a probe cap and select **Bake**. The current field remains active during a replacement bake. Use **Relight sky** for changing environments. For a moving sun, set a nonzero half arc and use one directional light. **Freeze** stores the currently resolved lighting and removes the transfer data.

Saving a document creates a content-addressed `probes-*.fapv` file beside the `.fndoc`. Copy them together. **Save…** and **Load…** also work with standalone fields. Cooking embeds the field in the `.fscn`. Rebake or clear stale fields before cooking.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
