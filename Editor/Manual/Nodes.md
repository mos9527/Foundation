# Nodes, components and assets

[Editor manual](Guide.md) · [Write a behaviour](Behaviours.md) · [Build an Editor tool](Packages.md)

A **node** is a place in the scene hierarchy. Its parent determines how a local transform becomes a world transform. A **component** gives a node data or behaviour. A **reference** connects two records without changing the hierarchy.

## Follow one reference

In the [Marble Course](Guide.md), select **Board** and look at the `marble` field on `MarbleController.lua`. The owner is Board. The target is Marble. Moving Board does not move Marble through this reference. Parenting would give them a spatial relationship.

| Node | Attached data | Role during Play |
| --- | --- | --- |
| Board | BoxCollider, MarbleController.lua | Supports the ball and sends velocity commands to the referenced body |
| Marble | SphereCollider, RigidBody, Audio Player, MarbleImpact.lua | Jolt moves the ball. Contact events play a short impact sound. |
| Finish pad | BoxCollider with `is_trigger`, Audio Player, FinishZone.lua | Plays a double-click the first time the marble enters after each reset. |
| Course camera | Scene camera | Supplies the initial Game view in this scene |

### Pick a target without losing the owner

1. Leave **Board** selected. Click its `marble` field and type part of a name. Click a row or press Enter for the first match. The number beside the name distinguishes duplicates.
2. Alternatively, click the eyedropper, then click the ball in the viewport. The field receives the target while Board stays selected. Temporary rings let you pick joints and empty transforms that have no visible surface.
3. A missed click leaves the picker armed. Press Escape, right-click or click the eyedropper again to cancel. Some fields restrict the candidates. A two-bone tip, for example, needs two joint ancestors.

**Unbound** means the field has no target. **Missing** means it still contains an ID that no longer resolves. Undo a deletion or pick a replacement. Renaming a node does not change its ID. A stored ID is meaningful within its own document. A row number or a display name is a poor substitute for it.

## Add a sound to a node

1. Drop a WAV file into the Editor or import it from **Assets**. Filter by **Audio** to see available clips.
2. Select the node, then choose **Properties → Object → Components → Add Component → Audio Player**. Pick a WAV from the clip list or drag it from Assets onto the clip field.
3. Use **Play**, **Pause** and **Stop** to preview it. Leaving the component stops the preview. Set volume, pitch and loop, then enable **Play on start** for automatic playback or [trigger it from Lua](Lua.md#audio-players).

Each node can have one player. Playback is non-spatial. Use short sound effects since each distinct clip is decoded into memory. Project documents refer to the WAV by its asset ID, and cooked scenes embed the WAV data.

## Import and place a model

Drop a GLB or glTF into the project. **Assets** shows the source and its parts. To create scene nodes, drag the model from Assets into the viewport or choose **Add to scene**. **File → Append scene** combines import and placement. A second placement gives you a second hierarchy with its own references.

Choose **View → Move to View** to move the active object's pivot to the focused camera without changing rotation or scale. Other selected objects move with it. In **Object → Visibility**, enable **Keep rotation** to switch **Align Selected to View** to **Move to View**.

For a glTF with external buffers or images, keep the referenced files in their relative locations. If a model appears in Assets but the viewport is empty, check Hierarchy for a placement first. If the placement exists, select it and press **F** to frame it.

| Project entry | What it holds | What to keep |
| --- | --- | --- |
| `Playground.fndoc` | Editable scene, transforms, components, track data and bindings | Save and version it |
| `Assets/` | Imported sources, scripts and their `.meta` identities | Keep source files and matching metadata together |
| `Library/PCVK-v4/` | Imported products for the current target | Rebuilt on demand |
| `Library/Baked/` | Local APV and lightmap results, indexed per scene | Rebake after clearing the cache or checking out a fresh copy |

These are the default folder names. An existing document can name a different source folder. For a portable runtime scene, use **File → Cook Desktop Scene**. The cook includes the current edits and attached behaviour sources. The command-line equivalent `SceneCooker Playground.fndoc Playground.fscn` reads the saved document. Keep the editable project for future authoring.

To build the same structure from a script, follow the [JSON scene format](SceneFormat.md) and [batch workflow](BatchMode.md). The Beacon example links a model and a Lua script using the metadata generated during import.

## Choose a component

Select a node and open **Properties → Object → Components → Add Component**.

| Component | Where it belongs | Important constraint |
| --- | --- | --- |
| BoxCollider or SphereCollider | The node whose shape should interact with physics | One collider per node. A collider alone is static. A sphere requires uniform scale. |
| RigidBody | The node with the collider | Set motion to `dynamic` for a simulated body. A dynamic body needs a collider on that node. |
| Lua Behaviour | The node that owns one script instance | Multiple attachments can use the same source and keep independent fields |
| Timeline | A node that should own a sequence clock | Several players can share a sequence and use different bindings |
| Reflection Probe | A room or another area with distinctive reflections | Fit the box to the walls and place the capture origin in free space. One probe can serve the room without an irradiance volume. |
| Probe Volume | An area that needs baked diffuse lighting or finer detail | Set the local detail range, then bake the scene. |
| Animator | The root responsible for a character's motion | A rig can drive several skinned meshes |
| Armature | A skinned mesh node | The selected root must provide a compatible joint hierarchy |

The [animation guide](Animation.md) explains how to trace a pose from the player to the mesh. For a gameplay script, start with [the speed probe](Behaviours.md).

## Bake a reflection probe

Choose **Reflection Probe** in the hierarchy's add menu, or attach the component to an existing node. The selected probe's box and capture point appear in both **APV** and **Lightmap** modes. In Lightmap mode, **View → Reflection probe bounds** also shows unselected probes.

To fit a room, select its meshes or their parent, then Ctrl-click the probe last in the hierarchy and choose **Fit selection**. **Fit scene** includes all visible meshes. Both adjust **Box center** and **Box size** along the probe's axes, leaving room for **Blend distance** without moving the node or capture point. Use **Capture offset** to place the capture point in free space. In an overlap the smaller box takes priority.

Pause playback and choose **Bake reflection** in the Object inspector. The bake uses the current lighting and static contributors. The default is 1,024 samples per texel. Lower it for placement previews or raise it for a polished surface in a dim interior. Save the document to keep the capture. Moving the capture origin requires a rebake. You can resize the box and adjust its blend distance after baking.

Expand **Capture preview** to see all six directions before box projection, blending and APV normalization. **GGX mip** starts at the sharp capture. Increase it to inspect progressively rougher reflections. With an HDRI active, **Environment → Environment light → Prefiltered sky preview** shows the same controls for the sky. **Exposure** changes only the preview.

**APV normalization** defaults to **Attenuate only**, which can darken the capture where an irradiance volume finds less light. **Time of day** also permits brightening up to 4×. Select **Off** for a fixed emissive or when you want the original brightness. The position of captured sun patches stays fixed as lighting changes.

## Choose the main light for Raster

Choose **Main Light** in **Raster lighting** or **Environment light**. Both controls edit the same scene setting. **Auto** uses an extracted HDRI sun when available, then the first visible directional light in scene light order. You can select a specific directional light or choose **HDRI Sun** to enable extraction. If the chosen light is hidden, missing or undetected, the editor keeps your choice and shows a warning.

With **Shadow preset → Sun Only** (including Low), the main light can cast shadows when **Cast shadows** is enabled. Other lights still illuminate surfaces. **Fog lights → Sun Only** limits direct fog lighting to the main light and retains ambient, APV and emission. APV has a separate **Sun source** for baked lighting.

## Relight a sun with APV

In **APV → Scene bake settings**, enable **Precompute Radiance Transfer (PRT)**. Choose **Sun source** and set **Sun half arc** above zero before baking. The five samples span the chosen angle on either side of the current direction. A zero half arc keeps bounced sunlight fixed.

- **Auto** uses a single directional light that contributes to baked GI. In a scene without directional nodes it can use the extracted HDRI sun.
- Pick a **Scene node** to track one visible directional light. Other contributing lights stay fixed. Select the node and drag its mint handle along the baked arc.
- **HDRI Sun** uses the bright disk in the environment and enables **Sun extraction** if needed. The derived light lives outside the hierarchy. Any authored directional lights still illuminate the scene. To avoid counting the same sun twice, disable an authored copy before baking.

For an HDRI, set **Environment → Sun extraction** to **Auto** for a single bright disk above the horizon. **Manual** exposes a threshold in source RGB units and an angular diameter override in degrees. Zero degrees uses the measured diameter. If the source lacks a compact disk, the editor keeps the full sky. Path tracing and the visible background always use the full panorama.

After baking an HDRI arc, open the APV settings or Environment inspector to show a dial in the lower right of the APV viewport. Drag the mint handle or change **HDRI azimuth** to turn the sky and sun at constant elevation. Outside the baked range, direct lighting follows the HDRI while bounced sunlight uses the nearest endpoint. Bake again after changing the tracked source or to recenter the arc.

## Inspect baked diffuse lighting

Select a mesh object and expand **Baked lighting → APV mesh topology**. The inspector shows component counts per mesh and material slot, even after reopening the project. These are the current LOD 0 mesh properties. Rebake after changing geometry or face culling to update probe placement.

APV welds coincident mesh positions across UV and normal seams. **Closed** shells contribute to the inside test. **Inverted** shells use reversed orientation during placement and receiver guiding. **Open** and **Ambiguous** components still block rays. With two-sided materials they receive lighting from either side and cast no inside votes. With one-sided materials their backfaces cast half votes. Only closed shells can supply an exit direction for a probe inside a solid.

Boundary edges indicate openings. Inconsistent winding, edges shared by more than two triangles, zero-volume closed shells and collapsed triangles indicate ambiguous geometry. Analysis runs separately for each rigid mesh resource. Parts split across different resources can therefore appear open. The editor excludes deformable meshes and curves from APV baking.

Open **APV** at the bottom right of a raster viewport to adjust the current preview. **Lit**, **Irradiance** and **Bake Only** each keep their own exposure in that viewport. **Lit preview** adds an offset after camera metering. The other two views use their own exposure independently of the camera.

**Probe Volume** boxes set coverage and detail for one world-aligned grid. In **Render → Diffuse probes…**, set **Base spacing** for the whole scene. Fit a broad box around the receivers. Set its **Minimum detail** to **Base** and its **Maximum detail** to **3x**. Add a smaller box around a doorway or stairwell and set both limits to **9x** to force the finest cells there. At 2 m base spacing, the two finer spacings are about 67 cm and 22 cm.

Each visible box follows its owner and parents. A box requests whole intersecting cells. In overlaps the finest minimum and finest maximum win independently. Each covered cell gets its minimum detail. Local geometry, visibility and lighting determine further splits up to its maximum. The grid dimensions span all boxes. Adjacent cells share corner probes. The file size depends on the selected lighting data and the final layout. If it exceeds 1 GiB, increase spacing or reduce coverage or local detail. Empty gaps use environment lighting. The inspector lists covered cells, base tiles and probe counts.

Choose **Bake scene** after editing boxes, changing visibility or adjusting spacing. The editor reads FAPV v15 only. Rebake older fields and recook any scenes that embed them. The existing field stays in place until the replacement is ready. Save the scene to cache the result under `Library/Baked/`. Clearing the result and saving removes that scene's selection. Explicit **Save…** and **Load…** still work with standalone probe files.

Adaptive bakes test disputed corners along shared faces. They also store visibility from nearby surfaces when all eight octant centers miss a valid shared probe. **Shared face visibility** applies both corrections by default. Rebake older fields to add the surface tests. Switch it off in the **APV** menu to compare the same field using its original octants. **Exact visibility (RT)** bypasses the baked masks.

In **Diffuse probes**, **APV noise radius** controls how far opaque **Lit** samples may move along the surface. The default is 0.04 m. Set it to zero to disable noise. TAA or FSR averages samples over time. Without temporal reconstruction the pattern stays fixed. Reduce the radius if occlusion edges look too soft. Exact RT and diagnostic views keep their original sample positions.

Enable **Occupancy** in **Diffuse probes** to see translucent blocks from the last bake. **Base tiles** shows the full footprint of each allocated tile. The color runs from blue for one occupied base cell to cyan for all 27. **3x** (orange) and **9x** (green) show individual refinement bricks. Use **3x + 9x** to check nesting. Reduce **Opacity** or **Draw distance** to inspect overlapping layers. **Brick grid** draws the finer intervals within the blocks.

Enable **Probe spheres** in **Diffuse probes** and choose **Irradiance** for **Sphere color**. Use **Sphere exposure** to brighten the spheres across all viewports. The surface, diagnostic colors and outlines stay unchanged. The **Diffuse probes** panel also shows the active viewport's exposure control.

Preview sliders range from -12 to +12 EV. Ctrl-click to enter a value or right-click to reset to 0 EV. These adjustments leave the bake, camera settings, Play and still renders unchanged.

Select any **Probe Volume** after baking in the hierarchy and expand **Baked irradiance preview** in the Object inspector. Choose a **View**, select **X**, **Y** or **Z** as the slice axis and drag **Slice** to move through the data. The inspector remembers separate exposure values for **Irradiance** and **SH atlas**.

- **Irradiance** shows the scene field's diffuse lighting before material color. Use the six signed axis buttons to choose a world-space surface normal. Click a point to see the nearest base probe's world position and directional lighting. A red marker identifies an invalid probe.
- **SH atlas** shows physical texture coordinates. Choose a spherical harmonic coefficient and color channel. Mid-gray represents zero for signed coefficients. Hover to identify a tile, brick and probe. Areas outside the field's tiles are transparent.
- **Visibility** shows how many of the eight corners can contribute. Select the base grid or a brick and hover to read the mask. Bit 0 is the low X, Y, Z corner. Adding 1, 2 or 4 selects high X, Y or Z respectively.
