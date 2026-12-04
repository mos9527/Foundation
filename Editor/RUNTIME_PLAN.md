# Foundation Editor runtime plan

Build toward an editable Example that someone can open, change, play, and run in a standalone desktop Player. Implement native Undo/Redo first. Then give Lua packages the same document and runtime services used by the Editor. Timeline is the first package and the first test of that boundary.

## Phase 1 — Native document editing and Undo/Redo

**First patch.** Move a light with the existing transform gizmo. Show the movement in every viewport during the drag. On release, add one **Move Light** entry to the document's history. Undo and Redo must reproduce the two authored transforms. Escape must cancel the drag. This exercises a real editing path before migrating the rest of the Editor.

The native Editor now tracks authored edits separately from the frame loop's pose updates. Playing or scrubbing an animation leaves the saved checkpoint intact. A `.fndoc` stores authored records, persistent IDs, and one copy of each shared mesh or texture payload. Version 2 adds an optional node tag. Version 1 files open with empty tags. Save As creates an editable document from an imported scene. Reopening it starts a fresh history. [Document history](Document.cpp) · [Save and Open](DocumentFile.cpp)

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

Planned Editor polish includes hierarchy visibility controls and modifier-key multiselect, with grouped visibility edits using document history. [Hierarchy polish](PLAN.md#planned-hierarchy-polish)

## Phase 2 — Lua integration, Timeline, and the Player

**First patch.** Open a Lua package from the Editor, register a command that changes a selected light through a document transaction, then undo it with the native Edit menu. A Lua error midway through the edit must leave the document untouched and report the package, source location, and error in the Editor console. The history entry stores data and remains usable after the package is reloaded.

### Using Lua packages

The Editor loads the bundled Tri-Light package at startup. To switch packages, choose an entry `.lua` file through **File → Open Lua package**, drag it into the Editor, or pass its path on the command line. The Editor hosts one active package. **File → Reload Lua package** evaluates its source and modules in a fresh Lua 5.5.1 VM. Registrations switch together after a successful load. Reload preserves open panels by ID and preserves document history. A module such as `require("lighting.units")` resolves to `lighting/units.lua` under the entry directory. Lua `print` output and errors appear in **Window → Console**.

Run **Create Tri-Light Rig** from F3 or **Window → Tri-Light**. The command places a rig at the selected object's world pivot, or the world origin with an empty selection. It selects the rig so the transform gizmo moves all three rectangular lights together. Select a child to adjust one light with the gizmo or Inspector. Each lamp initially faces the rig center. The colored guides continue to connect each lamp to the rig's pivot as you edit. Rotation remains under the artist's control. Toggle **Lua gizmos** in the viewport overlay menu to hide the guides. Saved lights render with any package active. [Tri-Light source](Data/Packages/TriLight/editor.lua)

Select the rig root to open **Object → Three-Point Lighting**. Drag **Key power**, **Fill power**, or **Rim power** to edit that child light. A drag previews live and adds one Undo entry on release. Escape cancels it. With a playable animation, **Preview lighting cue** seeks the current NLA timeline or source clip to 1.5 seconds and starts playback. Seeking clamps to its time range.

| Package API | What the host provides |
| --- | --- |
| `editor.command(id, title, function(ctx) … end)` | An action registered at load time and searchable in F3. `ctx.selection:component("Light")` returns a checked light reference or `nil`. |
| `ctx.document:edit(label, function(tx) … end)` | Staged reads and writes through `tx:get(light, "power")` and `tx:set(light, "power", value)`. Each changed edit creates one native history entry when the command succeeds. An uncaught command error discards all its staged edits. |
| `editor.panel(id, title, function(ctx, ui) … end)` | A native dockable window listed under Window. Each draw describes its contents with `ui:text(text)` and `ui:command(id)`. `light:get("power")` reads the current value. The Editor renders the controls and dispatches a clicked command after the draw callback returns. |
| `editor.inspector(id, {tag = tag, title = title}, function(ctx, ui) … end)` | A searchable Object section for the selected node with this saved tag. The callback can describe text, command buttons, and bound properties. `ctx.object:child_with_tag(tag)` returns the first direct child with that tag in document order, or `nil`. Use `node:component("Light")` to get its light. |
| `ui:property(label, light, "power")` | A native power control in an inspector section or dockable panel. It edits the referenced light through the same widget and history gesture as the built-in Light section. The light owns the saved value. |
| `ctx.services:find("timeline.transport", 1)` | Returns the active document's native preview transport for the duration of this callback. Unknown services, unsupported versions, an empty playback range, and still-image rendering return `nil`. |

Read the preview time in seconds with `transport:time()`. In a command, `seek(seconds)` clamps the time and pauses, `play()` starts playback, and `pause()` leaves the current time in place. Calls within a command see its pending transport changes. A successful command publishes them to the workspace, and a failed command discards them. These operations leave document history and the saved checkpoint intact.

| Scene and viewport API | What the host provides |
| --- | --- |
| `tx:create_node{ name, tag, position, aim_at, light, children }` | Creates a native subtree in the active edit. Only `name` is required. Position and optional aim target are in the parent's coordinates. Local −Z points at the target on creation. A light descriptor takes a type (`directional`, `point`, `spot`, `disk`, or `rect`), an optional linear RGB color and optional nonnegative power. The last created root becomes selected when the command succeeds. |
| `ctx.selection:position()`, `ctx.document:nodes(tag)` | Read the selected world pivot or `nil`, or find live nodes by their saved tag. Each match contains its tag, visibility, evaluated world position and pivot, and the same fields for its parent when present. |
| `editor.gizmo(id, function(ctx, g) … end)` | Calls a read-only provider once per frame with visible scene views and Lua gizmos enabled. `g:polyline({p1, p2, …}, {r, g, b, a})` draws connected world-space segments in each view using its camera and depth fade. Coordinates are XYZ arrays and RGBA is in [0, 1]. A failed provider drops its output and logs a traceback once. Reload the package to enable it again. |

Lua describes panel and inspector contents. The Editor owns docking, widget lifetime, keyboard focus, command access through F3, and undoable edits. Additional component properties can use the same binding as light power. A clipped canvas with pointer input would support graphical tools. Package entry files are trusted local code and callbacks run synchronously on the Editor thread.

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

### Implementation order

1. **Embed Lua and bind the Phase 1 services.** Load runtime and Editor package modules through their respective hosts. Persist declared component fields and per-instance binding references. Keep transient Lua objects scoped to their world. Resolve typed references once when binding and diagnose missing targets with the sequence, slot, and expected type.
2. **Separate authored, preview, and Play state.** Instantiate a mutable Play world from the document and share immutable assets. Stop releases Play-owned state and reveals the authored scene. Scripts can drive kinematic targets, physics supplies dynamic-body poses, and animation contributes to the channels it owns. Reset and evaluate sampled output layers from their baseline on each seek. The current evaluator combines strip scheduling, channel sampling, and world-transform propagation. Extract those responsibilities while preserving initial pose preparation during asynchronous import. [Evaluator and skinning](Scene.cpp) · [Import preparation](AssetLoad.cpp)
3. **Port Timeline as an ordinary package.** Preserve NLA and source-clip preview, trim, rate, influence, mute, loop, and solo. Lua maps sequence time into active clips and weights. Native code samples the clips. Seeking computes state at an absolute time. Advancing also delivers markers crossed during playback, including across a loop boundary. Use the public track API to add a light fade with editable endpoints. [Current Timeline](Timeline.cpp) · [Imported clip and track data](../Asset/Scene.hpp)
4. **Package a desktop demo.** Run the same scripts and bindings in Editor Play and a standalone Player. Give the Player a startup scene, scripts, shaders, and reachable cooked resources. Keep the authored scene portable and map its asset IDs to target-specific payloads. Key cached artifacts by source and dependency content, import settings, cooker version, and target profile. Build the first desktop profile from the existing mesh packing and texture upload interfaces, using suitable BC7 color textures and indexed geometry where required. [Mesh cooking](../Asset/Importer/Mesh.cpp) · [GPUScene upload interfaces](../Source/Renderer/GPUScene.hpp)

### Phase 2 acceptance

- Author a light fade entirely in Lua, bind the sequence to two different lights, and scrub forward and backward. A seek and continuous playback to the same time produce the same sampled values. A gameplay marker fires once on a forward crossing and stays silent while scrubbing.
- Move a strip in the Lua panel. Undo from the native menu, Redo from the palette, then save and reopen. Verify timing, stable bindings, and the rendered pose, including for a trimmed, looping animation with a nonzero source start.
- Reopen a warm project from cached artifacts. Change one source texture and reimport. Check that the material override and Lua binding survive and the unchanged mesh stays cached.
- Press Play twice from the same authored scene. Check that Stop restores the authored values and that each run starts with fresh script and physics state. Export the project and run it on another desktop without the Editor or source GLB and PNG files.

Use the Jolt grab-and-throw Example as the next test of reuse. Its body queries, impulses, and input actions should be enough for the interaction to live in a project script. The same transaction and reference services can later support Timeline auto-key, duplicate-with-reference-remapping, and “what uses this asset?” without changing how an edit is recorded. [Jolt physics interface](../Examples/Renderer/Jolt/JoltPhysicsWorld.hpp)
