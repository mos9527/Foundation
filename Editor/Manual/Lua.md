# Lua reference for the Editor and Play

[Editor manual](Guide.md) · [Behaviour tutorial](Behaviours.md) · [Package tutorial](Packages.md) · [Animation and IK](Animation.md)

This is a lookup guide for the APIs used in the tutorials. In the gameplay tables, `game` means `require("foundation")` in a project behaviour. In the Editor tables, `editor` means `require("foundation.editor")` and `gui` means `require("foundation.editor.ui")`. Square brackets indicate optional arguments.

## Gameplay fields and callbacks

A project script returns a table. Declare values in its `fields` table. Call methods with `:` so Lua supplies `self`. An attachment's `self.node` is its owner's document ID.

| Declaration inside `fields` | Value on `self` during Play |
| --- | --- |
| `speed = 5`, `enabled = true`, `label = "Gate"` | A finite number, boolean or string initialized from the saved field |
| `target = {type = "Node"}` | A node ID, or `nil` when unbound |
| `walk = {type = "Clip"}` | A typed clip handle for Animator playback, or `nil` when unbound |

The field names `node`, `start`, `update`, `fixed_update`, `late_update` and names beginning with `on_` are reserved. The Editor evaluates the script to discover its fields before a game exists. Look up live objects in `start`.

| Method on the returned table | When it runs and what it receives |
| --- | --- |
| `start()` | Once per attachment after body creation. Register input and resolve handles here. |
| `update(dt)` | Once per running Play frame before any fixed ticks. `dt` is the frame duration in seconds, capped at 0.1. Use it for camera input and interactive controls. |
| `fixed_update(dt)` | Before animation and physics each tick. `dt` is 1/60 second. |
| `on_trigger_enter(other)`, `on_trigger_exit(other)` | The other body's node ID |
| `on_collision_enter(hit)` | `hit.other` is a node ID. `hit.point` and `hit.normal` are three-element arrays. |
| `on_collision_exit(other)` | The other body's node ID |
| `late_update(dt)` | After animation and physics each fixed tick, before IK |
| `on_draw_gizmos(g)` | Once per visible Game frame when Game gizmos are enabled, including while paused. See [Game gizmos](#game-gizmos). |

## Project modules and behaviour queries

Project behaviours can load Lua modules from the project's source folder. For example, save this file as
`Assets/Modules/Shift/Grid.lua` and refresh Assets. Use your project's actual source folder in place of `Assets`.

```lua
local grid = { supply = nil }
return grid
```

In an attached `Socket.lua`, the grid can hold the live instance that has power.

```lua
local grid = require("Shift.Grid")
local socket = {}

function socket:connect()
    grid.supply = self
end

function socket:powered()
    return grid.supply == self
end

return socket
```

Every behaviour in this Play session gets the same returned table. Stopping and starting Play creates a fresh
module cache. The Editor also loads modules in a separate VM when inspecting fields. Keep scene queries in
`start` or later callbacks. At the top level, define functions, constants and data that can be evaluated without
a running game. Modules can require other modules. Use case-sensitive, dot-separated identifiers and a lowercase
`.lua` extension. Each segment starts with an ASCII letter or underscore and can also contain digits.
Native module names such as `foundation` and `math` are reserved.

| Call | Result |
| --- | --- |
| `game.get_component(node, "Socket")` | First matching Lua behaviour on this node, or `nil` |
| `game.get_components(node [, "Socket"])` | All matching instances in attachment order. Omit the name for every behaviour on the node. |
| `game.find_components("Socket")` | Matching instances in scene order, then attachment order |
| `game.find_nodes("target")` | IDs of nodes with that exact tag, in scene order |

Use the script filename without its extension, or give the exact source path such as `Panels/Socket.lua` to
distinguish scripts that share a filename. A list query returns a fresh array and an empty array means no match.
The entries are the original instance tables. Calling `socket:connect()` changes the same instance that receives
callbacks. Built-in components still use their own accessors such as `game.light(node)`.

All instances and their saved fields exist before the first `start`. A peer's own `start` may still be pending.
Resolve references in `start`, then read initialized state in `update` or `fixed_update`. Cache frequently used
references to avoid scanning the scene and allocating result arrays every tick. See [Night Shift](Examples/NightShift/README.md)
for a working circuit, hoist and gate.

## Input, bodies and world queries

| Call | Result or effect |
| --- | --- |
| `game.bind_action(name, key [, label])` | Register in `start`. Pass one key or a list such as `{"Space", "GamepadFaceDown"}`. Identical registrations share an action. Conflicting bindings raise an error. |
| `game.bind_axis(name, options [, label])` | Combine optional `negative` and `positive` keys with an optional `axis`. For example, `{negative="A", positive="D", axis="GamepadLeftX"}`. |
| `game.axis(name)` | Returns a value from −1 to 1. A nonzero keyboard direction takes priority over the stick. A button action returns 0 or 1. |
| `game.down(name)`, `game.pressed(name)` | Held state and press edge. An unknown action raises an error. |
| `game.configure_view(options)` | In `start`, request Game-only defaults. `capture_mouse=true` enables click-to-look and Escape to release. `realtime_pt=true` selects Realtime PT with a Raster fallback. `auto_exposure` enables or disables metering. Omitted options keep their prior values. |
| `game.light(node)` | First light on that node, or `nil`. Use `light:get("power")` and `light:set("power", value)`. |
| `game.pointer_delta()` | Returns right-drag X and Y in Game view pixels and vertical wheel steps. With mouse capture enabled the first two values are relative motion while captured. Positive values mean right, down and wheel up. |
| `game.set_status(text)`, `print(...)` | Write Game status or send a message to the Console |
| `game.position(node)` | World `x, y, z` for a live node. An invalid node raises an error. |
| `game.set_local_pose(node, x, y, z [, qx, qy, qz, qw])` | Move a node relative to its parent in Play. The optional quaternion is normalized. Omit it to preserve rotation. Scale is preserved. Like the Play inspector, this offsets animation and updates world transforms immediately. Use a node without a physics body. |
| `game.body(node)` | Body handle if present. Check the result before calling methods. |
| `body:position()`, `body:velocity()` | Three numbers for world position or linear velocity |
| `body:render_position()` | World `x, y, z` interpolated between the latest two completed physics steps. Use in `on_draw_gizmos` for the final displayed position. |
| `game.interpolate_position(node, body)` | In `start`, register an independent node that already follows a dynamic body. At render time, apply the body's world-space translation correction to the node while preserving its rotation. |
| `body:set_velocity(x, y, z)` | Replace a dynamic body's linear velocity. Preserve the current Y component when steering horizontally under gravity. |
| `body:reset()` | Restore a dynamic body's spawn state |
| `game.raycast(x, y, z, dx, dy, dz, distance [, group])` | Use a nonzero direction and positive distance. Group is `"all"`, `"static"` or `"moving"`. Returns `hitX, hitY, hitZ, nx, ny, nz, node, distance` or `nil` on a miss. |

`update` sees this frame's presses and pointer deltas. Fixed callbacks independently receive presses and accumulated motion since the previous tick. Every behaviour in the same phase sees the same input. If several ticks run in one frame, only the first sees those presses and deltas. Handle each toggle or mouse movement in one phase to avoid applying it twice.

The focused Game view reads the first connected SDL gamepad. Losing focus clears pending input. Stick axes are `GamepadLeftX`, `GamepadLeftY`, `GamepadRightX` and `GamepadRightY`. Positive values point right or down. `GamepadL2` and `GamepadR2` range from 0 to 1. Buttons use ImGui names such as `GamepadFaceDown`, `GamepadDpadUp`, `GamepadBack` and `GamepadStart`.

### Shape keys

| Call | Effect |
| --- | --- |
| `game.shape_keys(node)` | Returns an ordered array of names, empty for a node with no shape keys. |
| `game.shape_key(node, name)` | Reads the current weight, including animation and any Play override. |
| `game.set_shape_key(node, name, weight)` | Overrides one key with a finite number until changed or released. |
| `game.set_shape_key(node, name, nil)` | Releases the override and immediately reveals the sampled value. |

Use the mesh node ID and the exact case-sensitive name shown in the Inspector. An invalid node, unknown key or non-finite weight raises a Lua error. Overrides belong to the Play session. Use `late_update` to read this tick's animation. [Orbit](Examples/Orbit/Assets/Expression.lua) demonstrates a temporary wink.

```lua
function face:late_update(dt)
    if game.down("wink") then
        game.set_shape_key(self.node, "Blink.L", 1)
    elseif self.winking then
        game.set_shape_key(self.node, "Blink.L", nil)
    end
    self.winking = game.down("wink")
end
```

### A skinned cape

In `start`, call `self.cape = game.cape(self.silk, 11)` with a skinned mesh node and its column count. See [Sunspire](Examples/Sunspire/README.md). The returned handle lives for this Play session. Call `self.cape:set_wind(x, y, z)` with a world-space air velocity in m/s up to 50 m/s. Call `self.cape:reset()` to restore the initial local lattice and clear velocity on the next physics tick.

Author the skin joints as siblings under one rigid, unscaled anchor. List them in skin order from left to right (+X) and collar to hem (−Y), with +Z pointing away from the wearer's back. Use 2–64 columns, at least two rows and at most 4096 joints. The first row follows the anchor. The remaining rows bend and move under gravity and wind. The anchor's XY plane limits motion through the back. Animate the anchor and leave the grid joints to the simulation.

### Following a physics body

Play interpolates dynamic body positions and rotations automatically. Child nodes inherit that motion.
Displayed physics motion trails simulation time by one fixed step (about 16.7 ms). Gameplay queries and
raycasts still use the simulated pose. Pause and single-step show the exact pose. Resetting or teleporting
a body clears its history immediately.

For a camera that follows a rolling ball without rolling with it, keep the camera as a separate root.
Place it at the simulated eye position and register it once for the same translation correction as the ball.
The following methods assume a `player` node field and mouse capture.

```lua
function walker:start()
    self.body = assert(game.body(self.player))
    game.interpolate_position(self.node, self.body)
    self.yaw = 0
    self:place_eye()
end

function walker:place_eye()
    local x, y, z = self.body:position()
    game.set_local_pose(self.node, x, y + 1.23, z, 0, math.sin(self.yaw/2), 0, math.cos(self.yaw/2))
end

function walker:update(dt)
    local dx = game.pointer_delta()
    self.yaw = self.yaw - dx * .0023
    if dx ~= 0 then self:place_eye() end
end

function walker:late_update()
    self:place_eye()
end
```

This lets the camera turn on frames with no physics tick. `update` runs before any pending steps, so
`body:render_position()` there can sample only up to the last completed step. The registered correction
runs after all steps. Use `body:position()` for the camera placement above to avoid applying it twice.

## Game gizmos

Implement `on_draw_gizmos` on a project behaviour to draw a HUD or world guides over Game. The **Game gizmos** switch in the Game bar is independent of the Edit viewport overlays. The drawings stay out of saved stills. A callback error disables Game gizmos for this session until you switch them back on. The simulation keeps running.

```lua
function player:on_draw_gizmos(g)
    local w, h = g:size()
    local white = {1, 1, 1, .95}
    g:circle_filled(w/2, h/2, 2, white)
    if self.target then
        local x, y = g:world_to_screen(game.position(self.target))
        if x then g:text_centered(x, y, "[E] Use", white) end
    end
end
```

The handle expires as soon as the callback returns. Redraw every frame, including when no simulation tick ran. Keep state changes and input handling in gameplay callbacks. The drawing handle has no input or picking methods. The host rejects changes to scene transforms, bodies, lights, animation, audio and status during drawing. Assignments to your own Lua variables still work.

Screen coordinates use logical pixels from the top left of the displayed image, excluding letterboxing. Drawing is clipped to that image. Colors are normalized RGB or RGBA arrays. Thickness defaults to 1 and corner rounding to 0.

| Method | Effect |
| --- | --- |
| `g:size()`, `g:measure(text)` | Return width and height of the image or text. |
| `g:text(x,y,text,color)`, `g:text_centered(x,y,text,color)` | Align the top of the text to y and its left edge or horizontal center to x. |
| `g:line(x1,y1,x2,y2,color[,thickness])` | Draw a screen segment. |
| `g:rect(x,y,w,h,color[,rounding,thickness])`, `g:rect_filled(x,y,w,h,color[,rounding])` | Draw a rectangle. |
| `g:circle(x,y,r,color[,thickness])`, `g:circle_filled(x,y,r,color)` | Draw a circle. |
| `g:world_to_screen(x,y,z)` | Return screen x and y or no values outside the view. Projection ignores occluders. |
| `g:line3d(ax,ay,az,bx,by,bz,color[,depth])`, `g:polyline3d(points,color[,depth])` | Connect two positions or an array of `{x,y,z}` points. |
| `g:box3d(x,y,z,w,h,d,color[,depth])`, `g:sphere3d(x,y,z,r,color[,depth])` | Draw a centered axis-aligned wire box with full dimensions or three great circles. |

World wires test against scene depth by default. Pass `false` for an always-visible guide. Screen drawings sit above world wires. See [Lightwell](Examples/Lightwell/Assets/Walker.lua) for a working example.

## Audio players

Call `local sound = game.audio(self.node)` to look up an [Audio Player](Nodes.md#add-a-sound-to-a-node). Missing players return `nil` and a diagnostic. An unbound clip plays silently.

| Call | Result or effect |
| --- | --- |
| `sound:play()`, `sound:stop()` | Restart the primary sound from the beginning or stop it |
| `sound:pause()`, `sound:resume()`, `sound:is_playing()` | Suspend, resume or query the primary sound |
| `sound:play_one_shot()` | Play an independent, non-looping copy with the current volume and pitch. Up to 32 one-shots overlap per session. The oldest is replaced when full. |
| `sound:set_volume(gain)`, `sound:set_pitch(ratio)` | Gain ranges from 0 to 1. Pitch ranges from 0.25 to 4 and changes playback speed. |
| `sound:set_loop(enabled)` | Repeat the primary clip until stopped or looping is disabled |

Pausing Play suspends all sounds. Stopping Play releases them. An Editor package can create an `"AudioPlayer"` with `tx:add_component` and set `clip` to a WAV asset ID or the empty string. Other fields are `volume`, `pitch`, `loop` and `play_on_start`.

## Timeline players

Get a player with `game.timeline(node)`. A missing player returns `nil` and a diagnostic. Times are in seconds.

| Call | Result or effect |
| --- | --- |
| `player:play()`, `player:pause()` | Start or resume, or hold the current contribution |
| `player:stop()` | Release the channels and return the clock to its initial offset |
| `player:seek(seconds)` | Clamp to the sequence range and hold the pose without triggering markers |
| `player:playing()`, `player:time()`, `player:duration()` | Playback flag, current time and sequence length |
| `player:next_marker()` | Consume the next marker as `name, seconds`. Returns no values at the end. |

Drain markers in one behaviour's `fixed_update`. It sees the previous evaluation's events. The next evaluation replaces the queue. Scrubbing and initial positioning are silent. At a loop boundary the end marker precedes time zero.

## Animator and IK

Get the Animator with `game.animator(node)` on the rig owner. Clip arguments below come from typed Clip fields. A take must have a playable binding on this actor.

| Call | Result or effect |
| --- | --- |
| `actor:play()`, `actor:play(clip [, phase])` | Resume or start a take at normalized phase |
| `actor:pause()`, `actor:stop()`, `actor:playing()` | Hold, release and reset, or query playback |
| `actor:speed([rate])`, `actor:loop([enabled])` | Get or set playback rate from 0 to 100, or looping |
| `actor:time()`, `actor:duration()`, `actor:phase()` | Motion time and duration in seconds, or normalized phase |
| `actor:seek(seconds)`, `actor:phase(value)` | Clamp, cancel the transition and hold the pose |
| `actor:crossfade(clip, seconds [, phase])` | Transition while both motions advance |
| `actor:blend({{idle, 1-t}, {walk, t}})` | Normalize weights and synchronize takes by phase |
| `actor:tree()`, `actor:parameter(name [, value])` | Resume the saved tree, or get or set a branch fraction |
| `actor:layer(name [, weight])` | Get or set a layer weight from 0 to 1 |
| `actor:bone(node)`, `bone:position()` | Look up a joint on this rig, then read world X, Y and Z |
| `actor:mask(name, bone, weight [, children])` | Set a layer rule. Children inherit by default. A nil weight removes the rule. A nil bone clears the mask. |
| `actor:ik(name)` | Look up an authored constraint by name. Returns `nil` if absent. |
| `actor:two_bone(upper, middle, tip)`, `actor:aim(bone [, x, y, z])` | Create or reuse a session constraint from bone handles. The default aim axis is local +Z. |
| `ik:target(node)`, `ik:target(x, y, z)` | Follow a node or use a world point. Pass `nil` to disable the target. |
| `ik:pole(node)`, `ik:pole(x, y, z)` | Guide a two-bone bend. Pass `nil` to restore automatic bending. |
| `ik:weight([value])`, `ik:reachable()` | Get or set influence from 0 to 1, or read the last solve's reachability. A skipped solve reports `nil`. |

## Editor packages and Console

A callback receives `ctx`. Check `ctx.object` before using the selection. Respect `ctx.read_only` in immediate panels. Document IDs, object handles and asset indices are different types of identity.

| Call | Result or effect |
| --- | --- |
| `ctx.object:id()`, `ctx.document:object(id)` | Convert between a selected object and its document ID. Lookup returns `nil` for zero or a missing node. |
| `ctx.selection:position()` | Selected world pivot as a table, or `nil` |
| `ctx.document:nodes(tag)`, `object:child_with_tag(tag)` | Get matching snapshots with an `object` handle, or find the first matching direct child |
| `object:component(type)`, `ctx.selection:component(type)` | Find an attachment or light on a node |
| `component:get(field)` | Read the typed value. Unbound or missing references return `nil` and a diagnostic. |
| `ctx.document:asset(type, index)` | Look up a `"Mesh"` or `"Clip"` by one-based document index |
| `ctx.document:edit(label, callback)` | Stage an undoable change. The callback receives `tx`. |
| `tx:create_node(descriptor)` | Create a node or subtree and return its root handle |
| `tx:add_component(owner, type)` | Attach a declared component or supported built-in type. For `"LuaBehaviour"` also pass the project script asset ID as the third argument. |
| `tx:get(component, field)`, `tx:set(component, field, value)` | Read or change a field. Pass a checked handle to bind a reference or `nil` to clear it. |
| `object:mixer()`, `tx:set_mixer(object, settings)` | Read an Animator settings snapshot or commit an edited one |
| `ctx.services:find("timeline.transport", 1)` | Preview transport when available. Check for `nil` before seeking or playing. |

## Register a tool and draw a field

Register commands and panels at package load time. The callback receives fresh handles on each invocation.

| Call | Purpose |
| --- | --- |
| `require("foundation").component(type, schema)` | Declare fields using `"boolean"`, `"number"`, `"string"`, `"Node"`, `"Light"`, `"Mesh"` or `"Clip"` |
| `editor.command(id, title, callback [, options])` | Register an F3 command. Set `options.add_menu` to its Add menu label. |
| `editor.inspector(id, options, callback)` | Add a section for `options.tag` with `options.title` |
| `editor.panel(id, title, callback)` | Describe a dockable panel of native properties and commands |
| `gui.panel(id, title, callback [, options])` | Draw an immediate panel. Set `options.open` for its initial visibility. |
| `ui:object_picker(label, current_id [, options])` | Return `id, changed`. Pass `0` or `nil` for an unset field. The result is a document ID. |
| `ui:with_id(key, callback)` | Give repeated controls distinct identities |
| `ui:canvas(id [, options], callback)` | Draw and handle input on a callback-scoped surface inside an immediate panel |
| `editor.gizmo(id, callback)` | Draw world-space guides with the callback's gizmo handle |

**Picker options** apply to immediate panels. `candidates` is an array of document IDs or rows with an `id` field. It filters search and viewport clicks together. `none` supplies the label of an optional clear row that returns zero. `width` sets the control width in logical pixels. Only save a change when `changed` is true. See the [complete panel](Packages.md).

## Immediate controls, canvases and viewport guides

Use these controls inside a `gui.panel` callback. Keep your values in Lua or read them from the document at the start of the frame. A label beginning with `##` provides a widget ID without visible text.

| Call | Result or effect |
| --- | --- |
| `ui:available()`, `ui:row(callback)`, `ui:disabled(flag, callback)` | Read remaining width and height, arrange a horizontal group, or disable interaction inside a group |
| `ui:text(text)`, `ui:separator()`, `ui:same_line()` | Draw text, separate groups or continue the current row |
| `ui:button(label [, width, selected])` | True on activation |
| `ui:checkbox(label, value)`, `ui:input_text(label, value)` | Return the new value and a change flag |
| `ui:combo(label, choices, index [, width])` | Return a one-based index and a change flag. Supply a valid initial index and nonempty labels. |
| `ui:slider_number(label, value, min, max)`, `ui:drag_number(label, value [, speed, min, max])` | Return value, changed, activated and deactivated. Use the last two to group a drag into one edit. |
| `c:size()`, `c:measure(text)` | Read canvas dimensions or measure a label in logical pixels |
| `c:text(x, y, text, color)`, `c:line(x1, y1, x2, y2, color [, thickness])` | Draw relative to the canvas's top left. A color can be a theme name or normalized RGBA array. |
| `c:pointer()`, `c:hit_test(x, y, w, h)` | Read local pointer state or test a rectangle. A press captures the pointer until release or cancellation. |
| `g:polyline(points, color)` | In a gizmo callback, draw connected world-space XYZ points with normalized RGBA color. The guide is read-only. |

Canvas callbacks receive `c`. Gizmo callbacks receive `ctx, g`. Use the canvas for a 2D control such as a scrubber and the gizmo for a 3D guide such as the line from a hand to its target.
