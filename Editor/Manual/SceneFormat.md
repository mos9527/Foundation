# Authoring Foundation scenes in JSON

[Editor manual](Guide.md) · [Scene jobs](SceneJobs.md) · [Batch mode and scene cooking](BatchMode.md) · [Nodes and components](Nodes.md)

A `.fndoc` file is an editable scene. A script or coding agent can create one with a JSON writer, import its source assets with `Editor --batchmode` and check that the scene loads with `SceneCooker`. Neither command needs a viewport.

For a working project, copy [Beacon](https://github.com/mos9527/Foundation/tree/dev/Editor/Manual/Examples/Beacon) from `Editor/Manual/Examples/Beacon` in the repository. Copy `Beacon.fndoc` and the entire `Assets` directory, including the `.meta` files. In Game, a diamond moves from left to right and back every two seconds. The attached Lua behaviour prints the side of the screen whenever it changes.

## Start with a small document

Create a folder containing `Stage.fndoc` and an empty `Assets/` directory. Write the following as UTF-8 JSON. It creates a parent, a point light and a perspective camera. Add geometry separately if you want a visible subject.

```json
{
  "format": "Foundation Scene",
  "version": 1,
  "assetFolder": "Assets",
  "settings": {"name": "Stage", "environment": [0.03, 0.04, 0.06]},
  "nodes": [
    {"id": 10, "name": "Rig"},
    {"id": 20, "name": "Key", "parent": 0, "position": [0, 2, 3]},
    {"id": 30, "name": "Camera", "position": [0, 0, 5]}
  ],
  "lights": [
    {"id": 40, "node": 1, "flags": 2, "color": [1, 1, 1], "power": 80}
  ],
  "cameras": [
    {"id": 50, "node": 2, "projection": 0, "fov": 0.85, "nearClip": 0.05, "farClip": 100}
  ]
}
```

Use the exact format string and numeric version above. `assetFolder` is relative to the document directory. A portable document can omit it and embed resources. Batch import requires a project with an existing source directory. Omitted sections and fields use reader defaults. Unknown keys may be ignored and disappear on save. Check spelling even when the cook succeeds.

## Three kinds of reference

The most common authoring mistake is using a valid number in the wrong place. In Stage, the light's `node: 1` refers to the second element of `nodes`. That node's persistent ID is `20`. Its `parent: 0` points at the first row, whose ID is `10`.

| Kind | Where it is used | Example |
| --- | --- | --- |
| Zero-based array index | `nodes[].parent`, `order`, camera and light `node`, mesh `node` and `skin`, instance `node`, `mesh` and `material`, resource table indices | `"parent": 0` means the first node. A root uses `-1` or omits the field. |
| Document ID | Top-level row `id`, component `owner`, reference field `value`, channel `nodeID`, strip `clipID`, Timeline sequence and binding IDs | `"owner": 10` attaches a component to Rig. A Node field with `"value": 20` refers to Key. |
| Project asset UUID or part key | `scriptAsset`, resource `asset`, model `part`, imported source metadata | Read these strings from the asset's adjacent `.meta` file after [batch import](BatchMode.md). |

Allocate a distinct positive integer ID for every row in `nodes`, `skins`, `materials`, `textures`, `meshes`, `instances`, `volumes`, `cameras`, `lights`, `clips`, `tracks` and `components`. Channels and strips take `documentID` from that same pool. Reserve a separate ID for each sequence and reuse it on the tracks and players that share it. `settings`, `order` and resource table entries do not need IDs.

Use small exact integers for new documents. The reader stores IDs as unsigned 64-bit integers and reserves zero and the two largest values. Preserve existing IDs with an integer-safe JSON parser. When extending a document, reserve IDs mentioned by missing bindings too. Reusing one can silently reconnect a deleted target.

## Hierarchy, transforms and rendering

- **Nodes** use local `position` and `scale` triples. `rotation` is a unit quaternion in `[x, y, z, w]` order. Identity is `[0, 0, 0, 1]`. A new node defaults to the origin, identity rotation, unit scale and visible. `tag` is an optional role string. `joint` marks a bone.
- **Order** is the list of active node indices. Each live node appears once, after its parent. Omit `order` when all rows are active and already parent-first. An explicit empty array activates no nodes. When editing an existing file, preserve inactive rows and their frozen transforms. Append new nodes to both `nodes` and an existing `order`.
- **Cameras and lights** attach through their own arrays. Set the node transform to position them. For perspective projection use `projection: 0` and a vertical `fov` in radians. The low byte of a light's `flags` selects directional (1), point (2), spot (3), disk (4) or rectangle (5). Preserve higher flag bits on existing lights.
- **Fisheye cameras** use `projection` 3 for equidistant or 5 for equisolid. Both take the full vertical `fov` in radians. For an equisolid lens of focal length `f` with active sensor height `h` in the same units, use `4 * asin(h / (4 * f))`. For horizontal sensor fit, divide the sensor width by the output aspect ratio to obtain `h`.
- **Lens previews** in Rasterizer and Realtime PT reproject a perspective view for Panini (`projection` 2) and both fisheyes. Fisheye previews widen the source view until its corner rays reach 85° from the optical axis. Wider lenses keep their original scale and show black outside the captured area. Progressive PT traces the lens directly and also supports panoramic cameras (`projection` 1).
- **Materials** hold factors and texture indices. `baseColorFactor` is RGBA, `emissiveFactor` is RGB. Omit unused texture slots on new materials. Slot index zero points to the first texture.
- **Material > Shader** offers Principled, Hair and Unlit. Choosing a shader preserves the material parameters, face culling and alpha mode. The menu and the **Alpha Mode** row below **Face culling** edit the same setting.
- **Unlit** uses base color plus emission in Raster. Depth testing and fog still apply. Path tracing uses Principled. glTF `KHR_materials_unlit` selects Unlit. The stored pairs (`shaderBlockID`, `unlit`) are Principled (0, 0), Hair (1, 0) and Unlit (0, 1). Other combinations display as **Custom** until you select a shader.
- **Alpha Mode** sets `alphaMode`. Raster multiplies base color alpha by texture alpha. Stochastic (`0`, default) samples coverage. Blended (`1`) attenuates the background. Additive (`2`) uses alpha as intensity and leaves background transmittance unchanged, even at alpha 1. Blended and Additive share the view's Forward reference or AVBOIT method. Fully opaque Blended materials use the opaque queue.
- **Discard** (`3`) keeps samples at or above `alphaCutoff` (default `0.5`) at full coverage. Holes reveal the next surface for depth, picking and raster shadows. glTF MASK and BLEND import as Discard and Blended.
- **Transmission** takes precedence over Alpha Mode. Discard can still cut holes in glass. Raster samples the lit opaque scene through a thin refracting surface. It cannot refract another transparent layer. Clicking selects the nearest covered surface, including glass, Blended and Additive materials.
- **Debug queues** filters Raster diagnostics by Opaque (including Stochastic and Discard), Transparency or Transmission. Click the funnel beside the viewport debug buttons to isolate a queue, Ctrl-click to combine queues, or choose **All queues**. The filter is local to the viewport and leaves the rendered view unchanged.
- **Material > Face culling** sets `cullMode` for opaque and transparent meshes in Raster, Progressive PT and Realtime PT. Use `0` for Back (default), `1` for None (double-sided), or `2` for Front. Both path tracers also apply this setting to secondary rays, shadows and mesh emission. Use None for closed glass that needs both entry and exit surfaces. Unchecking **Backface culling** only overrides the setting in Raster. glTF materials with `doubleSided` enabled import as None.
- **Texture UVs** are independent per slot. Replace the `Texture` suffix with `UV`: `"baseColorTexture":0,"baseColorUV":{"scale":[8,4],"rotation":0,"offset":[0.25,0]}`. The renderer scales UV0, rotates about the origin in radians, then adds the offset. Defaults are `[1,1]`, `0` and `[0,0]`. Edit these under **Material > Texture slots > UV transform**. glTF `KHR_texture_transform` uses the same order. Only `TEXCOORD_0` is supported for materials; `TEXCOORD_1` remains separate for lightmaps.
- **Geometry** needs an instance. A node alone has no surface. In Beacon, `instances[0]` draws `meshes[0]` with `materials[0]` on `nodes[1]`. The mesh's `resource: 0` selects `meshResources[0]`. A second rigid instance can reuse the mesh and material with another node, row ID and motion ID.

A linked mesh resource has `asset` and `part` strings. Keep the same pair on the mesh row. For a rigid glTF primitive the part is `mesh-UUID/primitive-UUID/0`. The last number is the skin's joint count for a skinned primitive. The [batch guide](BatchMode.md) shows how to derive the key. Texture rows use `imageResources` instead. Preserve the color-space choice and any embedded-image part key. Portable resources may contain a hexadecimal `data` payload. Let the Editor produce those payloads.

## Environment and APV sun

The document stores probe boxes and bake settings in `diffuseProbes` and lightmap settings in `lightmap`. The Editor saves the results under `Library/Baked/`. Each document has a local index there, such as `Tower.fndoc.bakes`, which selects the cached `.fapv` and `.flm` by content ID. Save As carries the active results to the new document. Copying or renaming only the JSON leaves the cache behind.

The Editor ignores old `file` and `sceneHash` entries in the JSON. Save once to drop them and rebake to populate the cache. Missing, invalid or stale results leave the affected lighting unbaked. The project can still open and cook. Cook a desktop scene after baking to distribute the lighting with the runtime scene.

The `settings` object stores `environmentSunMode` (0 Off, 1 Auto, 2 Manual). New scenes start in Auto. Documents without the field load with extraction off. Manual mode uses `environmentSunThreshold` in source RGB units and `environmentSunAngle` in degrees. An angle of zero fits the disk.

For Raster, `settings.mainLightSource` selects the **Main Light** for **Sun Only** shadows and fog in every view. Auto (0, default) takes the extracted HDRI sun if present, then the first visible directional in scene light order. Scene light (1) uses the persistent **light** ID in `settings.mainLightID`. HDRI Sun (2) requires sun extraction. An unavailable explicit selection leaves Sun Only without a direct fog light or a shadow caster until that light returns.

For APV, `probeSunSource` is 0 for Auto, 1 for a scene node or 2 for HDRI Sun. With a scene node, `probeSunNodeID` is its persistent node ID. With HDRI Sun, enable extraction and use `environmentAzimuth` to rotate the environment and sun together. Set `sunHalfArc` in the probe settings to a positive angle to bake relightable sunlight.

## Editor render settings

Save and Save As store one `render` object from the focused Edit viewport. Opening the document initializes all Edit viewports from that object. A split can still use a different renderer for comparison. Focus the view you want before saving. Play overrides, debug outputs, pause state, accumulated samples and live meter readings stay in the session.

The object is optional in version 1. When it is absent, both the editor and offline captures inherit the scene's `settings.sdrViewLUT`. Saved render settings take precedence.

`render.resolutionPercent` scales each axis from 25% to 200% and defaults to 100%. Values below 100% reduce preview resolution only. Above 100%, the rendered viewport, Render Image and offline captures supersample and filter linear color back to the requested output size. At 200%, the renderer processes four times the pixels. When FSR is enabled for the viewport, it runs at native resolution before downsampling.

For example, this document starts in Realtime PT with bloom enabled and keeps an eight-sample batch ready for Progressive PT.

```json
{
  "format": "Foundation Scene",
  "version": 1,
  "render": {
    "renderer": "rtpt",
    "ppt": {"ptSamplesPerPixel": 8},
    "postprocess": {"bloom": {"enableBloom": true, "threshold": 1.5}}
  }
}
```

Choose `ppt`, `rtpt` or `raster` for `renderer`. The path tracers share `pathTracing` settings such as bounce count. The `ppt`, `rtpt` and `raster` groups retain their own options even while inactive. The other groups are `fog`, `froxel`, `textures` and `postprocess`. The orbit lens belongs to `postprocess.orbitLens`. Scene camera lenses stay on the camera records. Cooking omits the Editor's `render` object.

In `render.raster`, `rasterLocalLightSamples` keeps its original field name. Under **All lights**, directional and local lights now share the selected 1 (default), 2 or 4 visibility samples per opaque shadow texel. A value of 0 selects tiled lighting. **Sun Only** bypasses this setting. `rasterLightSTBN` selects STBN (true by default) or PCG. Older `rasterLocalLightPeriod` values 1, 2 and 4 load as 1 spp. A period of 0 retains tiled lighting. If both fields are present, the sample count takes precedence.

`render.raster.rasterRelaxIterations` sets the number of spatial À-trous passes for Raster RELAX (2–8, default 2). Selecting any Raster lighting preset resets this value and the froxel history miss sample count to 2. Presets that use Raw or DIRECT alone skip RELAX. Path tracing keeps its own denoiser settings.

In **Render → Volumes**, `froxel.startDistance` (default `0`) and `range` are the near and far distances in metres along the view axis. Raising the start clips near fog and redistributes slices without moving the far boundary. Smaller `depthDistributionScale` values (default `32`) concentrate perspective slices near the start; orthographic views stay linear.

`budgetMiB` (default `384`) limits each view's fog textures, including both history slots. Hover **Effective grid** to see the actual tile width, Z scale, number of 3D fields and memory before aliasing. `depthCull` skips lighting hidden behind opaque geometry without reducing the allocation.

`depthCull`, `temporal` and `cubic` default to true. `historyWeight` caps the previous frame's contribution (default `0.9`). `historyMissSamples` sets the total lighting samples per occupied cell on a miss (1–4, default 2). A hit uses one sample.

**Fog lights** (`render.froxel.rasterLights`) controls direct lighting in the Raster fog grid independently of surface shadow settings. Ambient light, APV and volume emission are preserved.

- **All lights** (0) evaluates every analytic light.
- **Light sampler** (1, default) keeps every directional light and samples one local light per fog sample. It weights the result by the inverse selection probability. Disabling fog history or setting its weight to zero restores full sampling.
- **Sun Only** (2) keeps only the scene's **Main Light** for direct fog lighting.

**Spatial proposal** (`render.raster.rasterLightSampler`) is shared by the fog Light sampler and surface direct lighting. **Light BVH** (default) uses the fog sample position, light power, bounds and emission cones. **Uniform** gives each local light equal probability and also serves as the fallback when the tree is unavailable. The fog grid uses its own history. Surface NEE-AT feedback does not enter fog light selection.

## Components and Lua

A component row contains its own `id`, the owning node's ID, a case-sensitive `type` and an optional `fields` array. Each field has a unique name within that component. These two rows can be added to Stage as its top-level `components` array to create a dynamic box on Rig. A collider supplies a physics shape. It does not draw a mesh.

```json
[
  {"id": 60, "owner": 10, "type": "BoxCollider", "fields": [
    {"name": "width", "type": "number", "value": 1},
    {"name": "height", "type": "number", "value": 1},
    {"name": "depth", "type": "number", "value": 1},
    {"name": "is_trigger", "type": "boolean", "value": false}
  ]},
  {"id": 61, "owner": 10, "type": "RigidBody", "fields": [
    {"name": "motion", "type": "string", "value": "dynamic"}
  ]}
]
```

| Field type | JSON value |
| --- | --- |
| `boolean`, `number`, `string` | A JSON boolean, finite number or string |
| `Node`, `Light`, `Mesh`, `Clip` | The referenced row's document ID. Use `0` for unbound. A Light field takes the light record ID, not its node ID. |

Use one component of each type per owner, except that multiple `LuaBehaviour` attachments are allowed. Use one collider per node. Put the collider and dynamic RigidBody on the same node.

For an `AudioPlayer`, supply a string field `clip` with the WAV sidecar UUID (or an empty string for unbound), number fields `volume` (0 to 1) and `pitch` (0.25 to 4), and boolean fields `loop` and `play_on_start`. The cooker resolves and embeds the WAV. See [Audio Player controls](Lua.md#audio-players).

For a linked `LuaBehaviour`, put the script's asset UUID in `scriptAsset` and its source-relative name in `scriptName`. Write the attachment's saved fields explicitly to match the [Lua declarations](Behaviours.md). Batch mode compiles source for syntax. It does not instantiate the behaviour or populate this array.

In Beacon, component `92` runs `Watch.lua` on **Director**. The behaviour finds the Timeline on `self.node` (10) and reads its `subject` Node field (20) to track **Beacon**. The script asset UUID identifies the code. Neither of the two numeric node IDs identifies a file.

## Follow Beacon's animation

| Record | Fields to follow |
| --- | --- |
| Clip `80` | `start` and `end` are seconds. Channel `documentID: 81` addresses node ID `20`. |
| Channel `81` | `path: 0` translates the node. `interpolation: 1` linearly interpolates the keys at 0, 1 and 2 seconds. Each value has four numbers, including the unused fourth component for translation. |
| Track `82` | `sequence: 90` groups the track with its player. Strip `documentID: 83` refers to `clipID: 80`. Its `start` and `end` locate it on the sequence. `clipStart` and `clipEnd` select the source interval. |
| Timeline component `91` | The `player` object names sequence `90`, enables `autoplay` and `loop`, and uses positive `speed: 1`. The owner is Director. The clip animates Beacon. |

For inline channels, `path` is translation (0), quaternion rotation (1), scale (2) or shape weights (3). `interpolation` is step (0), linear (1) or cubic (2). Supply sorted, nonempty `times` and one four-number value per time for step or linear. Cubic needs three values per time in incoming tangent, value, outgoing tangent order.

A node's optional `shapeKeys` list stores a `name`, imported `initial` value and authored `weight` per target in mesh order. For a weight channel, each value or tangent uses one four-number array per group of four consecutive keys. Pad the final group with zeroes. For example, a five-key linear clip uses two arrays per time and a five-key cubic clip uses six. Live weights and Play overrides are transient.

The reader accepts `nodeID` or a zero-based `node` on a channel and `clipID` or a zero-based `clip` on a strip. Supply just one form. Saving can convert inline channels to `node` indices. Linked takes can store `binding` metadata and `nodeID` without inline keys. Keep the project's asset catalog with those takes.

For an existing rig, preserve `skins[].joints` and `inverseBind` in matching order. An Armature's `root` field is a Node ID. The Animator's `mixer` contains a preorder `tree`, ordered `layers` and an `ik` list. IK uses node IDs in `joint`, `target` and `pole`. A pole of zero selects automatic bending. Axis zero selects two-bone IK. Axes 1 through 6 aim along +X, −X, +Y, −Y, +Z and −Z respectively. See [Animation and IK](Animation.md) for the solve order.

## Edit an existing scene safely

1. Save or close the interactive Editor before replacing its on-disk document. Work on a copy and preserve the original asset directory layout.
2. Find rows by ID. Change only the intended fields. If you reorder arrays, remap every dependent index, including inline channel indices. Preserving array order is usually easier.
3. Write UTF-8 JSON with finite numbers and unique keys. Use a temporary file beside the document and replace it after checking the result.
4. Run [batch import and a full scene cook](BatchMode.md). Test Play for behaviour callbacks and animated poses. Compare IDs, bindings and sampled values after a save and reopen. The writer may expand defaults, change float formatting and convert references.

For the exact field names, see the [record definitions](https://github.com/mos9527/Foundation/blob/dev/Editor/DocumentTransfer.hpp), [JSON reader and writer](https://github.com/mos9527/Foundation/blob/dev/Editor/DocumentJSON.cpp) and [scene validation](https://github.com/mos9527/Foundation/blob/dev/Editor/DocumentFile.cpp).
