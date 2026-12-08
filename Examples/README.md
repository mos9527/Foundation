Examples
---
## Baked diffuse probes

Build the `ExampleRenderer_Probes` target. From the executable directory, run these commands to bake the two rooms and load the saved lighting in a separate process.

```powershell
.\ExampleRenderer_Probes.exe --save=rooms.fapv --samples=4096 --capture=baked.png --no-rt
.\ExampleRenderer_Probes.exe --load=rooms.fapv --capture=loaded.png --no-rt
```

Omit `--capture` to open the interactive view. The moving sphere receives the baked lighting and is excluded from the bake. The default bake uses 1,024 paths per probe. Baking requires inline ray queries. `--no-rt` switches off the raster view’s RT effects and does not change the baker.

- Run `--test` for offscreen codec, GPUScene and estimator checks on an inline RT device. It also renders the example.
- Pass `--receiver=-2` or `--receiver=2` with `--capture` to compare the same sphere in each room using a single saved field.
- Run `--reference --capture=pt.png --samples=512` for a Progressive PT comparison. Here the sample count is per pixel.
- In the Editor, pause playback, open **Render → Diffuse probes…**, fit or edit the world bounds and choose **Bake**. Use **Save…** and **Load…** for standalone `.fapv` files. The panel supports cancellation and clearing. The scene document does not store a file reference yet.

See the [implementation notes and APV plan](../Source/Renderer/Rasterizer/APV_PLAN.md) for the API and limitations.
