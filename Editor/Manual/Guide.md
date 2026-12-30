# Foundation Editor manual

Build a scene in **Edit**, run it in **Game**, then inspect the running simulation from either tab. This walkthrough uses the [Marble Course example](Examples/Marble/Marble.fndoc). Its project folder includes the geometry, Lua behaviours and sound effects.

## Play your first scene

1. Copy the [Marble folder](Examples/Marble) to a working directory so you can edit the example freely. Keep `Marble.fndoc` and `Assets/` together, including the `.meta` files.
2. Launch **Editor** and select the copied folder, or choose **File → Open or create project folder**. Expand **Marble Course** in Hierarchy to find **Board**, **Marble**, **Finish pad** and **Course camera**.
3. Press **F5**. Click inside the Game viewport. Steer with **WASD** or the **left stick**. Roll around the center bumper and onto the green pad. Listen for a soft impact when the marble lands and a double-click at the finish. Press **R** or the controller’s **Back** button to restart.
4. Move away from spawn, then choose **Pause**. Switch to **Edit** and select **Marble**. Inspect its position under **Properties → Object**. Press **Step** to advance the simulation by one tick. The two tabs share the same running scene.
5. Press **Shift+F5** to stop. Check that the marble returns to its authored start position. Switching to Edit alone leaves the session running.

## Make a change you can feel

Select **Board**. Under **Properties → Object → Components**, find `MarbleController.lua`. Change `speed` from `5` to `2` and play again. The ball should accelerate toward a lower top speed. Stop, undo the edit and inspect the field again.

Why is the controller on the board? Its `marble` field points to a different node. The controller reads input, the body on **Marble** moves, and the trigger on **Finish pad** recognizes the same marble by its ID. That separation lets you change who controls a body without rebuilding the body.

## Choose a task

| I want to… | Read |
| --- | --- |
| Put an imported model in the scene, find a component or fix a missing reference | [Nodes, components and assets](Nodes.md) |
| Write or modify a scene directly as a `.fndoc` file | [JSON scene format](SceneFormat.md) |
| Import assets, generate a project with Python and check it without a viewport | [Batch import and scene cooking](BatchMode.md) |
| Place Blender models, attach Lua, replay input, render a still or bake lighting from a terminal | [Scene jobs and Sun Run](SceneJobs.md) |
| Write a script that responds when the marble starts moving | [Your first Lua behaviour](Behaviours.md) |
| Share a power circuit across behaviours and dispatch a freight cart | [Night Shift](Examples/NightShift/README.md) |
| Walk through a dynamic GI scene, operate a skylight and draw a HUD | [Lightwell](Examples/Lightwell/README.md) |
| Watch sunlight scatter through dust and adjust the light shafts | [God Rays — Meridian](Examples/GodRays/README.md) |
| Inspect a baked atlas or export a self-contained GLB | [Bake and export a lightmap](#bake-and-export-a-lightmap) |
| Play a fox, follow a firefly and light three lanterns with timed input | [Fox Stage — Lantern Trail](Examples/FoxStage/README.md) |
| Animate a face with shape keys and override an expression in Lua | [Orbit](Examples/Orbit/README.md) |
| Walk, run and jump with a simulated cape | [Sunspire](Examples/Sunspire/README.md) |
| Drive a third-person camera and jump between lanterns | [Firefly Hollow](Examples/FoxStage/README.md#firefly-hollow) |
| Bind a take, blend clips, place an IK target or cue a sequence | [Animation and IK](Animation.md) |
| Find which passes use a resource or reuse its memory | [Inspect the render graph](#inspect-the-render-graph) |
| Make a reusable component with a searchable object field and Undo | [Building an Editor package](Packages.md) |
| Look up a callback, type or return value | [Lua reference](Lua.md) |

## Bake and export a lightmap

1. Select **Lightmap** or **Unlit** beside **Bake** and open the gear menu. Both modes share one bake. Visible rigid meshes with **Contribute to baked GI** enabled receive atlas space. Turn the flag off for moving objects and lights you want to exclude.
2. Click **Bake lightmap**. The first bake generates UV1 once per contributing mesh. Rebaking reuses that layout and repacks the instance rectangles for the selected atlas size. When the bake finishes, open **Atlas preview**. Scroll over the image to zoom, drag to pan and hover for texel values before exposure. **Fit** restores the full atlas.
3. Use **Charts** to inspect the UV islands. **Coverage** shows sampled texels in teal, padding in orange and unused space in dark gray. **Irradiance**, **Direction** and the SH layers isolate lighting data. Mid-gray represents zero in signed L1 layers.
4. For a standalone asset, choose **Unlit GLB** and click **Export...**. The GLB combines baked receivers into one static mesh with an embedded PNG. At original resolution, the **Unlit** layer in **Atlas preview** shows the RGB values used by the PNG. Exposure affects the GLB and PNG. Debug overlays and channel selection only affect the inspector.

**Diffuse surface cache** lets texels share indirect light, including across UV charts. **Adaptive training** adds paths to noisy cache cells. If a thin surface picks up light from a nearby surface, try a smaller **Cache cell size** in world units. Zero selects the automatic size. **Adaptive gather** stops each texel independently once its lighting and direction estimates stabilize. Lower the target relative standard error (RSE) for tighter convergence, or increase the maximum if many texels reach the cap. The result shows the mean samples per texel and the fraction of paths that used the cache.

**Guided gather** and **Guide feedback** are on by default. They help most when light comes from a small opening or bright surface. The first 64 samples per texel count toward the budget and help nearby texels choose directions for later rays. The baker updates the guide at 256, 1024 and 4096 samples when the texel still needs more rays. Turn off **Guide feedback** to freeze it after the first 64 samples. The extra work can cost more than it saves under broad lighting. For the original fixed-sample reference, turn off **Guided gather**, **Diffuse surface cache** and **Adaptive gather**.

Watch the **Lightmapper** panel or hover the bake progress bar. Each square covers part of the atlas. Gray is pending, blue is partly processed and teal is complete. During adaptive gather, orange shows texels that ran out of samples. Hover a tile in the panel for its counts. **Bake diagnostics** keeps the final grid and per-stage wall times. The cache histogram counts occupied world-space cells by extra paths, from zero to 1024. The rightmost bar includes cells that met the target on the last block. Black cells have no relative estimate.

In **Atlas preview**, choose **Gather samples**, **Gather error** or **Cache reuse** when the corresponding feature is enabled. **Gather error** compares the worst of three estimates to its tolerance. Blue and teal pass, orange and red exceed the limit, and gray means the final sample count had no complete test. Hover a covered texel for the ratio, actual samples and reuse. These layers skip padding and stay out of exports.

In the Edit viewport, **Lightmap** uses the material normal for baked diffuse and keeps real-time specular highlights and lights excluded from the bake. **Lighting only** isolates the baked irradiance. **Unlit** displays the flattened atlas on receivers. All three use the camera’s post-processing settings, so use **Atlas preview** to check export colors. Play and still renders keep their existing lighting.

Choose **All files + UV manifest** to create a new folder with the GLB, PNG, linear EXRs, native SH lightmap and `Receivers.glb`. The latter contains static geometry and normals with material UV0 and final atlas UV1. Use UV1 directly for the EXRs. The manifest maps index ranges to the original materials. The resolution setting applies to the unlit outputs. The Editor keeps the result in memory until you clear it, change a contributor, replace the bake or close the scene. Export before closing to keep the files.

## Which kind of Lua file do I need?

| Goal | Where the code runs | How to load it |
| --- | --- | --- |
| React to input, contacts or animation during Play | A Lua Behaviour attached to a node | Import a project script, then choose **Add Component → Lua Behaviour** |
| Share code or state between behaviours | A module in the Play VM | Put a Lua module under `Assets/Modules/` and [load it with require](Lua.md#project-modules-and-behaviour-queries) |
| Add commands, inspectors, panels or viewport guides | An Editor package | **File → Open Lua package** |
| Inspect the current selection or try a small edit | Editor Console | **Window → Console** |

A project behaviour and an Editor package can both call `require("foundation")`. Each host supplies its own module. A gameplay body handle belongs to a Play session. An Editor object handle belongs to one callback.

## Check scene statistics

In Edit, click the gauge beside the eye in the Viewports bar or choose **View → Scene statistics**. The eye menu also groups **Gizmos**, **Bounds** and **Probe gizmos**. Select one or more objects to compare the selection with the submitted scene. Narrow views show totals only. Hidden objects are excluded. Moving the camera does not change the totals.

**Instances** counts placements of mesh parts and curve sets. **Meshes**, **Curve sets** and **Materials** each count shared resources once. **Vertices** and **Triangles** include every placement at the original mesh detail level. Curve segments have two stored endpoints each, so adjacent segments can count the same position twice. Their proxy triangles are excluded.

**Hair** counts materials using the hair shader. **Subsurface** counts materials that can request subsurface scattering. These rows appear when the scene uses them. The overlay stays out of Game and saved renders.

Each camera shows its renderer, lighting or path preset, render resolution and FSR output size when upscaling. **Custom** means the settings no longer match a named preset. **Frame** uses the same rolling average as the status bar. The graph beside the FPS counter plots individual frame times over the last 60 frames. Hover for the average, peak and scale. Amber dots mark spikes beyond the scale.

**Graph GPU** measures the camera from its first GPU timestamp to its last. **Graph memory** counts transient allocations after aliasing. The graphics and compute rows show command time as a percentage of that camera GPU span. They can overlap and add up to more than 100%. These figures describe the camera graph only. A missing timing reads **--**. **Async Compute** shows a green **On** when the graph enables asynchronous compute.

## Check GPU memory pressure

Open **Window → Memory → Hardware and process memory** or enable **View → Scene statistics**. The Editor samples hardware every half second while these readings are visible. Split cameras share one sample.

On Windows, **DXGI local** and **DXGI non-local** show the Editor process's usage and budget on the Vulkan adapter. The Memory panel also shows remaining headroom. A red **over budget** row appears when usage exceeds the budget. This measures the excess only. Non-local usage includes ordinary host allocations such as staging buffers. Neither figure tells you how many bytes Windows moved out of VRAM.

The **Device** section uses Vulkan driver budgets when available and labels the allocator estimate otherwise. Without a DXGI local reading, the viewport uses the Vulkan local reading when available.

On Windows, running MSI Afterburner can add GPU load, clock, power, total GPU memory usage and system CPU load and clock. The Editor reads the local monitoring data without changing settings. Missing or stale sensors disappear. When multiple GPUs share the same vendor and device IDs, the Editor omits ambiguous GPU sensors.

## Choose a debug view

Click a sphere with a corner marker to choose a channel. **Surface**, **Geometry**, **Lighting**, **NEE-AT** and **SHARC** show the modes supported by the current renderer and settings. **Visibility Buffer**, **DIRECT denoiser** and **Texture LOD** open their channel lists directly. Click the first sphere after the renderer divider to return to **Rendered**. Narrow panes move extra groups into the arrow menu or the camera dropdown.

## Inspect the render graph

Focus a camera view and open **Window → Profiler**.

To measure frame rates above the display refresh rate, uncheck **Render → VSync**. This affects both Edit and Game until you restart the Editor. Disabling VSync can cause tearing. The option is disabled on displays that only support FIFO presentation.

**Render → Async Compute** and the checkbox in **Profiler → GPU time** control the same setting. It defaults to off each time you start the Editor and applies to all Edit views, Game and new image renders. It requires a separate compute queue. Switching rebuilds the viewport graphs, resumes sampling and clears their timing histories.

1. In **Lifetimes**, each column represents one pass in compiled order. Hover a pass for its name, GPU time and queue waits. Click it to list the resources it accesses. Teal marks reads, amber marks writes and split marks show both. Darker extensions show where history is held across a frame boundary.
2. **Aliasing** shows all resources used by active passes. Shared allocations appear first, followed by individual rows for unshared allocations and external resources. Enable **Shared only** to hide those rows. Each shared allocation has a map with pass order across and byte offsets increasing downward. Click a resource to highlight its passes and the other resources that use overlapping bytes. Hover for the exact offset and size. Filtering keeps the whole matching allocation visible. History and its borrowers are grouped by logical slot as the physical backing rotates.
3. In **GPU time**, expand **Queue lanes** to see Graphics and Compute on the same time axis. Gray shows **Setup**, from pass entry to the timestamp after the graph's alias and resource transitions. **Commands** runs from that marker to pass exit. **Total** covers both intervals. Setup can include earlier work and waits. Commands can still include stalls, internal barriers and contention with other work.
4. For a slow pass, check **Largest overlap**. Hover the number to identify the pass on the other queue with the longest overlapping command interval. Hover the pass name for the gap since the last timed work on this queue, the group's wait dependency and the distribution of command times. A gap can include work outside the measured passes. Overlap alone cannot tell you how long the GPU waited.
5. Compare **Async Compute** off and on with the same camera after warm-up. Check **Camera GPU** for the overall change. Concurrent pass times can add up to more than a frame.

**Pause** freezes the displayed samples. **Copy Timing** copies that frame as CSV. The original GPU time and frame share columns use **Total**. Additional columns report the split, command share, overlap, queue gap and synchronization group. The first two views work even before timestamps arrive.

## If the first run stalls

- **Editing and Play are unavailable.** Finish opening a project. Cancelling the startup dialog leaves the Editor at the project chooser.
- **The marble ignores the keyboard.** Resume the session and click the Game viewport. Leaving it clears movement input.
- **A script stops Play.** Open **Window → Console** and look for the failing scene object and script. Correct the source, refresh changed field declarations and start a fresh session.
