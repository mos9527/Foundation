# Foundation Editor runtime plan

Build toward an editable Example that someone can open, change, play, and run in a standalone desktop Player. Tri-Light exercises authoring and the Marble Course exercises scripted gameplay. [Next, ship Timeline as a Lua package](#animation-roadmap), then use the same animation services for a playable character.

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

The Editor loads Timeline and Tri-Light at startup. Open one additional project package through **File → Open Lua package**, by dragging an entry `.lua` file into the Editor or by passing its path on the command line. Opening another project package replaces only the project slot.

Choose a package under **File → Reload Lua package** to evaluate its source and modules in a fresh Lua 5.5.1 VM. Reload cancels unfinished script controls and preserves document history. A successful reload replaces that package's registrations together and keeps its panels open by ID. A failed load leaves the previous VM active. Commands and panels have package-local IDs. Saved component types must be unique across packages. A module such as `require("lighting.units")` resolves to `lighting/units.lua` under the entry directory. Lua `print` output and errors appear in **Window → Console**.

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
| `ctx.services:find("timeline.transport", 1)` | Returns the inspected Timeline player's preview transport, or the source audition transport in source mode, for the duration of this callback. Unknown services, unsupported versions, an empty playback range, and still-image rendering return `nil`. |

Read the preview time in seconds with `transport:time()`, the start and end with `range()`, and the current playback and loop flags with `playing()` and `looping()`. A command or [immediate panel](#1d-scriptable-editor-ui) can call `seek(seconds)` to clamp the time and pause, `play()` to start, `pause()` to hold the current pose, `stop()` to rewind and release the player's channels and `looping(boolean)` to set looping. Calls within the callback see its pending changes. Only a successful callback publishes them. These operations leave document history and the saved checkpoint intact.

| Scene and viewport API | What the host provides |
| --- | --- |
| `tx:create_node{ name, tag, position, aim_at, light, children }` | Creates a native subtree in the active edit. Only `name` is required. Position and optional aim target are in the parent's coordinates. Local −Z points at the target on creation. A light descriptor takes a type (`directional`, `point`, `spot`, `disk`, or `rect`), an optional linear RGB color and optional nonnegative power. The last created root becomes selected when the command succeeds. |
| `ctx.selection:position()`, `ctx.document:nodes(tag)` | Read the selected world pivot or `nil`, or find live nodes by their saved tag. Each match contains its tag, visibility, evaluated world position and pivot, and the same fields for its parent when present. |
| `editor.gizmo(id, function(ctx, g) … end)` | Calls a read-only provider once per frame with visible scene views and Lua gizmos enabled. `g:polyline({p1, p2, …}, {r, g, b, a})` draws connected world-space segments in each view using its camera and depth fade. Coordinates are XYZ arrays and RGBA is in [0, 1]. A failed provider drops its output and logs a traceback once. Reload the package to enable it again. |

Lua describes panel and inspector contents. The Editor owns docking, widget lifetime, keyboard focus, command access through F3, and undoable edits. For graphical tools, [immediate panels](#1d-scriptable-editor-ui) provide interactive widgets and a clipped canvas. Package entry files are trusted local code and callbacks run synchronously on the Editor thread.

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

Use `object:id()` to get a node's document ID. Resolve a picker result with `ctx.document:object(id)` to get a handle for the current callback. Zero or a missing ID returns `nil`. Keep IDs scoped to their document.

Pass a checked handle to `tx:set` to bind a target, or `nil` to clear it. Get a scene asset with `ctx.document:asset("Clip", 1)`. Indices start at one. The binding stores its persistent ID, and `asset:index()` gives its current index. A tagged node snapshot from `ctx.document:nodes(tag)` also carries a callback-scoped `object` handle. A bound light's `light:node()` returns its evaluated node snapshot once the light has been published.

Reading a missing or unbound target returns `nil, diagnostic`. The diagnostic identifies the component type, field, owning node ID, and expected target type. Binary version 3 `.fndoc` files store component instances and typed references independently of Lua. Opening versions 1 and 2 yields no script components. Appending a document remaps its internal references to the new copies. [Document codec](Document.cpp) · [Package tests](Tests/ScriptPackage.cpp)

### Testing Lua in the Console

Open **Window → Console**, enter an expression such as `6 * 7`, and press Enter or click **Run Lua**. Shift+Enter inserts a newline, and you can paste a complete Lua block. The Console displays returned values, `print(...)` output, and diagnostics. A failed submission stays in the input field for correction.

The scope dropdown to the left of the input starts on **Anonymous**. Its globals last for the Editor session and survive package reloads. Choose **Timeline**, **TriLight** or the current project package to evaluate with its globals and local modules. Reloading a package resets only its VM. Replacing the selected project package returns the picker to Anonymous. Console output identifies the scope.

All scopes receive a fresh local `ctx` for each submission, with the current document, selection, and preview services. For example, select a light and evaluate `ctx.selection:component("Light"):get("power")`. Use `ctx.document:edit(...)` for undoable writes. An uncaught error discards the submission's staged document and transport changes.

### Planned public boundaries

| Owner | Initial surface | First consumer |
| --- | --- | --- |
| Native `foundation` module | Component and asset schemas, typed references, explicit world context, property bindings, fixed ticks, and scoped output layers. Expose whole-clip pose sampling, named input actions, and Jolt raycasts and impulses on checked body references. | A Lua component binds a sequence to a light and an actor. Native code samples channels, propagates transforms, skins meshes, and publishes one world pose for the visible views. |
| Native `foundation.editor` module | Document transactions, command and panel registration, selection, schema-based property controls, undoable edits, a clipped canvas with pointer input, and a preview world. | The Timeline window draws strips, previews a drag, and commits its result as one edit. |
| Lua `timeline` package | Sequence and player types, binding slots, track registration, transport, strip ordering and blending policy, marker delivery, and the Editor panel. | An animation track and a custom `Light.power` track run in both hosts. The Player loads the runtime portion of the package. |

For example, the package can move a strip through the same history used by the native gizmo. Authored sequence times are in seconds. The panel handles frame display and snapping.

```lua
doc:edit("Move timeline strip", function(tx)
    tx:set(strip_id, "start", old_start + delta_seconds)
    tx:set(strip_id, "end", old_end + delta_seconds)
end)
```

### Editor Play and standalone Player

Choose the **Game** workspace tab or press **F5** to run the current scene in the central viewport. The Game view uses the first authored camera, falling back to the focused viewport’s framing in a camera-free scene. Select an object in Hierarchy to edit its live transform, camera, light, material or visibility in Properties. On the Marble Course, select **Course camera** and change **Object → Transform → Position** to reframe the running game. In Edit you can also move the camera with the viewport gizmo. Paused edits appear at the current tick. Rigid bodies support world position and rotation with their existing collider shape and velocity. Stop discards these edits and restores the pre-Play camera and renderer settings. Asset imports and hierarchy changes are authoring operations.

The Game viewport has its own camera, renderer, debug view and resolution controls. **Render** holds the current simulation tick while it captures a still, then restores playback to its previous running or paused state.

Switch to **Edit** to navigate with the editor cameras, pick moving objects and inspect their world transforms. **Window → Timeline** shows the runtime sample in either tab. Pause, Step and Resume work in both. Game actions receive keyboard and gamepad input while the Game viewport has focus. **Shift+F5** restores the authored scene and preview playhead from any workspace. [Game view](EditorPlay.cpp) · [Preview transport](Timeline.cpp)

| Control | Behavior |
| --- | --- |
| Play | Finish the active edit and instantiate a session from the current in-memory document, including unsaved changes. Start the runtime clock at zero. Give the Game view the startup camera and route game input to it while it has focus. |
| Pause / Resume | Suspend or resume simulation time. Keep the current frame visible and the Editor responsive. |
| Step | While paused, advance one 1/60-second simulation tick and display the resulting frame. |
| Stop or Shift+F5 | Release the session and return to the editing view with its selection, camera, and preview playhead. Preserve the document’s Undo/Redo cursor and saved checkpoint. |

Play instantiates mutable node and component records from the current document snapshot and shares the mesh and image payloads. Each run owns its evaluated transforms, skinning pose, input state and Lua VM. A script error reports a diagnostic and returns to the authored scene. [Play session](PlaySession.cpp) · [Snapshot decoding](Document.cpp) · [Dynamic scene publication](Scene.cpp)

Try **Add → Tri-Light Rig**, edit the bound key light’s power, then press **F5**. In the Game view, **Space** fades the key light over one second. Press it again to bring the light back up. Pause and Step through the fade, or Stop and inspect the unsaved power value. Re-entering Play starts a fresh cue. [Tri-Light runtime script](Data/Packages/TriLight/runtime.lua)

Open [Marble.fndoc](Manual/Examples/Marble/Marble.fndoc) in the Editor and press **F5**. Steer with **WASD** or the left stick, go around the center bumper and roll onto the green pad. **R** or **GamepadBack** resets the marble. The board, bumpers, marble, goal, light and camera are ordinary editable scene objects. The course can be saved as a Foundation document and reopened. [Marble controller](Manual/Examples/Marble/Assets/Scripts/MarbleController.lua) · [Finish zone](Manual/Examples/Marble/Assets/Scripts/FinishZone.lua)

Each loaded Editor package can supply a sibling `runtime.lua`. A node can also request an installed package with a `runtime:PackageName` tag. Package names accept ASCII letters, digits, underscores and hyphens. Play loads each requested entry once in its own VM with package-local `require`. All entries share one session clock, input action map and physics world. Import the runtime API with `require("foundation")`.

| Lua call | Behavior |
| --- | --- |
| `bound_lights(component_type, field)` | Resolve a named Light binding on each matching component. Return each live target once. Read and write its runtime power with `light:get("power")` and `light:set("power", value)`. |
| `bind_action(name, key, label)` | At startup, bind a key or a list such as `{"Space", "GamepadFaceDown"}` and show the action in the Game toolbar. The label is optional. |
| `bind_axis(name, options, label)`, `axis(name)` | Combine digital directions with a stick or trigger. See [Lua controls](Manual/Lua.md#input-bodies-and-world-queries). |
| `audio(node)` | Get the node’s [Audio Player](Manual/Lua.md#audio-players) to trigger WAV playback. |
| `on_tick(function(dt) … end)` | Register one callback per package. Each fixed tick runs the callbacks, samples animation, steps Jolt and publishes the resulting transforms to the renderer. |
| `down(name)`, `pressed(name)` | Read a held key across ticks or a key-down edge on the next tick. The Game view receives keyboard and gamepad input while focused. Losing focus clears held and pending input. |
| `create_bodies(tag, shape, motion)` | At startup, create a collider for each tagged node in scene order and return the body handles. Choose `"box"` or `"sphere"` and `"static"` or `"dynamic"`. Colliders are centered unit primitives sized by the node's world scale. They require nonzero extents and an orthogonal, right-handed basis. Spheres also require uniform scale. |
| `body:position()`, `body:velocity()` | Read three world-space numbers. On a dynamic body, `body:set_velocity(x, y, z)` sets linear velocity and `body:reset()` restores its starting pose and clears linear and angular velocity. |
| `set_status(text)` | Show the gameplay objective or completion message in the Game toolbar. |

### Project Lua behaviours and physics components

Select a node and open **Properties → Object → Components → Add Component**. A node can hold one BoxCollider or SphereCollider, one optional RigidBody, and any number of Lua Behaviour attachments. A collider alone is static. Size is local to the node and its evaluated world scale sizes the collider. A dynamic RigidBody needs a collider on the same node. Enable **is_trigger** to report overlaps while other bodies pass through.

Import a `.lua` file in Assets or copy it into the source folder and click **Refresh**. Choose the script under **Add Component → Lua Behaviour**. **Open Script** opens the source for editing. **Refresh Fields** picks up changed declarations and preserves matching field names and types. Stop and Play to run saved code. Each attachment owns its field values, component ID and Lua instance table. Project behaviours share one Play VM. A chunk returns a prototype table and can import the native `foundation` module. Number, string and boolean defaults and `{type="Node"}` and `{type="Clip"}` references define Inspector fields.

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

Project [modules and behaviour queries](Manual/Lua.md#project-modules-and-behaviour-queries) share the Play VM.
Every attachment exists before the first `start`. The cooker embeds project modules once in FSCN 36.
See [Night Shift](Manual/Examples/NightShift/README.md) for a puzzle built from cooperating scripts.

Bodies are created before any behaviour starts. Fixed updates run in scene and attachment order before Jolt steps. After pose publication the host delivers `on_trigger_enter(self, other)`, `on_trigger_exit(self, other)`, `on_collision_enter(self, hit)` and `on_collision_exit(self, other)` to behaviours on the participating nodes. A static sensor reports contacts with awake bodies. Use an active kinematic sensor to detect sleeping bodies too. Other is a node ID. A hit carries `other`, `point` and `normal` (toward the other body). Repeated identical input registrations share one action. A failing callback stops Play and identifies the attachment in the Console.

Editor package transactions use `tx:add_component(node, "BoxCollider")`, `tx:add_component(node, "RigidBody")`, or `tx:add_component(node, "LuaBehaviour", asset_id)`. They return the attachment handle for field edits. The [Marble example](Manual/Examples/Marble) stores its scene in a project document, with its mesh, behaviours and WAV clips in Assets.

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

Choose **File → Cook Desktop Scene…** to export the current document, including unsaved edits, in the background. For a saved document, run `SceneCooker input.fndoc output.fscn`. Drop the result into an open project or use **File → Append scene…** to add its contents to the current document. [Cooker CLI](SceneCooker.cpp) · [Export and load](DocumentFile.cpp)

The desktop Vulkan profile writes an `FSCN` v31 header and accepts v30 scenes. The file contains a `PCVK` target identifier, versioned scene records and deduplicated mesh and texture payloads. Persistent IDs, animation, runtime tags and typed component bindings survive export. Rigid geometry carries packed vertices, indexed triangles, meshlets and emissive sampling tables. Curves carry their packed render geometry and leaves. Skinned meshes retain the full-precision inputs used to deform them at runtime. [Geometry streams](CookedGeometry.cpp)

The cooker converts ordinary 2D RGBA8 textures to BC7, preserving linear or sRGB interpretation and the existing mip chain. Other texture formats, HDR environments and volume densities keep their representation. The Editor can open the exported scene independently of its source files. The cook embeds attached project behaviour sources. Legacy package entry points resolve from the Editor installation.

### Working with project assets

Launch the Editor with a project folder or a `.fndoc` path, or choose a folder in the native startup dialog. A folder with one document opens it directly. A folder with multiple documents asks which one to open. If there is no document, the Editor creates one named after the folder, with `Assets/` and `Library/` beside it. Cancel returns to a project chooser where editing and Play remain unavailable.

The document's directory is the project root. Opening a loose document initializes the default project folders and records the link on the next save. Existing projects keep their configured source folder. **File → Open or create project folder…** and **File → Open project document…** switch projects.

Drop a glTF, GLB, texture, HDR image or Lua script to import it into **Assets**. A dropped model leaves the current hierarchy untouched. Use **Add to scene** to place it, or **File → Append scene…** to import and place a model in one operation. Dropping a project folder or `.fndoc` switches projects. Additional asset paths on the command line are imported once the project is ready, as in `Editor --project Forest Tree.glb`. Automated runs with `--frames` require an explicit project folder or document.

Drag a model, scene or mesh from **Assets** into a scene viewport to place and select it. The bottom center of its bounds lands on the surface under the pointer. Empty space uses the floor grid, falling back to the camera's orbit depth near the horizon. Scenes with several roots get a common parent so they move together. Drag a material onto a mesh to copy it into the slot under the pointer, or drag an HDR image into the viewport to replace the environment. Each successful drop is one undoable edit.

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
    PCVK-v3/
```

**Import…** copies a model and its external dependencies into the source folder, or registers a texture or HDR environment. Files copied into the source folder manually appear after **Refresh**. For an HDR image choose **Use environment**. Select a texture source to change its mip setting.

Expand a glTF or GLB in **Assets**, or choose a type in the search bar. **Add to scene** on the source places the default scene. The same action on a scene or mesh places just that selection and its dependencies. Follow a mesh's slots to its materials in Properties. To use a material from another model, select the destination object in Hierarchy, select the material in Assets and click the destination slot in Properties. This makes an undoable, editable document copy with linked textures. Later changes to the source material parameters do not affect the copy.

**Reimport** on any child refreshes its source. Existing placements keep their authored hierarchy and assignments. Add the source again to place its latest hierarchy. If a linked primitive or embedded image disappears during in-session reimport, the Editor logs a warning and keeps an embedded copy. Opening a saved document with an unresolved link reports the missing part. The catalog replaces the old positional mesh and image keys. Projects saved with those keys need fresh placements.

Share the document and the entire source folder, including `.meta` files and glTF buffers. Move each source together with its sidecar to preserve its ID. **Save As** in the same directory keeps the current library. **Save As** in a different directory starts a new project and undo history. It embeds the current meshes and images in the document and copies attached Lua behaviours into the destination's `Assets/Scripts/` folder.

Run `Editor --batchmode path/to/project.fndoc` to scan all project assets and populate Library headlessly. Batch mode checks Lua syntax and returns zero on success, one for project or import errors, and two for invalid arguments.

The Editor and desktop cooker reuse content-keyed mesh data, decoded images, BC7 textures and filtered environment lighting under one root `Library/`. The PC Vulkan profile and its cache version have their own subdirectory. Removing `Library/` causes the next open or import to regenerate the products it needs. Streaming and standalone Player packaging remain future work. [Asset catalog and cache](ProjectLibrary.cpp) · [Assets panel](AssetsPanel.cpp)

### Animation roadmap

The dockable Lua Timeline edits document tracks. Step 1c supplies per-instance clip bindings. Each Timeline component has its own transport and bindings. Direct clip drops can use the inspected player. Gameplay animation can reuse the same sampler and pose mixer.

#### 1. Give Timeline a package host and a pose sampler

- [x] Load bundled Timeline and Tri-Light together. Key registrations, services, Console scopes and reloads by package ID. Opening a project package keeps both available. A failed reload keeps the last working registrations and cancels any unfinished gesture. [Package host](ScriptPackage.cpp) · [Panel dispatch](ScriptUI.cpp)
- [x] Preserve `ctx.services:find("timeline.transport", 1)` for Tri-Light and existing callers. Advance independent player clocks from one preview delta or one fixed Play tick. The host advances time even when the panel is hidden. Lua maps time to samples. [Preview clock](Main.cpp) · [Play clock](PlaySession.cpp)
- [x] Split strip scheduling, local pose sampling and world transform propagation in [Scene.cpp](Scene.cpp). Accept an ordered batch of clip references, local times and influences. Preserve rest transforms, authored offsets, interpolation and ordered overrides. Keep initial pose preparation available to [background imports](AssetLoad.cpp) without accessing an Editor VM.
- [x] Compare old and new poses at strip boundaries, overlaps and wraps, including muted tracks, sparse channels and a nonzero clip start. Use the native Timeline as the reference through parity.

Preview and Play run [the same Lua strip scheduler](Data/Packages/Timeline/sequence.lua) in separate VMs. It submits an ordered batch to the [native evaluator](TimelineEvaluator.cpp). The bundled [Timeline](Data/Packages/Timeline/panel.lua) and [Animation Inspector](Data/Packages/Timeline/properties.lua) use the Editor UI module. Timeline requires both Lua panels and the sequence evaluator. An incomplete reload preserves the previous package. A panel error cancels its gesture and offers **Reload Timeline**. A scheduler error stops preview at the authored pose and logs the diagnostic once. A Play error stops the session. The native reference scheduler remains for background import pose preparation and parity tests.

Run the `EditorTimeline` CTest for [pose, transport and reload checks](Tests/Timeline.cpp). To compare local poses, world transforms and packed skin vertices on a rig, run `EditorScriptTests --timeline Data/Editor/Packages path/to/rig.glb` from the build's executable directory.

#### 1b. Catalog glTF scenes and sub-assets

Keep each GLB or glTF as one source in Assets. Expand it to browse typed children before instantiating anything. **Add to scene** on the parent still creates the default hierarchy. A user can also choose another scene, assign a material to an existing object or bind a clip to an existing rig. Importing creates virtual children in the catalog. Only explicit extraction creates additional source files.

The [catalog](ModelCatalog.cpp) indexes the source before the [importer](../Asset/Importer/Gltf.cpp) decodes geometry or images. The [project library](ProjectLibrary.cpp) caches a template containing all scenes. [Placement](Import.cpp) selects reachable resources and remaps references before upload. The table covers the full target, including the remaining asset tools below.

| Child in Assets | What it represents | How the Editor uses it |
| --- | --- | --- |
| Scene template | One glTF scene with its roots, hierarchy, local transforms, cameras, lights and resource bindings | Instantiate with fresh document IDs. Preserve the default scene choice and the existing root fallback for files without scenes. |
| Mesh | One logical glTF mesh with primitive geometry and named or numbered material slots | Assign or instantiate the whole mesh. Keep primitive draw calls and default slot assignments. Share rigid geometry and keep deformation per skinned instance. |
| Material | Imported shading parameters and typed texture references | Assign to a slot on any compatible mesh. Expose source defaults, local overrides and an editable project copy. |
| Texture | A texture binding to an embedded image or an existing external image asset | Reuse image data across materials. Preserve sampler settings and select linear or sRGB products by usage. |
| Skin | Joint targets and inverse bind matrices | Resolve against an instance hierarchy and validate compatibility when assigning skinned geometry. |
| Animation clip | One supported take with source targets, timing and key data | Preview, drop onto Timeline or assign to an Animator. |

**Shared import work before the Lua panel**

- [x] **Identity and discovery.** The source `.meta` contains a JSON catalog with typed local UUIDs, revision and source relationships. Matching prefers `extras.foundation_id` or `extras.uuid`, then names or unambiguous usage within a kind. Ambiguous matches receive new IDs on source changes. [Assets](AssetsPanel.cpp) supports expansion, search and type filtering.
- [x] **Reimport.** Publish revised IDs and dependency links after successfully preparing the template. Keep the previous catalog on import failure. Match linked geometry by mesh and primitive IDs and embedded images by image ID and color space. Report missing links and preserve document edits.
- [x] **Storage and cooking.** Share catalog generation between Editor and `--batchmode`. Keep source settings and IDs in version control and derived products under `Library/`. [Project tests](Tests/ProjectLibrary.cpp) cover cold rebuild, failed reimport, repeated placements, material copies, linked textures, save and source-free FSCN playback.
- [ ] **Additional consumers.** Add explicit relinking of unresolved children and include assets referenced only through future typed script bindings in the cook.

**Asset tools that can ship alongside Timeline**

- [x] **Scene and mesh placement.** Place the default scene, another scene or an individual mesh. Retain required skin ancestors and joints, filter animation channels and remap strips. Each placement receives independent document IDs. Preserve slot assignments across unambiguous primitive reordering.
- [ ] **Mesh replacement.** Assign a mesh to an existing object and validate compatibility with its rig. Defer live prefab hierarchy merging and apply/revert controls to a separate design.
- [ ] **Materials and textures.** Keep imported defaults read-only. Store per-slot overrides in the document, with an undoable reset. Let **Extract Material** create a standalone editable project material with its own ID and texture references. Explicitly assign that copy to share edits across objects. Reimport updates inherited values and preserves local overrides and extracted materials.
- [ ] **Acceptance.** Import a two-scene GLB with a shared mesh, two material slots and an embedded image, plus a glTF using an external image. Reuse a material across the two sources. Override one instance, reorder primitives and change the source material. Verify slot assignments, inherited changes and the override after reimport, Undo/Redo, reopen and a source-free cook. Changing only an external image should reuse existing geometry products.

#### 1c. Bind animation clips to instances

Use the catalog to pick **Walk** from **Character.glb** and bind it to either of two characters without adding the model again. In **Assets**, expand a model or filter by **Animation Clip**. Select a take to inspect its source range and target hierarchy. Choose **Bind to instance** to target an existing placement. Scene placement already binds its authored takes. Choose the resulting clip under **Add strip at playhead** in the Timeline track inspector.

[Clip resolution](ClipBinding.cpp) checks import identity and each segment of the original hierarchy path. Renaming a placed character keeps its bindings intact. Cross-file binding needs matching, unambiguous paths. It does not retarget differently named skeletons. A missing take leaves strips and component references in place. Select a replacement take in Assets and choose **Relink** for the affected instance. The Timeline marks unresolved clips and trims outside the current source range with **!**. A referenced unresolved binding blocks cooking until repaired.

[Project tests](Tests/ProjectLibrary.cpp) cover two placements, authored NLA, ordinary nodes and joints, key changes, take reordering and removal, explicit relinking, cold-cache SceneCooker output and playback with the source folder and Library unavailable.

| Record | Owns | Example |
| --- | --- | --- |
| Source model | Asset ID, import settings and stable local IDs in its `.meta` sidecar | `Character.glb` |
| Clip sub-asset | Immutable key times, values, interpolation, source range and source hierarchy targets | `Walk` under `Character.glb` |
| Document binding | Clip reference (asset ID and local ID), target instance root and resolved node mapping | Walk on Character B |
| Timeline strip | Placement, source trim, rate, cyclic playback and influence | Use the middle second of Walk twice |

- [x] **Import and browse.** Enumerate supported animations as expandable, searchable children in Assets before any model is added to the scene. Show duration, source range, channel count and target hierarchy. Distinguish unnamed and duplicate takes. Allow animation-only glTF/GLB sources with a compatible hierarchy. Preserve ordinary node animation as well as joint animation. [Assets panel](AssetsPanel.cpp) · [Clip and strip records](../Asset/Scene.hpp)
- [x] **Bind once per instance.** Resolve source targets against the chosen instance using import provenance and validated hierarchy paths. Report missing, ambiguous or incompatible targets before sampling. Allow two instances to share key data and keep independent bindings and playback. Continue importing authored NLA strips against the correct instance. Lua receives checked references. Dense indices stay local to evaluation.
- [x] **Refresh clip bindings.** Preserve strip edits and component references when keys change. Flag trims outside a revised source range. Keep legacy embedded clips readable and loose documents self-contained. Cook referenced key data and resolved bindings for playback without Library or source files.
- [x] **Acceptance.** Import two takes, bind one to two instances, then reorder the takes and change a key. Reimport and verify both poses update while strip timing and target selection survive. Remove one take and verify there is no silent substitution. Relink, save, clear Library, batch cook and reopen. Compare sampled poses with the cooked scene. Also bind an animation-only file to a compatible rig and reject an incompatible one with a useful diagnostic.

#### 1d. Scriptable Editor UI

Open [Canvas/editor.lua](Data/Packages/Canvas/editor.lua) through **File → Open Lua package** in a project with a playable animation. **Window → Preview ruler** draws a ruler in Lua. Drag to scrub, press Escape to restore the original time and playback state, use the wheel to zoom at the pointer, and pan with a middle or right drag. With the canvas focused, Space toggles playback and the arrow keys step at 24 fps. **Fit** resets the visible range.

```lua
local gui = require("foundation.editor.ui")

gui.panel("example.preview", "Preview", function(ctx, ui)
    local t = ctx.services:find("timeline.transport", 1)
    if not t then return ui:text("No preview available") end
    ui:row(function()
        if ui:button("Play") then t:play() end
        if ui:button("Pause") then t:pause() end
    end)
    ui:canvas("scrub", {height = 42}, function(c)
        local w, h = c:size()
        local a, b = t:range()
        local p = c:pointer()
        if p.down and p.button == "left" then t:seek(a + (b - a) * p.x / w) end
        local x = w * (t:time() - a) / (b - a)
        c:rect_filled(0, 0, w, h, "FrameBg")
        c:line(x, 0, x, h, "CheckMark", 2)
    end)
end, {open = true})
```

Register at load time. The optional `open` flag controls initial visibility. Set `menu_bar = true` to reserve a menu bar in a standalone panel. A reload preserves visibility by panel ID. Each immediate callback runs once per visible frame and gets widget results immediately. Use `ctx.document:edit` for discrete actions when `ctx.read_only` is false. Each successful edit creates its own history entry. Keep drag previews in Lua and commit once on release. An uncaught error closes the panel, restores the host's UI stacks and discards staged document and transport changes. Existing `foundation.editor.panel` callbacks still describe deferred controls.

| Immediate panel methods | Behavior |
| --- | --- |
| `ui:available()`, `text(s)`, `separator()`, `same_line()`, `row(fn)` | Read remaining width and height or lay out controls. A row places its controls horizontally. |
| `ui:with_id(id, fn)`, `disabled(flag, fn)` | Scope repeated widget labels or temporarily disable input. |
| `ui:menu_bar(fn)`, `header(label [, forceOpen])` | Draw a menu bar or a collapsible section. The header returns whether its contents are visible. |
| `ui:button(label [, width, selected])`, `selectable(label, selected [, width])` | Return true on activation. |
| `ui:combo(label, choices, index [, width])` | Pass an array of nonempty labels and a one-based index. Returns the selected index and a change flag. |
| `ui:object_picker(label, current_id [, options])` | Returns a node's document ID and a change flag. Pass `nil` or `0` for an unset field. By default all live scene nodes are eligible. `options.candidates` limits both search and viewport picking to an array of IDs or `{id = …}` rows. `options.none = "Automatic"` adds a clear choice returning `0`. `options.width` sets the field width. |
| `ui:checkbox(label, value)` | Returns the new value and a change flag. |
| `ui:drag_number(label, value [, speed, min, max, width, integerFormat])`, `slider_number(label, value, min, max [, width, integerFormat])` | Return value, changed, activated and deactivated. Supply both drag bounds or omit both. |
| `ui:canvas(id [, {width, height}], fn)` | Fill remaining space along unspecified axes. Draw inside `fn(c)`. Panel and canvas handles expire when their respective callbacks return. |

Canvas coordinates are logical pixels from the top left. Rectangle arguments are X, Y, width and height. Colors accept theme names such as `"TextDisabled"` and `"Header"` or normalized RGB and RGBA arrays. The host scales drawing, text measurement and input together.

| Canvas methods | Behavior |
| --- | --- |
| `c:size()`, `measure(text)`, `text(x, y, text, color)` | Query dimensions, measure a label or draw it. |
| `c:line(x1, y1, x2, y2, color [, thickness])`, `bezier(x1, y1, x2, y2, x3, y3, x4, y4, color [, thickness])` | Draw a line or cubic curve. |
| `c:rect(x, y, w, h, color [, rounding, thickness])`, `rect_filled(x, y, w, h, color [, rounding])`, `circle_filled(x, y, radius, color)`, `triangle_filled(x1, y1, x2, y2, x3, y3, color)` | Draw shapes. |
| `c:clip(x, y, w, h, fn)`, `hit_test(x, y, w, h)` | Intersect the current clip for a callback or test pointer containment inside it. |
| `c:pointer()`, `key_pressed(name [, repeatKey])` | Read `x`, `y`, `dx`, `dy`, `dt` (frame time in seconds), `wheel`, `wheel_x`, modifiers, `hovered`, `focused`, `button`, `pressed`, `down`, `dragging`, `released` and `cancelled`. Press captures the pointer through release outside the canvas. Escape cancels capture. Keys such as `"LeftArrow"` require canvas focus. |
| `c:image(texture, x, y, w, h [, u0, v0, u1, v1])` | Draw a checked host texture. Request `ui:texture("scene_icons")` before the canvas callback. The atlas is the first available texture and the handle lasts one panel draw. |
| `c:asset_drop([kind])` | Returns a matching drag with `kind`, source UUID, optional part UUID and `delivered` flag. Only act on delivery. The host checks the document and current catalog. A filter such as `"Animation Clip"` accepts only that type. The Timeline panel uses this to place clips from Assets. |

[Host bindings](ImmediateUI.cpp) · [Input and rollback tests](Tests/ImmediateUI.cpp) · [Lua test panel](Tests/Scripts/immediate.lua)

#### 2. Ship the bundled Lua Timeline

The **Edit** and **Game** tabs share one dock layout. **Window → Timeline** opens the panel next to Assets by default. Selecting a source clip or strip opens Animation in the Inspector unless the Inspector is pinned. Use the wheel to scroll rows, Ctrl+wheel to zoom, middle or right drag to pan and **Fit** to reset the range. Drag the ruler to scrub or use the arrow keys to step at 24 fps. Drag a track name or grip vertically to change its blend priority. Higher rows blend last. Drag a strip vertically to move it across tracks, horizontally to retime it, or diagonally to do both. Shift snaps to frames. The wheel and the top and bottom edges scroll the track list during a drag. Each gesture previews live and commits once on release. Escape cancels it. A strip arriving on a different track blends after its existing strips. Moving back during the same drag restores its original slot.

Open **NLA timeline** even in a clip-only or empty scene. **+ Add Track** selects a new empty track at the top. Click a track name or empty lane to inspect it, then choose a document clip under **Add strip at playhead**. **Remove Track** deletes the selected track and its strips. Populated tracks ask for confirmation. Each action creates one undo entry and keeps the source clips intact. Edits are disabled during Play.

The bundled package registers `mount = "timeline"` and `mount = "animation_properties"`. Both receive a callback-scoped `ctx.animation`. Its `snapshot()` returns the current mode, sample, selection, clips, tracks and strips. `channels(clip, first, count, beginTime, endTime)` reads a one-based slice of channels and only the keys in that interval. `select` and `skeleton` change workspace state. `edit` stages one change per callback. Use `edit(nil, "add_track", name)`, `edit(track, "remove_track")` or `edit(track, "add_strip", clip, time)` for structural edits. Use `edit(track, "reorder", destinationTrack)` to move a track to the destination row and `edit(strip, "move", start, finish [, destinationTrack, position])` to retime or transfer a strip. The optional one-based insertion position defaults to the end of the destination track. Resolve the current parent from each new snapshot during a transfer. Track mutes, strip fields and cancellations use the same method. The host checks the document generation and record IDs, applies successful previews and owns the history entry. [Bindings](TimelineView.cpp) · [Host](Timeline.cpp) · [Panel tests](Tests/Timeline.cpp)

##### Timeline players on nodes

Two doors can use one opening sequence. Trigger door A, then trigger door B half a second later. Pausing A holds its pose while B continues. A director node can also control several targets together by assigning each clip slot explicitly.

Select a node and choose **Add Component → Timeline**, then **Edit Timeline**. In the docked Timeline, **Player settings** opens the component inspector. Choose another player's sequence to share its tracks. Matching takes bound to the new owner resolve automatically. Use **Clip bindings** for other targets. Unbound slots are labelled in the Timeline and block cooking. **Make unique** gives the player a private copy of the tracks and strips while retaining its bindings. Removing the last player leaves a populated sequence in the selector as **Unassigned**.

The panel follows node selection. Choosing a player from the dropdown pins it until you clear **Pin**. **Loop** beside the preview controls is temporary. **Loop by default**, **Autoplay in Game**, **Start offset**, **Playback speed** and **Priority** are saved. Higher priorities apply last. Equal priorities use ascending component ID. Sources without authored NLA remain available for manual audition. Legacy documents attach their tracks to the first available root on open, creating a node if needed.

Lua behaviours obtain session-local handles using the same node IDs as `foundation.body`. A missing player returns `nil, diagnostic`. The handle also provides `time()`, `duration()`, `playing()`, `pause()`, `seek(seconds)` and `stop()`. Seeking clamps the time and holds that pose. Stopping returns to the initial offset and releases the channels.

```lua
local foundation = require("foundation")
return {
    start = function(self)
        self.player = assert(foundation.timeline(self.node))
        self.player:play()
    end
}
```

[Lua scheduler](Data/Packages/Timeline/sequence.lua) · [Player evaluation](TimelineEvaluator.cpp) · [Gameplay handles](PlaySession.cpp) · [Shared sequence tests](Tests/Timeline.cpp)

| Owner | State |
| --- | --- |
| Sequence | A document-local ID groups reusable tracks and strips. Each distinct source clip defines a slot labelled with its take and original target. |
| Timeline component | A node's sequence reference, slot bindings, autoplay, initial offset, speed, loop and priority. Default the primary target to the owner. Resolve clips against each player's targets using Step 1c. |
| Player instance | Local time, play state and resolved strip indices keyed by component ID in the preview world or Play session. These transient values stay out of document history. |
| Lua Timeline panel | Follow the selected component or pin one. Show which sequence is shared, offer **Make unique** for local edits and keep source-clip audition separate from player transport. |

- [x] Migrate existing document tracks to one sequence on a normal scene node. Preserve strip IDs, ordering, bindings and startup behavior. New placements with authored NLA get their own player. Adding a bare clip binding should never start another clock.
- [x] Advance active players from one host tick per world, even with the panel hidden. Give Lua behaviours checked player handles for play, pause, stop and seek. Global Pause and Step govern the Play session. Scrubbing changes only the inspected player’s local time.
- [x] Collect samples from every player before applying animation. [SamplePose](Scene.cpp) resets local poses, so calling it separately for each player would erase earlier contributions. Apply the animation baseline once, blend by explicit player priority with a stable component-ID tie break, preserve track ordering within each sequence and propagate the combined pose. Paused players keep contributing. Stopped players release their channels.
- [x] Keep the existing transport service for editor tools scoped to the inspected player. Runtime handles stay bound to their component across selection changes. Keep scheduling and transport policy in the Lua package and batch native sampling in the host.
- [x] Verify staggered starts, independent rates, pause, seek and stop on two players sharing one sequence. Check shared edits and **Make unique**, conflicting writes, hidden-panel playback, append, Undo/Redo, legacy scenes and source-free cooked playback.

##### Clip drops, gameplay markers and scripted tracks

Drag an **Animation Clip** from Assets to a clip lane. The pointer sets the strip start. The lane uses the inspected player's resolved target when all strips agree. For an empty, unbound or mixed lane, choose a hierarchy and click **Bind and add strip**. Resolving the take, binding it and placing the strip share one undo entry.

Use **+ Markers** and **+ Marker at playhead** to add gameplay events. Edit the name and time in the Inspector. Each Game player collects markers in chronological order over the interval from its previous time (excluded) to the new time (included). At a wrap the end marker precedes time zero. Ties retain track and authoring order. Preview, seek and initial positioning are silent. Drain the previous tick's events from one behaviour during `fixed_update`. Each call consumes one event and the next evaluation replaces the list.

```lua
function behaviour.fixed_update(self)
    for name, seconds in self.player.next_marker, self.player do
        self:handle_marker(name, seconds)
    end
end
```

Use **+ Light fade**, choose **Target light** and edit the time range and power endpoints. Each player binds its own light. The [LightFade package](Data/Packages/LightFade/track.lua) samples absolute time in the inclusive range. Outside it the light returns to its underlying power. Mute, stop and source audition also release the override. Saving always uses authored power.

Installed sibling packages can supply a `track.lua` entry. Timeline loads these in path order in both VMs and passes each entry a registration function. A definition supplies a unique type, label, duration, numeric defaults, a lane description, an inspector and a sample callback. The host resolves the bound light and applies staged power writes in player order. Missing targets and unavailable track types are labelled in the panel and skipped during sampling. Their stored parameters and bindings survive saving and cooking. Reload Timeline after installing or removing a track package.

##### Panel and track integration

- [x] Read document clips, visible channels, key times, tracks and strips through checked references and draw them on the [scriptable canvas](#1d-scriptable-editor-ui).
- [x] Drag a clip from Assets onto a sequence track to create an undoable strip. Resolve the track's slot through the inspected Timeline component and prompt for a target when unbound.
- [x] Mount the [Lua panel](Data/Packages/Timeline/panel.lua) and [Animation properties](Data/Packages/Timeline/properties.lua) in both tabs. Support source clip selection, channel keys, NLA strips, mute, solo, ruler, scrubbing, frame stepping and loop controls. In Play, show the live sample and follow Pause and Step.
- [x] Route timing, trim, rate, cyclic playback and influence edits through native history. Reorder tracks and move strips between them with live preview, one commit on release, and full restoration on cancel. Scrubbing and selection leave the saved checkpoint intact.
- [x] Add authored sequence markers and a cursor per player. Deliver gameplay markers once per forward crossing, including wraps. Keep scrubbing and seeking silent.
- [x] Prove track extensibility with a second package that registers a light-power fade with editable endpoints. Persist bindings and parameters, diagnose missing targets, and preserve unknown track data when its package is unavailable.
- [x] Add and remove NLA tracks and insert document clips through the Inspector. Preserve IDs and strip data through history and save/reopen.
- [x] Retire the native Timeline and Animation Inspector controls and the preview and Play scheduler fallbacks. Keep testing playback with Timeline hidden and Tri-Light controlling transport after reload.

#### 2b. Bind skinned meshes through Armature

Each skinned mesh node has an **Armature** component. All its primitives use the same **Root bone**. Body and clothing can point at the same hierarchy while retaining their respective vertex weights, joint order and inverse bind matrices. Rigid geometry needs no Armature. The source root comes from the glTF skeleton when valid, otherwise from the lowest common ancestor of the skin's joints. Legacy skins without any common ancestor retain their original joint list.

In **Object → Armature**, choose a compatible root or **Restore imported root**. The binding checks root identity for named joints, the relative paths of weighted bones and their intermediate transforms. Extra destination bones are allowed. The component saves node IDs so a later rename leaves the binding intact. Removing or unbinding Armature shows undeformed geometry. A missing assigned hierarchy produces a diagnostic and blocks cooking until repaired. Rebinding assumes compatible bind poses and does no retargeting.

```lua
local rig = ctx.document:nodes("hero_hips")[1].object
ctx.document:edit("Bind clothing", function(tx)
    local armature = ctx.selection:component("Armature") or tx:add_component(ctx.object, "Armature")
    tx:set(armature, "root", rig)
end)
```

[Root matching and pose bindings](Armature.cpp) · [Document tests](Tests/Document.cpp) · [Lua tests](Tests/ScriptPackage.cpp)

#### 3. Expand gameplay animation scripting

##### Animator playback

**Timeline → Animator → Armature** is the playback path for animated rigs. Importing a rig with keyed bones or binding its first external take adds an **Animator** on the rig container. Meshes that share a skeleton share its Animator. The initial clip is empty so an imported Timeline can play its authored strips immediately. Choose a clip for independent playback or leave state selection to Lua.

Timeline resolves each strip's clip binding, then routes its channels to the nearest Animator in the target hierarchy. The Timeline and target can live on different nodes. A single take can drive several rigs and ordinary scene transforms such as a camera. Each Animator publishes one local pose. Each mesh's Armature reads the resulting world transforms from its bound root and joints. Rebinding an Armature follows the destination skeleton's Animator.

Object properties show Timeline's Animator targets, the number of Armatures using each Animator and the driver on each Armature. Removing an imported Animator releases its rig channels and persists across reopen. Add Animator back on the rig root to resume. In **Assets**, use **Bind to instance** for external takes. A Lua Behaviour on the same node can choose states and request transitions. Each Animator has its own clock. An Animator can run without a Timeline component or package.

```lua
local game = require("foundation")
return {
    fields = {idle = {type="Clip"}, walk = {type="Clip"}, hand = {type="Node"}},
    start = function(self)
        self.actor = assert(game.animator(self.node))
        self.grip = assert(self.actor:bone(self.hand))
        self.actor:play(self.idle)
        self.moving = false
        game.bind_action("walk", "W")
    end,
    fixed_update = function(self, dt)
        local moving = game.down("walk")
        if moving ~= self.moving then
            self.actor:crossfade(moving and self.walk or self.idle, 0.2)
            self.moving = moving
        end
    end,
    late_update = function(self, dt)
        local x, y, z = self.grip:position()
        -- The world position includes Timeline overrides and movement from this physics step.
    end
}
```

| Lua method | Effect |
| --- | --- |
| `play(clip [, phase])`, `play()` | Start a take at a normalized offset, or resume the current motion. |
| `pause()`, `stop()`, `playing()` | Hold the current pose, release it and reset the clock, or query playback. |
| `speed([value])`, `loop([enabled])` | Read or set playback rate (0–100) and looping. |
| `time()`, `duration()`, `phase()` | Read clip-relative seconds, duration and normalized progress. |
| `seek(seconds)`, `phase(value)` | Clamp to the motion range, cancel the transition and hold the resulting pose. |
| `crossfade(clip, seconds [, phase])` | Advance both motions and fade over the requested duration. An interrupted transition starts from its blended pose. |
| `blend({{idle, 1-t}, {walk, t}})` | Normalize positive weights and synchronize takes at the current phase. The weighted duration controls the cycle. |
| `parameter(name [, value])` | Read or set a branch value in [0, 1] while preserving normalized phase. |
| `tree()` | Resume the authored tree at the current phase after playing or blending other clips. |
| `layer(name [, weight])` | Read or set one layer's weight in [0, 1]. |
| `mask(name, bone, weight [, children])` | Set a rule on a joint handle. Children inherit by default. Pass nil for weight to remove a rule, or nil for bone to clear the mask. |
| `bone(node)` | Return a joint handle for this hierarchy or `nil, diagnostic`. Its `position()` returns world x, y and z. |

Gameplay clips use typed handles. A take shared by two actors resolves to each actor's bound copy, including in portable and cooked scenes. A missing binding fails before changing the active motion. Unkeyed channels contribute their rest values during a blend. Timeline applies its strips in order over the gameplay pose. Each strip takes over only its keyed channels at its influence. When a cue releases a channel the Animator's current pose is already available. Markers can request explicit state changes through a behaviour.

[Playback and Lua controls](Animator.cpp) · [Pose mixer](Scene.cpp) · [Runtime tests](Tests/Timeline.cpp)

##### Blend trees, layers and masks

Select a rig and open **Animator → Edit Blend Tree, Layers & IK** in Object properties. The [Animator panel](Data/Packages/Animator/editor.lua) is also available from Window. **Apply** saves the draft in one undo step. **Revert** discards it. Apply before switching actors.

- **Blend Tree** replaces the initial clip when present. Click a leaf to choose a take or split it into two motions. Click a branch to name its parameter and change the balance. Zero selects A, one selects B. A leaf's weight is the product of branch weights along its path. The diagram shows these authored weights. Drag the background to pan. **Use initial clip** clears the tree.
- **Layers** apply from top to bottom after the base mix, before Timeline. They sample the same normalized phase as the base. If there is no base, the first layer sets the cycle duration. Override interpolates keyed channels. Additive adds local position and scale deltas and composes the weighted local rotation delta. Choose rest pose for a pose offset or first frame to subtract a clip's starting pose.
- An empty mask affects all keyed channels. Once a bone is listed, uncovered channels have zero weight. A more specific rule can exclude a child from an inherited branch. The layer and bone weights multiply. Each actor has independent runtime settings. Changes during Play leave the authored scene intact.

For example, name a branch Speed, create an additive layer named Reach, and expose a Node field named shoulder in a Lua Behaviour.

```lua
local actor = assert(game.animator(self.node))
actor:parameter("Speed", 0.65)
actor:layer("Reach", 0.8)
actor:mask("Reach", assert(actor:bone(self.shoulder)), 1, true)
```

Editor scripts can read a copy using `ctx.object:mixer()` and submit it with `tx:set_mixer(ctx.object, settings)` inside a document edit. The tree is a preorder list of parameter/value branches and clip ID leaves. Every branch has two children. Each layer holds a name, clip ID, weight, additive and first_frame flags, and a mask of bone ID, weight and children entries. The editor accepts up to 32 leaves and 32 layers per Animator.

##### Inverse kinematics

Select the rig and open **Animator → Edit Blend Tree, Layers & IK → IK**. Add a **two-bone IK** constraint, choose a hand or foot as the tip and assign a target node. The two parent joints form the rest of the chain. Open a node field and type part of its name. Enter chooses the first match. Alternatively, click the eyedropper and click the object in a viewport. Temporary rings mark eligible joints and empty transforms. The rig stays selected. A miss lets you retry. Escape or right-click cancels. A pole node sets the bend direction. Automatic mode uses the incoming bend plane and falls back to a perpendicular direction for a straight chain. **Add aim** rotates a joint so its chosen local axis points toward the target. Use **Apply** to save the constraints together. Edit preview evaluates them after Timeline. In Game they run after the base mix, layers, Timeline, physics and all `late_update` callbacks.

The [native solver](IK.cpp) captures every node target before the first constraint runs. It processes constraints in list order, updating descendant transforms and preserving physics-owned transforms. The resulting pose feeds all Armatures and views. Weight zero releases the chain. Partial weights interpolate local rotations from the current tick's incoming pose. An unreachable two-bone target clamps to the nearest reachable distance. The solver requires three consecutive joints, nonzero link lengths and uniform scale magnitude on the upper joint. A scaled or rotated character placement is supported. Solves skip invalid geometry and chains containing physics-owned joints.

Enable **Lua gizmos** in the viewport and select the rig, a joint, the target or the pole. Gray shows the input pose, cyan shows the solved chain, yellow connects the bend to its pole, and the target cross turns red outside the reach envelope. The [Animator package](Data/Packages/Animator/editor.lua) draws read-only guides through `g:ik()` and `g:polyline()`. No viewport drag handles are needed.

A Lua Behaviour can control an authored constraint by name. For example, create a two-bone constraint called Foot and assign the tip node to the Behaviour's foot field.

```lua
local game = require("foundation")
return {
    fields = {foot = {type="Node"}},
    start = function(self)
        self.leg = assert(game.animator(self.node):ik("Foot"))
    end,
    late_update = function(self, dt)
        local x, y, z = game.position(self.foot)
        local hx, hy, hz = game.raycast(x, y + 0.3, z, 0, -1, 0, 0.8, "static")
        if hx then
            self.leg:target(hx, hy + 0.05, hz)
            self.leg:weight(1)
        else
            self.leg:weight(0)
        end
    end
}
```

| Runtime API | Effect |
| --- | --- |
| `actor:ik(name)` | Find an authored constraint by name. Returns nil if missing. |
| `actor:two_bone(upper, middle, tip)` | Create or reuse a Play-only reach constraint from three checked bone handles. |
| `actor:aim(bone [, x, y, z])` | Create or reuse a Play-only aim constraint. The default local axis is +Z. |
| `constraint:target(node)`, `:target(x, y, z)` | Follow a live Node or use a fixed world point. Passing nil disables the target. |
| `constraint:pole(node)`, `:pole(x, y, z)` | Set a two-bone bend guide. Passing nil restores automatic bending. |
| `constraint:weight([value])`, `:reachable()` | Read or set a weight in [0, 1]. Reachability describes the most recent solve, or nil if skipped. |
| `game.position(node)` | Read world X, Y and Z. |
| `game.raycast(x, y, z, dx, dy, dz, distance [, group])` | Return hit XYZ, normal XYZ, Node ID and hit distance, or nil on a miss. Groups are static, moving and all (default). |

- [x] Add per-rig Animator playback, typed Clip fields and script-controlled transitions.
- [x] Author nested blend trees, additive and override layers, and per-joint masks in Lua. Check the mixer in Play, portable documents and cooked scenes.
- [x] Mix synchronized gameplay clips and verify independent actors, Timeline takeover and release in Play and cooked scenes.
- [x] Add checked joint references, world position queries and a post-physics `late_update` callback.
- [x] Add filtered Jolt raycasts, two-bone and aim solvers and per-constraint weights. Publish the final solved pose once for all views. [Gameplay callbacks](Gameplay.cpp) · [Jolt queries](../Source/Physics/JoltPhysicsWorld.hpp)

- [ ] Expose general-purpose vector and quaternion operations to gameplay scripts. IK currently accepts coordinate triples.

#### 4. Prove it in Character Playground

- [ ] Start with one GLB containing a rig and in-place idle, walk and run clips. Drive a Jolt character controller and follow camera from Lua. Blend by measured speed, then add foot placement on slopes and a movable look target. Show active clips, weights and foot probes through package inspectors and gizmos.
- [ ] Pause, step and inspect the same character in Game and Edit. Stop and verify the authored pose, history and preview time. Profile CPU skinning, dynamic geometry uploads and acceleration structure updates before deciding on GPU skinning.
- [ ] Extend the sample with masked and additive layers and root motion as needed. Exercise a separately imported clip on a compatible skeleton before tackling general retargeting.

#### 5. Package a desktop demo

- [ ] Run the same sequence and behaviour code from a cooked FSCN in the standalone Player. Bundle runtime modules, startup scene and shaders. Compare sampled poses and marker order against Editor Play at matching ticks on a machine without the Editor or source assets.

### Phase 2 acceptance

- Reopen an edited Marble Course, steer into the bumper, then go around it and reach the finish. Confirm focus loss clears movement, R restores the spawn pose, Pause and Step advance physics with the session clock, and Stop preserves the authored scene and history.
- Steer the marble away from spawn, pause and pick it in Edit. Frame the selection and compare its world position in Properties and the Lua Console. Open Timeline, step once, then stop. Check the same tick is visible across views and the marble returns to spawn.
- Author a light fade entirely in Lua, bind the sequence to two different lights, and scrub forward and backward. A seek and continuous playback to the same time produce the same sampled values. A gameplay marker fires once on a forward crossing and stays silent while scrubbing.
- Move a strip in the Lua panel. Undo from the native menu, Redo from the palette, then save and reopen. Verify timing, stable bindings, and the rendered pose, including for a trimmed, looping animation with a nonzero source start.
- Reopen a warm project from cached artifacts. Change one source texture and reimport. Check that the material override and Lua binding survive and the unchanged mesh stays cached.
- Change a Tri-Light lamp’s power and leave the document unsaved. Enter Play, trigger a scripted light fade, pause, and step one tick. Stop and check the authored power, selection, preview time, dirty indicator, and next Undo label. Play again and check that the cue starts from its initial value. Run the same cue from a copied Player build on another desktop without the Editor or source GLB and PNG files.

The marble course and renderer grab-and-throw Example now share the native Jolt world. A future grab-and-throw script can build on ray queries, impulses and pointer input. [Shared Jolt physics interface](../Source/Physics/JoltPhysicsWorld.hpp)
