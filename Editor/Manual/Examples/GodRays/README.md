# God Rays — Meridian

Open [GodRays.fndoc](GodRays.fndoc) in Foundation Editor. Press **F5** to watch the sunlight move across the brass armillary sphere and the pool. The **Sun sweep** Timeline turns the directional light through a 15° arc and back every 24 seconds. **Shift+F5** returns to the fixed view.

The scene opens in Realtime PT. The shafts need a GPU with Vulkan ray queries. In Raster, leave **Ray-traced shadows** enabled. Switch to Progressive PT in Edit for a still, or toggle **Render → Volumes → Froxel fog** in Realtime PT to compare the grid with ray marching.

## Try the lighting experiment

1. In Edit, hide **Suspended dust** in the Hierarchy. The shafts disappear, but the strips of sunlight on the steps remain.
2. Show the dust again and hide **Meridian Hall → Clerestory → Roof shutters**. The narrow shafts merge into broad bands of light. The arches still cast shadows.
3. Restore the shutters and select **Suspended dust**. Under **Properties → Object → Volume**, lower **Density scale** from `0.13` to `0.05` for thinner haze. Set **Anisotropy** from `0.31` to `0` to scatter light equally in every direction.

The document embeds a 20 × 32 × 12 grid of dust densities. Eight openings in the roof shape the beams. **Self Shadowing** attenuates direct sunlight as it travels through the dust.

## Run from the repository root

```text
Editor --project Editor/Manual/Examples/GodRays/GodRays.fndoc
```

Keep `Assets/Meridian.glb` and its `.meta` sidecar together. No bake or Python setup is needed to open the scene. To change the openings, edit `slots` in [Meridian.py](Meridian.py) and run it with Python 3.10+, NumPy and Pillow. It replaces the GLB, including the stone and water textures, and leaves the scene document untouched.
