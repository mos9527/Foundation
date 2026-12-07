# Foundation editor implementation plan

The [Editor runtime plan](RUNTIME_PLAN.md) covers native Undo/Redo, followed by Lua integration, Timeline, and the standalone Player.

Build a desktop renderer debugger around one shared scene and one render graph per camera. The first usable build should let us pause a moving object, compare two cameras, and inspect a pass on the focused camera. That exercises the engine integration before the work expands into glTF import and animation.

The native header starts with the text **Foundation**, followed by the File, Render, Edit, Add, View, and Window menus. Remove the F mark and reclaim its space. The archived screenshots preserve the reviewed layouts, including the earlier mark. Their timings, object counts, and robot imagery are examples.

## Workspace behavior

| Action | Result |
| --- | --- |
| Focus or split a viewport | Rendering opens with one camera view. **Split** copies the focused pane's camera and render settings into a new pane. Drag a divider to resize. Use **Sync to** for a one-time copy of camera framing, or enable **Auto-sync all views** there to navigate all render panes together. Each pane keeps its own render settings. **Close** removes the focused pane. The graph, resource browser, and profiler follow the focused view. |
| Pick or manipulate an object | The hierarchy and inspector select the same scene object. Picking uses the clicked pane’s coordinates. Orbit, frame selection, and transform gizmos operate in that pane. Object selection and camera focus are independent. |
| Switch to Animation | Keep the current selection and scene time. Show the evaluated mesh, joint overlay, and NLA tracks. Selecting a strip reveals its source clip, scene range, clip range, time scale, cyclic flag, and influence. |
| Preview a source clip | Use clip-local time and show joint channels. Remember the arrangement playhead so returning to NLA restores the scene pose. Plain glTF animations enter through this same view. |
| Press F3 | Search the commands available for the focused pane. The menu, shortcuts, and palette dispatch the same actions. Escape returns focus to that pane. |

![Rendering workspace with two cameras and the raster graph](Design/rendering.png)

[Animation and NLA](Design/animation-nla.png) · [Source clip preview](Design/animation-source-clip.png) · [F3 palette](Design/command-palette.png)

The Inspector uses a searchable Properties rail with Render, Camera, Object, and Animation contexts. Render properties belong to the inspected camera. Pinning a camera keeps its settings visible while another viewport has focus. Each viewport places its renderer and debug-view spheres on the same header row. The debug spheres and Render Properties share one selection per renderer per camera. Narrow panes put the remaining choices in the arrow menus.

### Hierarchy selection and visibility

- Click a row to select it. Ctrl-click (Cmd-click on macOS) toggles membership. Shift-click selects a range through the expanded, filtered rows. Ctrl/Cmd+Shift-click adds that range to the selection. The primary row drives the Inspector, the Add commands and Lua’s `ctx.selection`.
- Ctrl/Cmd-click a mesh, light, camera, or volume in any viewport to toggle it in the same selection. Ctrl/Cmd-clicking empty space keeps the group. Selected meshes are outlined and selected scene gizmos are highlighted across the views.
- Right-click any selected object in the Hierarchy or viewport to keep the group and its active pivot. The menu shows **(multiple selection)**. Right-clicking a different object selects it alone. Workspace viewport rows are excluded from scene commands.
- **F** frames the combined selection. **Align Selected to View** places the active object at the camera pose and carries the others with it. Move, rotate and scale gizmos use the active pivot. Selected children follow their selected parent once. During Play, simulated bodies move in world space and cannot be scaled.
- **Set Origin** updates each eligible pivot. Geometry Center skips objects without geometry. World Origin skips singular transforms. **Del** removes the union of the selected subtrees. Each batch edit or gizmo drag creates one Undo step.
- Click an eye to hide or show a row while keeping the current selection. An eye on a selected scene object applies to all selected scene objects. The Inspector’s **Visible** checkbox edits the same field and shows a dash for mixed values. Undo restores every affected object in one step.
- Under **Viewports**, an eye toggles the pane and its live rendering. The other visible panes use the available space. Hidden cameras stay in the hierarchy and reopening them restores the split layout. Selected viewport rows can be toggled together. These changes belong to the workspace.

### Controls carried forward from the deleted editor

| Control | Current behavior |
| --- | --- |
| Camera navigation | Left-drag or drag the axis gizmo to orbit around the selected object. Alt + left-drag also orbits over transform handles. Hold the right mouse button to look around and use WASD to fly, with Shift for 4× speed. A left click picks and a right click opens object actions. Middle-drag pans and the wheel zooms. Space toggles playback in Animation. G, R, and Q select move, rotate, and scale. |
| Viewport navigation gizmo | Drag the colored axes to orbit. Click an axis end for an orthographic view, then click the center end again for the opposite side. Drag the magnifier vertically to zoom and the arrows to pan. The camera button toggles the scene camera and editor view. The grid button toggles perspective and orthographic projection. |
| Frame a camera | Double-click a scene camera in Hierarchy, or select it and press F, to orbit it from just behind its world position. Under Hierarchy → Viewports, click a camera to activate its pane or double-click to inspect it from the Animation workspace's Editor view. |
| Align an object | Choose **Align Selected to View** beside **Frame Selected** to copy the focused viewport's camera position and rotation to the object without changing its scale or the view. |
| Reparent or delete | In the Hierarchy, drop an object onto another object to parent its subtree. Drop it on empty space or the scene-root footer to unparent it. The current world transform is preserved. Cyclic drops and transforms that cannot be represented without shear are refused. **Del** or **Edit → Delete Selected** removes the selected objects and their children. |
| Start a project | Choose a folder or open a `.fndoc`. Editing and Play become available once the document and its project library are ready. |
| Import or append a scene | Drop a glTF or GLB to import it into Assets. Choose **Add to scene** to place it. **File → Append scene** imports and places it in one step, keeping the destination's environment, edits, camera bindings and playhead. **File → Open project document** switches documents. |
| Create scene items | Press **Shift+A** to open the Add menu with the current selection, or use **Add** in the menu bar. Use it to create a child of the selected object, or a root object when nothing is selected. The same menu is available by right-clicking an object or empty space in the Hierarchy or viewport. A viewport background click targets the scene root. Lua packages can contribute creation commands such as **Tri-Light Rig**. Mesh offers a cube, plane, or UV sphere with configurable rings, segments, and smooth or flat normals. Volume → Uniform creates a unit cube filled with constant density (one voxel). Volume → From NanoVDB imports a file at the scene root. Empty nodes, cameras, and lights are also available. A new light starts at the focused camera. Object Properties edits its shape, power, color, and shadows. |
| Rendering | The first camera starts in Progressive PT when available and uses the rasterizer otherwise. Camera graphs inherit the renderer defaults. RELAX is available for realtime tracing and sampled raster lighting in NRD builds. Its temporal history controls are in Render Properties. |

The legacy comparison uses the parent of removal commit `3e7b599d`. The viewport compositor currently presents SDR. The former HDR presentation and image-export workflow, external LUT files, and the async-compute switch are still separate integration work. The camera graphs share scene resources across submissions on the graphics queue.

## Engine integration

| Owner | State and responsibility |
| --- | --- |
| Editor host | One SDL3 window, Vulkan device, Presenter, and ImGui context. A presentation graph composites the camera textures and draws the docked UI. Use the current SDL3/ImGui binding and its image registration and removal paths. [Working example](../Examples/ImGui.cpp) · [Backend](../ThirdParty/ImGui/Bindings/ImGui.hpp) |
| Scene | CPU nodes with stable IDs, asset data, rest and evaluated transforms, skins, clips, NLA tracks, scene clock, and one `GPUScene`. Maintain a mapping from submitted instance IDs to editor IDs for each pickable scene revision. [GPUScene](../Source/Renderer/GPUScene.hpp) |
| Camera | A headless `RenderCore::Renderer`, camera matrices, explicit nonzero `renderExtent`, config, UBO, outputs, and temporal state. Use Foundation’s raster, realtime PT, and progressive PT builders. Camera focus is a UI event. Moving a camera resets the histories affected by that movement. Editing a shared pose invalidates affected histories in every camera. [RenderCore](../Source/RenderCore/Renderer.hpp) · [Renderer outputs](../Source/Renderer/Renderer.hpp) |
| Viewport | Camera binding, selected output or subresource, panel bounds, input focus, and overlays. Keep graph handles local to the graph generation that created them. Re-resolve resource selection and ImGui texture registration on rebuild. [Offscreen tonemapping example](../Examples/Renderer/Examples.cpp) |

### Frame ownership and GPU synchronization

1. Sample the scene clock once. Evaluate transforms and skins, commit scene tables, and schedule shared geometry history capture before writing deformed vertices. Update acceleration structures after deformation when a visible renderer needs them. Preserve stable instance motion IDs and each view’s own last consumed sample. [Dynamic geometry example](../Examples/Renderer/Dynamic.cpp) · [Motion history](../Source/Renderer/GPUScene/SceneTables.cpp)
2. Give shared writes one owner. Today the path tracer builders schedule acceleration-structure updates internally, and can schedule light-BVH refits. Raster can also schedule an acceleration-structure update. Extract the shared preparation or add an already-prepared path, preserving the existing standalone builders for examples. A second camera must be able to read the same pose without capturing history or skinning it a second time. [GPUScene passes](../Source/Renderer/Renderer.cpp) · [Progressive PT](../Source/Renderer/ProgressivePathtracer.cpp) · [Realtime PT](../Source/Renderer/RealtimePathtracer.cpp) · [Raster](../Source/Renderer/Rasterizer.cpp)
3. Render each visible camera offscreen, then present once. Start the two-camera proof on the graphics queue with explicit resource transitions and memory dependencies across submissions. `EndExecute()` submits work and can return while the GPU is busy. Account for **both** directions. The compositor waits for completed writes, and the next write or image retirement waits for its last reader. Track the same ordering for shared scene buffers. Validate before enabling cross-graph async compute. [Renderer execution](../Source/RenderCore/Renderer.cpp)
4. On resize, rebuild the affected camera at its new drawable-pixel extent. Skip zero-sized panes. Retire the old output and descriptor after their last submission completes. For progressive rendering, keep sample accumulation running while the scene playhead is paused. A focus change preserves its sample count.

## Implementation sequence

| Milestone | Work | Acceptance check |
| --- | --- | --- |
| **1. One live viewport** | Add a desktop `Editor` CMake target behind `FOUNDATION_WITH_EDITOR`. Use the text-only header, a docked hierarchy and inspector, an orbit camera, and one rasterized scene built in code. Display the offscreen output through ImGui. Lift reusable production code out of example helpers where needed. | Build with examples disabled. Orbit, resize, minimize, restore, and close with Vulkan validation enabled. The viewport shows live geometry and follows the panel’s pixel dimensions. |
| **2. Two cameras and a shared scene** | Implement the frame ownership above. Add split/focus, per-camera renderer selection, raster normals, and progressive PT where supported. Offer two raster views on devices without ray tracing. | Pause a moving mesh. Both cameras show the same pose. Resize B and orbit A independently. Switching focus retains camera settings and PT samples. Closing or reopening a pane produces no stale texture reads. |
| **3. Renderer inspection and picking** | Populate the graph and resource list from `DbgGetGraph`, `DbgGetTexturePreviews`, and `DbgGetMemoryStatistics`. Fetch pass timings for the completed sync slot. Decode the octahedral normal in `GBuffer 1` for the Normals display. Use `RendererOutputs::instanceID` for asynchronous pixel picking. Add the selection outline, transform gizmos, and F3 commands. | Follow Dynamic GBuffer → GBuffer 1 → Lighting in a lit raster graph. Focus the PT camera and inspect its own passes. Pick the same object in either pane at different DPI and render scales. Discard delayed picks from an old scene or graph. [Debug queries](../Source/RenderCore/Renderer.hpp) · [GBuffer packing](../Source/Renderer/Shaders/EPSGBuffer.slang) |
| **4. glTF scene and skin preview** | Use the vendored `cgltf` to import node hierarchy, meshes, materials, cameras, lights, skins, inverse bind matrices, and source clips. Evaluate STEP, LINEAR, and CUBICSPLINE channels in seconds. Use a CPU reference pose and skinning path against current dynamic geometry, then compare GPU deformation against it. Preserve authored lens, environment, lighting, material, and color-management data when present. | Open a static GLB, a skinned clip-only GLB, and a Foundation export. Check bind pose, non-identity mesh transforms, normals, and a sampled joint in raster and PT. The skeleton overlay and picking follow the deformed mesh. A failed import leaves the previous scene usable. [Patched glTF parser](../ThirdParty/cgltf.h) |
| **5. NLA and transport** | Consume `EXT_foundation_animation` from the parser. Add play/pause, step, scrub, frame/seconds display, loop range, track mute, strip selection, and single-clip preview. Keep preview edits in the editor session. | Verify sparse channel blending, nonzero source starts, adjacent strip endpoints, cyclic and clamped strips, partial influence, and backward scrubs. Returning from clip preview restores the arrangement. |

### Animation reference cases

The Blender extension stores time in seconds. Start at the rest pose and evaluate unmuted tracks in array order, from low to high priority. Apply each active strip to the channels it actually drives. Replace blends translation and scale linearly and rotations on the shortest arc. Use the documented inclusive strip endpoints and array order at a shared endpoint. Preserve authored sampler times when mapping from scene time to the source window. [Blender extension and evaluation rules](https://github.com/mos9527/Foundation-Blender-IO/blob/09a62ca68885601bf1c0cd0947a50b021164fefe/EXT_foundation_animation.md)

- **Mockup sanity check.** At 24 fps, frame 42 is 1.75 s. For the selected Sweep strip starting at frame 24, a 0–1 s source window at 1× gives clip time 0.75 s, or source frame 18. Both workspaces should display the same pose there.
- **Real regression asset.** Git object `35a959b0:Examples/Samples/demo.glb` contains a 120-joint skin, six animations, and three NLA tracks with six strips in total. Extract a local test copy from history. Use the Blender export as the NLA fixture and a Unity export for the environment, lights, and color-management extensions documented by the Unity fork. [Historical asset](https://github.com/mos9527/Foundation/blob/35a959b0/Examples/Samples/demo.glb) · [Unity fork extensions](https://github.com/mos9527/Foundation-glTFast/blob/a6eae774e9ab91ff80c165dd5d784526bad4a6b2/README.md)
- **Historical code.** The final pre-removal editor at `d3946716` provides reference UI, gizmos, and scene import. Animation had already been removed in `bdc2ea1d`. Use `35a959b0` for NLA evaluation and `fc4faaea` for the graph-based skinning integration. [Previous editor](https://github.com/mos9527/Foundation/tree/d3946716/Editor) · [NLA evaluator](https://github.com/mos9527/Foundation/blob/35a959b0/Editor/Runtime/Animation.cpp) · [Skinning change](https://github.com/mos9527/Foundation/commit/fc4faaea)

## Preserved visual references

The three workspace captures and palette above are the locally available design exports. The progressive-camera focus state is represented by the interaction and acceptance checks above. Its Figma export was unavailable when the design was reviewed.

- **User references.** [Unity timeline](Design/References/unity-timeline.png) · [Camera inspector](Design/References/unity-camera-inspector.png) · [Blender render properties](Design/References/blender-render-properties.png) · [Viewport shading](Design/References/blender-viewport-shading.png) · [Shading spheres](Design/References/blender-shading-controls.png) · [Picking and gizmos](Design/References/blender-gizmos-and-picking.png) · [Command palette](Design/References/blender-command-palette.png)
- **Viewport artwork.** [Rendered robot](Design/Viewport/robot-rendered.png) · [Normals](Design/Viewport/robot-normals.png) · [Rig overlay](Design/Viewport/robot-rig.png)
