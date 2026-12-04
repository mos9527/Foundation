# Foundation Editor runtime plan

Build toward an editable Example that someone can open, change, play, and run in a standalone desktop Player. Native Undo/Redo and the Tri-Light authoring package provide the editing side. The first runtime milestone is a scripted light cue shared by Editor Play and the Player. Timeline follows as a consumer of those services.

## Phase 1 — Native document editing and Undo/Redo

**First patch.** Move a light with the existing transform gizmo. Show the movement in every viewport during the drag. On release, add one **Move Light** entry to the document's history. Undo and Redo must reproduce the two authored transforms. Escape must cancel the drag. This exercises a real editing path before migrating the rest of the Editor.

The native Editor now tracks authored edits separately from the frame loop's pose updates. Playing or scrubbing an animation leaves the saved checkpoint intact. A `.fndoc` stores authored records, persistent IDs, and one copy of each shared mesh or texture payload. Legacy binary version 2 added an optional node tag. Binary version 1 files open with empty tags. Save As creates an editable document from an imported scene. Reopening it starts a fresh history. [Document history](Document.cpp) · [Save and Open](DocumentFile.cpp)

| Command | Windows and Linux | macOS |
| --- | --- | --- |
| Undo | Ctrl+Z | Cmd+Z |
| Redo | Ctrl+Shift+Z or Ctrl+Y | Cmd+Shift+Z |
| Save | Ctrl+S | Cmd+S |
| Save As | Ctrl+Shift+S | Cmd+Shift+S |

The Edit menu and F3 palette show the next action by name, such as **Undo Move Light**. Escape cancels a live edit. Text fields keep their own editing shortcuts. [Editor commands](DocumentEditor.cpp)

### Implementation order

1. **Document identity and transactions.** Give authored objects, components, and editable sequence items persistent IDs. Keep each document's undo stack, redo cursor, and saved-state checkpoint together. A transaction records the affected fields or records, their previous and resulting values, and any ordering or references needed to restore them. Validation failure or cancellation restores the starting state. Committing a no-op preserves Redo. A new edit after Undo discards the abandoned redo branch. Mark the document clean only when its current state matches the saved checkpoint.
2. **Continuous and compound edits.** Implement begin, preview, commit, and cancel for a gesture. Use them for the gizmo and Inspector sliders. Apply a material preset as one transaction across all affected fields. Put scene-camera and light edits through the same API. Keep viewport navigation, pane settings, selection, and the preview playhead in workspace state. [Material presets](MaterialPresets.cpp) · [Timeline controls](Timeline.cpp)
3. **Structural edits and resource lifetime.** Migrate add, delete, reparent, append, and volume rebake. A reparent records sibling order, local transform, and animation offsets together. Undoing a deletion restores the subtree's original IDs, camera and mesh attachments, channels, and bindings. Store references to immutable CPU asset versions and retain them while history needs them. The renderer can retire and reacquire GPU resources through its normal path. Release retained versions when history entries are discarded. [Hierarchy](Hierarchy.cpp) · [Scene operations](Scene.cpp)
4. **Async publication.** Stage an append or rebake before committing it. Publish one transaction on success. Check the destination document, target ID, and operation generation at publication so late work cannot overwrite a newer edit or resurrect a deleted object. A cancelled or failed load leaves history and Redo intact. Opening another document switches history with the document. [Import and publication](AssetLoad.cpp)
5. **Editor commands, notifications, and save.** Register Undo and Redo once for the Edit menu, keyboard, and F3 palette. Show the action label, such as **Undo Move Light**, and respect text-field focus. Publish a change notification with the affected IDs, fields, and origin (edit, undo, or redo). Use that to update interested views. Integrate the checkpoint with a minimal versioned authored-scene Save/Open path. Advance it after a successful save. Persist authored IDs, values, and asset references so reopening reconstructs the scene with a fresh history.

### Phase 1 acceptance

- Drag a light through several frames, cancel once, then complete a second drag. Check the starting and ending transforms, one history entry, and both viewports. Dragging back to the original value adds no entry.
- Apply a material preset, Undo, and Redo. Compare every changed field. Undo again, make a different edit, and verify that Redo clears.
- Save a scene containing an animated parent, a light, and a mesh. Delete the parent, then Undo. Check IDs, hierarchy order, animation bindings, rendered contents, and the clean indicator. Reopen the saved file and check the same authored state. A failed save preserves the previous checkpoint.
- Undo a successful append or rebake. Also try cancellation and completion after the target is removed. Check history, restored content, and eventual GPU resource retirement.

The hierarchy supports modifier-key multiselect. Its eye and the Inspector’s visibility checkbox edit selected scene objects in one Undo step. Viewport eyes control the workspace panes. [Hierarchy selection and visibility](PLAN.md#hierarchy-selection-and-visibility)

## Phase 2 — Lua integration, Timeline, and the Player

**First patch.** Open a Lua package from the Editor, register a command that changes a selected light through a document transaction, then undo it with the native Edit menu. A Lua error midway through the edit must leave the document untouched and report the package, source location, and error in the Editor console. The history entry stores data and remains usable after the package is reloaded.

### Using Lua packages

The Editor loads the bundled Tri-Light package at startup. To switch packages, choose an entry `.lua` file through **File → Open Lua package**, drag it into the Editor, or pass its path on the command line. The Editor hosts one active package. **File → Reload Lua package** evaluates its source and modules in a fresh Lua 5.5.1 VM. Registrations switch together after a successful load. Reload preserves open panels by ID and preserves document history. A module such as `require("lighting.units")` resolves to `lighting/units.lua` under the entry directory. Lua `print` output and errors appear in **Window → Console**.

Choose **Add → Tri-Light Rig** from the menu bar or a Hierarchy or viewport context menu. The same command is available from F3 and **Window → Tri-Light**. The command places a rig at the selected object's world pivot, or the world origin with an empty selection. It selects the rig so the transform gizmo moves all three rectangular lights together. Select a child to adjust one light with the gizmo or Inspector. Each lamp initially faces the rig center. The colored guides continue to connect each lamp to the rig's pivot as you edit. Rotation remains under the artist's control. Toggle **Lua gizmos** in the viewport overlay menu to hide the guides. Saved lights render with any package active. [Tri-Light source](Data/Packages/TriLight/editor.lua)

Select the rig root to open **Object → Three-Point Lighting**. Each new rig stores its own **Cue time (s)** and key, fill, and rim light bindings. The three light pickers can point to any light in the document. The power controls and colored guides follow those bindings through renames and reparenting. A deleted light appears as missing in its picker. Undo the deletion or choose a replacement. With a playable animation, **Preview lighting cue** seeks to the rig's cue time (initially 1.5 seconds) and starts playback. Older tag-only rigs retain their child controls and original preview cue.

**Distance** moves the bound lights together. It measures the world-space distance from the rig pivot to the farthest lamp, so each lamp keeps its direction and its share of the spacing. Dragging previews the light positions and guides. Release commits one Undo entry and Escape cancels the drag. The slider reads the scene positions directly, including on older tag-only rigs.

**Intensity scale** multiplies each bound lamp’s authored power. At 0× the lamps go dark and at 1× they return to their individual power settings. **Type** changes all bound lamps together. **Size (half extents)** edits local X and Y radii for disks and half-width and half-height for rectangles. Only area lamps participate in size edits. Switching between disk and rectangle preserves their dimensions. Each group edit uses one Undo entry. Version 4 documents save the intensity multiplier. Earlier documents open at 1×.

| Package API | What the host provides |
| --- | --- |
| `editor.command(id, title, function(ctx) … end)` | An action registered at load time and searchable in F3. Pass an optional fourth argument such as `{add_menu = "Tri-Light Rig"}` to list the same command in Add. `ctx.selection:component("Light")` returns a checked light reference or `nil`. |
| `ctx.document:edit(label, function(tx) … end)` | Staged reads and writes through `tx:get(light, "power")` and `tx:set(light, "power", value)`. Each changed edit creates one native history entry when the command succeeds. An uncaught command error discards all its staged edits. |
| `editor.panel(id, title, function(ctx, ui) … end)` | A native dockable window listed under Window. Each draw describes its contents with `ui:text(text)` and `ui:command(id)`. `light:get("power")` reads the current value. The Editor renders the controls and dispatches a clicked command after the draw callback returns. |
| `editor.inspector(id, {tag = tag, title = title}, function(ctx, ui) … end)` | A searchable Object section for the selected node with this saved tag. The callback can describe text, command buttons, and bound properties. `ctx.object:child_with_tag(tag)` returns the first direct child with that tag in document order, or `nil`. Use `node:component("Light")` to get its light. |
| `ui:property(label, light, "power")` | A native power control in an inspector section or dockable panel. It edits the referenced light through the same widget and history gesture as the built-in Light section. The light owns the saved value. |
| `ui:property(label, lights, field)` | Pass an array of checked light references and one of `"intensity_scale"`, `"type"`, or `"size"` for a native group control. Mixed values are indicated, and duplicate references affect a light once. |
| `ui:distance_slider(label, pivot, targets, min, max)` | A logarithmic slider for a group of scene objects or lights. The package supplies the pivot object, an array of targets and positive bounds in scene units. Repeated targets move once. |
| `ctx.services:find("timeline.transport", 1)` | Returns the active document's native preview transport for the duration of this callback. Unknown services, unsupported versions, an empty playback range, and still-image rendering return `nil`. |

Read the preview time in seconds with `transport:time()`. In a command, `seek(seconds)` clamps the time and pauses, `play()` starts playback, and `pause()` leaves the current time in place. Calls within a command see its pending transport changes. A successful command publishes them to the workspace, and a failed command discards them. These operations leave document history and the saved checkpoint intact.

| Scene and viewport API | What the host provides |
| --- | --- |
| `tx:create_node{ name, tag, position, aim_at, light, children }` | Creates a native subtree in the active edit. Only `name` is required. Position and optional aim target are in the parent's coordinates. Local −Z points at the target on creation. A light descriptor takes a type (`directional`, `point`, `spot`, `disk`, or `rect`), an optional linear RGB color and optional nonnegative power. The last created root becomes selected when the command succeeds. |
| `ctx.selection:position()`, `ctx.document:nodes(tag)` | Read the selected world pivot or `nil`, or find live nodes by their saved tag. Each match contains its tag, visibility, evaluated world position and pivot, and the same fields for its parent when present. |
| `editor.gizmo(id, function(ctx, g) … end)` | Calls a read-only provider once per frame with visible scene views and Lua gizmos enabled. `g:polyline({p1, p2, …}, {r, g, b, a})` draws connected world-space segments in each view using its camera and depth fade. Coordinates are XYZ arrays and RGBA is in [0, 1]. A failed provider drops its output and logs a traceback once. Reload the package to enable it again. |

Lua describes panel and inspector contents. The Editor owns docking, widget lifetime, keyboard focus, command access through F3, and undoable edits. A clipped canvas with pointer input would support graphical tools. Package entry files are trusted local code and callbacks run synchronously on the Editor thread.

### Authored Lua components

Declare a component at package load. Use a package-qualified type name. Each node can own one instance of each type. A declaration supplies the field names and types for new instances. Existing instances retain the fields and types they were saved with, including when their package is absent.

```lua
local foundation = require("foundation")
foundation.component("demo.cue", {seconds = "number", lamp = "Light"})

-- Inside a command with a light selected
ctx.document:edit("Create lighting cue", function(tx)
    local root = tx:create_node{name = "Lighting cue"}
    local cue = tx:add_component(root, "demo.cue")
    tx:set(cue, "seconds", 1.5)
    tx:set(cue, "lamp", ctx.selection:component("Light"))
end)
```

Read an instance with `ctx.object:component("demo.cue")` or `ctx.selection:component("demo.cue")`. Use `cue:get("seconds")` to read it and `ui:property("Cue time (s)", cue, "seconds")` to draw an undoable control. A transaction can read its staged values through `tx:get`. Creating a subtree and binding its new lights in that same transaction produces one Undo entry. [Tri-Light example](Data/Packages/TriLight/editor.lua)

| Field type | Initial value | Inspector control |
| --- | --- | --- |
| `boolean`, `number`, `string` | False, zero, or empty text. Numbers must be finite and text must be NUL-free. | Checkbox, numeric drag, or text input |
| `Node`, `Light` | Unbound | Picker for live objects or lights |
| `Mesh`, `Clip` | Unbound | Picker for meshes or animation clips in this document |

Pass a checked handle to `tx:set` to bind a target, or `nil` to clear it. Get a scene asset with `ctx.document:asset("Clip", 1)`. Indices start at one. The binding stores its persistent ID, and `asset:index()` gives its current index. A tagged node snapshot from `ctx.document:nodes(tag)` also carries a callback-scoped `object` handle. A bound light's `light:node()` returns its evaluated node snapshot once the light has been published.

Reading a missing or unbound target returns `nil, diagnostic`. The diagnostic identifies the component type, field, owning node ID, and expected target type. Binary version 3 `.fndoc` files store component instances and typed references independently of Lua. Opening versions 1 and 2 yields no script components. Appending a document remaps its internal references to the new copies. [Document codec](Document.cpp) · [Package tests](Tests/ScriptPackage.cpp)

### Testing Lua in the Console

Open **Window → Console**, enter an expression such as `6 * 7`, and press Enter or click **Run Lua**. Shift+Enter inserts a newline, and you can paste a complete Lua block. The Console displays returned values, `print(...)` output, and diagnostics. A failed submission stays in the input field for correction.

The scope dropdown to the left of the input starts on **Anonymous**. Its globals last for the Editor session and survive package reloads. Choose the loaded package (for example **TriLight**) to evaluate with that package's globals and local modules. Reloading the selected package resets its VM. Opening a different package returns the picker to Anonymous. Console output identifies the scope.

Both scopes receive a fresh local `ctx` for each submission, with the current document, selection, and preview services. For example, select a light and evaluate `ctx.selection:component("Light"):get("power")`. Use `ctx.document:edit(...)` for undoable writes. An uncaught error discards the submission's staged document and transport changes.

### Public boundaries

| Owner | Initial surface | First consumer |
| --- | --- | --- |
| Native `foundation` module | Component and asset schemas, typed references, explicit world context, property bindings, fixed ticks, and scoped output layers. Expose whole-clip pose sampling, named input actions, and Jolt raycasts and impulses on checked body references. | A Lua component binds a sequence to a light and an actor. Native code samples channels, propagates transforms, skins meshes, and publishes one world pose for the visible views. |
| Native `foundation.editor` module | Document transactions, command and panel registration, selection, schema-based property controls, undoable edits, a clipped canvas with pointer input, and a preview world. | The Timeline window draws strips, previews a drag, and commits its result as one edit. |
| Lua `timeline` package | Sequence and player types, binding slots, track registration, transport, strip ordering and blending policy, marker delivery, and the Editor panel. | An animation track and a custom `Light.power` track run in both hosts. The Player loads the runtime portion of the package. |

For example, the package can move a strip through the same history used by the native gizmo. Authored sequence times are in seconds. The panel handles frame display and snapping.

```lua
doc:edit("Move timeline strip", function(tx)
    tx:set(strip_id, "start", new_start_seconds)
end)
```

### Editor Play and standalone Player

Choose the **Play** workspace tab or press **F5** to run the current scene in the central viewport. The Game view uses the first authored camera, falling back to the focused viewport’s framing in a camera-free scene. Select an object in Hierarchy to edit its live transform, camera, light, material or visibility in Properties. On the Marble Course, select **Course camera** and change **Object → Transform → Position** to reframe the running game. In Rendering and Animation you can also move the camera with the viewport gizmo. Paused edits appear at the current tick. Rigid bodies support world position and rotation with their existing collider shape and velocity. Stop discards these edits and restores the pre-Play camera and renderer settings. Asset imports and hierarchy changes are authoring operations.

The Game viewport has its own camera, renderer, debug view and resolution controls. **Render** holds the current simulation tick while it captures a still, then restores playback to its previous running or paused state.

Switch to **Rendering** or **Animation** to navigate with their own cameras, pick moving objects and inspect their world transforms. The animation timeline follows the runtime sample. Pause, Step and Resume work from all three tabs. Game actions receive keys only while the Game viewport has focus. **Shift+F5** restores the authored scene and preview playhead from any workspace. [Game view](EditorPlay.cpp) · [Preview transport](Timeline.cpp)

| Control | Behavior |
| --- | --- |
| Play | Finish the active edit and instantiate a session from the current in-memory document, including unsaved changes. Start the runtime clock at zero. Give the Game view the startup camera and route game input to it while it has focus. |
| Pause / Resume | Suspend or resume simulation time. Keep the current frame visible and the Editor responsive. |
| Step | While paused, advance one 1/60-second simulation tick and display the resulting frame. |
| Stop or Shift+F5 | Release the session and return to the editing view with its selection, camera, and preview playhead. Preserve the document’s Undo/Redo cursor and saved checkpoint. |

Play instantiates mutable node and component records from the current document snapshot and shares the mesh and image payloads. Each run owns its evaluated transforms, skinning pose, input state and Lua VM. A script error reports a diagnostic and returns to the authored scene. [Play session](PlaySession.cpp) · [Snapshot decoding](Document.cpp) · [Dynamic scene publication](Scene.cpp)

Try **Add → Tri-Light Rig**, edit the bound key light’s power, then press **F5**. In the Game view, **Space** fades the key light over one second. Press it again to bring the light back up. Pause and Step through the fade, or Stop and inspect the unsaved power value. Re-entering Play starts a fresh cue. [Tri-Light runtime script](Data/Packages/TriLight/runtime.lua)

For the playable example, start in an empty scene, choose **Add → Marble Course**, and press **F5**. Steer with **WASD**, go around the center bumper and roll onto the green pad. **R** resets the marble. The board, bumpers, marble, goal, light and camera are ordinary editable scene objects. The course can be saved as a Foundation document and reopened. [Marble controller](Data/Packages/Marble/MarbleController.lua) · [Finish zone](Data/Packages/Marble/FinishZone.lua)

An active Editor package can supply a sibling `runtime.lua`. A node tagged `runtime:Marble` also requests the installed `Packages/Marble/runtime.lua`. Names accept ASCII letters, digits, underscores and hyphens. Play loads each requested entry once in its own VM with package-local `require`. All entries share one session clock, input action map and physics world. Import the runtime API with `require("foundation")`.

| Lua call | Behavior |
| --- | --- |
| `bound_lights(component_type, field)` | Resolve a named Light binding on each matching component. Return each live target once. Read and write its runtime power with `light:get("power")` and `light:set("power", value)`. |
| `bind_action(name, key, label)` | At startup, bind a keyboard key such as `"Space"` and show the action in the Game toolbar. The label is optional. |
| `on_tick(function(dt) … end)` | Register one callback per package. Each fixed tick runs the callbacks, samples animation, steps Jolt and publishes the resulting transforms to the renderer. |
| `down(name)`, `pressed(name)` | Read a held key across ticks or a key-down edge on the next tick. The Game view receives keyboard input while focused. Losing focus clears held and pending input. |
| `create_bodies(tag, shape, motion)` | At startup, create a collider for each tagged node in scene order and return the body handles. Choose `"box"` or `"sphere"` and `"static"` or `"dynamic"`. Colliders are centered unit primitives sized by the node's world scale. They require nonzero extents and an orthogonal, right-handed basis. Spheres also require uniform scale. |
| `body:position()`, `body:velocity()` | Read three world-space numbers. On a dynamic body, `body:set_velocity(x, y, z)` sets linear velocity and `body:reset()` restores its starting pose and clears linear and angular velocity. |
| `set_status(text)` | Show the gameplay objective or completion message in the Game toolbar. |

### Project Lua behaviours and physics components

Select a node and open **Properties → Object → Components → Add Component**. A node can hold one BoxCollider or SphereCollider, one optional RigidBody, and any number of Lua Behaviour attachments. A collider alone is static. Size is local to the node and its evaluated world scale sizes the collider. A dynamic RigidBody needs a collider on the same node. Enable **is_trigger** to report overlaps while other bodies pass through.

Import a `.lua` file in Assets or copy it into the source folder and click **Refresh**. Choose the script under **Add Component → Lua Behaviour**. **Open Script** opens the source for editing. **Refresh Fields** picks up changed declarations and preserves matching field names and types. Stop and Play to run saved code. Each attachment owns its field values, component ID and Lua instance table. Project behaviours share one Play VM. A chunk returns a prototype table and can import the native `foundation` module. Number, string and boolean defaults and `{type="Node"}` references define Inspector fields.

```lua
local game = require("foundation")
return {
    fields = { marble = {type = "Node"}, speed = 5 },
    start = function(self)
        self.body = assert(game.body(self.marble))
    end,
    fixed_update = function(self, dt)
        -- self.node is the owning node's persistent ID.
    end
}
```

Bodies are created before any behaviour starts. Fixed updates run in scene and attachment order before Jolt steps. After pose publication the host delivers `on_trigger_enter(self, other)`, `on_trigger_exit(self, other)`, `on_collision_enter(self, hit)` and `on_collision_exit(self, other)` to behaviours on the participating nodes. A static sensor reports contacts with awake bodies. Use an active kinematic sensor to detect sleeping bodies too. Other is a node ID. A hit carries `other`, `point` and `normal` (toward the other body). Repeated identical input registrations share one action. A failing callback stops Play and identifies the attachment in the Console.

Editor package transactions use `tx:add_component(node, "BoxCollider")`, `tx:add_component(node, "RigidBody")`, or `tx:add_component(node, "LuaBehaviour", asset_id)`. They return the attachment handle for field edits. Adding a Marble Course installs editable MarbleController.lua and FinishZone.lua in the project's `Assets/Scripts/` folder (or the configured source folder's `Scripts/` directory) and wires its local object references. A loose document embeds its behaviours, and creating an asset library materializes their source files. Existing scenes using the Marble runtime tag still load their package.

### Editable scene documents

Save writes UTF-8 JSON in the existing `.fndoc` extension. Binary Foundation documents still open, and the next Save writes JSON. This minimal project uses an Assets directory beside the document.

```json
{
  "format": "Foundation Scene",
  "version": 1,
  "assetFolder": "Assets",
  "nodes": [{ "id": 1, "name": "Subject", "position": [0, 1, 0] }]
}
```

Scene records, transforms, fields and stable bindings are text. Omitted properties take their scene defaults. Array indices address hierarchy and renderer rows, and component owners and Node field values use persistent IDs. Linked resources use asset IDs. Embedded mesh and image payloads use hexadecimal data so loose scenes stay self-contained.

### Cooking a desktop scene

Choose **File → Cook Desktop Scene…** to export the current document, including unsaved edits, in the background. For a saved document, run `SceneCooker input.fndoc output.fscn`. Open the result with **File → Open scene…** or pass it to the Editor executable. Opening a cook starts a fresh document. Save As writes an editable `.fndoc`. [Cooker CLI](SceneCooker.cpp) · [Export and load](DocumentFile.cpp)

The desktop Vulkan profile writes an `FSCN` v31 header and accepts v30 scenes. The file contains a `PCVK` target identifier, versioned scene records and deduplicated mesh and texture payloads. Persistent IDs, animation, runtime tags and typed component bindings survive export. Rigid geometry carries packed vertices, indexed triangles, meshlets and emissive sampling tables. Curves carry their packed render geometry and leaves. Skinned meshes retain the full-precision inputs used to deform them at runtime. [Geometry streams](CookedGeometry.cpp)

The cooker converts ordinary 2D RGBA8 textures to BC7, preserving linear or sRGB interpretation and the existing mip chain. Other texture formats, HDR environments and volume densities keep their representation. The Editor can open the exported scene independently of its source files. The cook embeds attached project behaviour sources. Legacy package entry points resolve from the Editor installation.

### Working with project assets

Save a scene as `Forest.fndoc`. Open **Window → Assets**, choose a project-relative source folder (the default is `Assets`), and select **Create asset library**. The document's directory is the project root. The Assets panel docks beside the analysis tools and lists source files even before they have an instance in the scene.

```text
Forest/
  Forest.fndoc
  Assets/
    forest/
      forest.gltf
      forest.gltf.meta
      bark.png
      bark.png.meta
  Library/
    PCVK-v1/
```

**Import…** copies a model and its external dependencies into the source folder, or registers a texture or HDR environment. Select a model and choose **Add to scene** in Properties. For an HDR image choose **Use environment**. Files copied into the source folder manually appear after **Refresh**. Select an asset to reimport it or change its texture mip setting. Model reimport updates matching primitives on existing instances and preserves authored scene structure. Add the model again to instantiate its current hierarchy.

Share the document and the entire source folder, including `.meta` files and glTF buffers. Move each source together with its sidecar to preserve its ID. The document references linked meshes and textures by ID and embeds procedural or unlinked resources. Saving into another directory writes a self-contained editable document.

Run `Editor --batchmode path/to/project.fndoc` to scan all project assets and populate Library headlessly. Batch mode checks Lua syntax and returns zero on success, one for project or import errors, and two for invalid arguments.

The Editor and desktop cooker reuse content-keyed mesh data, decoded images, BC7 textures and filtered environment lighting under one root `Library/`. The PC Vulkan profile and its cache version have their own subdirectory. Removing `Library/` causes the next open or import to regenerate the products it needs. Streaming and standalone Player packaging remain future work. [Asset catalog and cache](ProjectLibrary.cpp) · [Assets panel](AssetsPanel.cpp)

### Implementation order

1. **Embed Lua and bind the Phase 1 services.** The Editor host, native history integration, persisted component fields, typed scene and asset bindings, and missing-target diagnostics are implemented. Scene-requested runtimes can run alongside the active Editor package during Play.
2. **Separate authored, preview, and Play state.** Instantiate a mutable Play world from the document and share immutable assets. Stop releases Play-owned state and reveals the authored scene. Scripts can drive kinematic targets, physics supplies dynamic-body poses, and animation contributes to the channels it owns. Reset and evaluate sampled output layers from their baseline on each seek. The current evaluator combines strip scheduling, channel sampling, and world-transform propagation. Extract those responsibilities while preserving initial pose preparation during asynchronous import. [Evaluator and skinning](Scene.cpp) · [Import preparation](AssetLoad.cpp)
3. **Package a desktop demo.** The desktop FSCN cooker, Editor reader and incremental project asset library are implemented. Use the same world startup, tick and shutdown path in the standalone Player. Ship its startup FSCN, runtime packages and shaders together. [Mesh cooking](../Asset/Importer/Mesh.cpp) · [GPUScene upload interfaces](../Source/Renderer/GPUScene.hpp)
4. **Port Timeline as an ordinary package.** Preserve NLA and source-clip preview, trim, rate, influence, mute, loop, and solo. Lua maps sequence time into active clips and weights. Native code samples the clips. Seeking computes state at an absolute time. Advancing also delivers markers crossed during playback, including across a loop boundary. Use the public track API to add a light fade with editable endpoints. [Current Timeline](Timeline.cpp) · [Imported clip and track data](../Asset/Scene.hpp)

### Phase 2 acceptance

- Reopen an edited Marble Course, steer into the bumper, then go around it and reach the finish. Confirm focus loss clears movement, R restores the spawn pose, Pause and Step advance physics with the session clock, and Stop preserves the authored scene and history.
- Steer the marble away from spawn, pause and pick it in Rendering. Frame the selection and compare its world position in Properties and the Lua Console. Switch to Animation, step once, then stop. Check the same tick is visible across views and the marble returns to spawn.
- Author a light fade entirely in Lua, bind the sequence to two different lights, and scrub forward and backward. A seek and continuous playback to the same time produce the same sampled values. A gameplay marker fires once on a forward crossing and stays silent while scrubbing.
- Move a strip in the Lua panel. Undo from the native menu, Redo from the palette, then save and reopen. Verify timing, stable bindings, and the rendered pose, including for a trimmed, looping animation with a nonzero source start.
- Reopen a warm project from cached artifacts. Change one source texture and reimport. Check that the material override and Lua binding survive and the unchanged mesh stays cached.
- Change a Tri-Light lamp’s power and leave the document unsaved. Enter Play, trigger a scripted light fade, pause, and step one tick. Stop and check the authored power, selection, preview time, dirty indicator, and next Undo label. Play again and check that the cue starts from its initial value. Once FSCN export lands, run the same cue from a copied Player build on another desktop without the Editor or source GLB and PNG files.

The marble course and renderer grab-and-throw Example now share the native Jolt world. A future grab-and-throw script can build on ray queries, impulses and pointer input. [Shared Jolt physics interface](../Source/Physics/JoltPhysicsWorld.hpp)
