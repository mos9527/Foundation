# Building an Editor package

[Editor manual](Guide.md) · [Lua reference](Lua.md) · [Gameplay behaviours](Behaviours.md)

Build a **Focus Link** panel that stores a target on a selected node. The user can search for a target, pick it in a viewport, clear the link and undo the change. The component stores the relationship. The panel is one way to edit it.

## Start in the Console

In Edit, select a scene node and open **Window → Console**. In the **Anonymous** scope, run `ctx.object:id()`. Select a different node and run it again. Each submission gets a fresh context. The numbers identify objects in this document.

The Console is useful for a query or a single edit. A package registers persistent commands and panels when the Editor loads its entry file.

## Create the package

Save this code in `FocusLink/editor.lua` outside the project's Assets directory. Choose **File → Open Lua package** and select that file.

```lua
local foundation = require("foundation")
local editor = require("foundation.editor")
local gui = require("foundation.editor.ui")
local kind = "guide.focus"

foundation.component(kind, {target = "Node"})

editor.command("guide.add_focus", "Add Focus Link", function(ctx)
    local owner = assert(ctx.object, "Select a node first")
    if owner:component(kind) then return end
    ctx.document:edit("Add Focus Link", function(tx)
        tx:add_component(owner, kind)
    end)
end)

gui.panel("guide.focus_panel", "Focus Link", function(ctx, ui)
    local link = ctx.object and ctx.object:component(kind)
    if not link then
        ui:text("Select a node and run Add Focus Link from F3.")
        return
    end

    local old = link:get("target")
    local id, changed = ui:object_picker("Target", old and old:id() or 0,
                                         {none = "Unbound"})
    if changed and not ctx.read_only then
        local target = ctx.document:object(id)
        ctx.document:edit("Change focus target", function(tx)
            tx:set(link, "target", target)
        end)
    end
end, {open = true})
```

## Check the result

1. Select **Course camera** in the [Marble Course](Guide.md), or any node in another scene. Press **F3**, search for **Add Focus Link** and run it.
2. In **Focus Link**, pick a different node. The owner stays selected. Check **Properties → Object → Components → guide.focus**. Its `target` should match the panel.
3. Choose **Unbound** in the panel, then **Undo**. The previous target should return in both places. Run the command a second time. It should leave the existing component alone.
4. Save the scene. When you change the package source, use **File → Reload Lua package** and select the package. Reopen the panel from **Window** if necessary.

The link is data. Attaching it to a camera does not rotate the camera. An Editor command or another system must explicitly use the reference.

## Why the picker returns an ID

A node field read through `link:get("target")` returns a checked object handle, or `nil` and a diagnostic for an unbound or missing target. The widget works with IDs because a viewport click can finish on a later frame. Resolve its result inside the current callback with `ctx.document:object(id)`. Passing `0` returns `nil`, which clears a reference in `tx:set`.

If your selection is restricted, supply `candidates`. For example, inside a panel callback with a selected Animator, `ctx.object:mixer().bones` is an array of rows with an `id` field. Pass it as `{candidates = bones}` to restrict both the popup and the eyedropper. An empty array allows no nodes. Omitting the option permits all live nodes.

Use a distinct label or `ui:with_id(key, callback)` for each repeated control. Close the panel or press Escape to abandon a pending pick. Keep handles to objects, drawing surfaces and transactions inside their callback. Reacquire them on the next draw.

## Choose a UI surface

| Registration | Use it for | Callback model |
| --- | --- | --- |
| `editor.command` | A named action discoverable in F3 | Make a discrete change using `ctx.document:edit` |
| `editor.inspector` | Extra properties for nodes with a given tag | Describe native properties and commands |
| `editor.panel` | A dockable collection of native controls | Describe controls, then let the host dispatch actions |
| `gui.panel` | Search fields, immediate buttons, custom drawings and gestures | Read widget results each visible frame |
| `editor.gizmo` | World-space lines for a selected object or rig | Rebuild the guides from the current scene |

Keep a drag preview or a multi-field draft in Lua. Commit once on release or Apply. An uncaught callback error discards its staged changes. Wrapping every draw in an edit would make history follow the frame rate instead of the user's actions.

For working examples, see [Tri-Light](https://github.com/mos9527/Foundation/blob/dev/Editor/Data/Packages/TriLight/editor.lua) for an inspector and [Animator](https://github.com/mos9527/Foundation/blob/dev/Editor/Data/Packages/Animator/editor.lua) for immediate panels, drafts and IK guides.
