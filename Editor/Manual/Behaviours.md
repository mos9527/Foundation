# Your first Lua behaviour

[Editor manual](Guide.md) · [Nodes and components](Nodes.md) · [Lua reference](Lua.md)

Build a speed probe for the [Marble Course](Guide.md). It prints one message when the marble starts rolling and another when it slows down. You'll read an existing physics body without changing how the controller drives it.

## Create SpeedProbe.lua

Stop Play. Save the following as `Assets/SpeedProbe.lua` in your project. Click **Refresh** in Assets. You can also import the file by dropping it into the Editor.

```lua
local game = require("foundation")
local probe = {
    fields = {
        marble = {type = "Node"},
        threshold = 0.5,
    },
}

function probe:start()
    assert(self.marble, "Assign the Marble node to the probe")
    self.body = assert(game.body(self.marble), "Marble needs a physics body")
    self.moving = false
end

function probe:late_update(dt)
    local vx, _, vz = self.body:velocity()
    local speed = math.sqrt(vx * vx + vz * vz)
    local moving = speed > self.threshold
    if moving ~= self.moving then
        print(moving and "Rolling" or "Slowing down", speed)
        self.moving = moving
    end
end

return probe
```

## Wire it up

1. Select **Course camera**. Under **Properties → Object → Components → Add Component → Lua Behaviour**, choose `SpeedProbe.lua`. The camera is a convenient observer. It needs no collider.
2. Click the eyedropper beside `marble` and click the ball, or search for **Marble** by name. Leave `threshold` at `0.5`. Save.
3. Open **Window → Console**. Press **F5**, focus the Game viewport and hold **D**. Expect **Rolling** when the ball moves and **Slowing down** when the center bumper blocks it or you release the key.
4. Stop and set `threshold` to `10`. With the original controller speed of `5`, ordinary steering should no longer trip the probe. Restore `0.5` after the experiment.

The probe measures horizontal speed. Ignoring Y prevents the short fall at spawn from counting as rolling. The comparison with `self.moving` prints only when the state changes.

## What lives where?

- The returned table describes the script. The Editor reads `fields` to build the component UI. Keep work that needs a scene inside callbacks.
- Each attachment gets its own `self`. The host fills in `self.node` with the owner's document ID and copies the saved field values onto that instance. In this example, `self.node` is the camera and `self.marble` is the ball.
- The `body` and `moving` values set in `start` last for this Play session. Put per-instance state on `self`. Attachments can share a prototype and module-level variables.
- Use **Open Script** to edit the source. After adding or changing a declaration, stop and choose **Refresh Fields** on the attachment. Fields with matching names and types keep their authored values. Changing a default in the source therefore may leave an existing field unchanged. Start Play again to execute saved changes.

## Choose the callback by the data you need

Bodies exist before `start` runs. Each running Play frame begins with `update(dt)`. Use it for mouse look, zoom and toggles that should respond on the current frame. Multiply stick or keyboard turning speed by `dt` in seconds. Mouse deltas already measure the distance moved this frame. See [Lightwell's controller](Examples/Lightwell/Assets/Walker.lua) for an example.

After `update`, Play runs zero or more 1/60-second simulation ticks in the order below. At 120 fps, there are two calls to `update` per simulation tick. Pause suspends both. **Step** runs one `update` with `dt = 1/60` and one tick.

| Order | What happens | Typical use |
| --- | --- | --- |
| 1 | `fixed_update(dt)` | Read input, change velocity, choose animation parameters or consume the previous tick's markers |
| 2 | Animation evaluation | The Animator mixes its pose and Timeline applies its contributions |
| 3 | Jolt step, body transforms and contact callbacks | Detect the marble entering the finish pad |
| 4 | `late_update(dt)` | Read the resulting velocity or joint position and place an IK target |
| 5 | IK solve | The character reaches toward the targets set this tick |

For a trigger, `on_trigger_enter(other)` receives a node ID. For a solid collision, `on_collision_enter(hit)` receives a table with `other`, `point` and `normal`. An observer on the camera does not receive the marble's contacts. Attach a contact listener to one of the bodies involved.

## Debug one failure at a time

Try clearing the probe's `marble` field and pressing **F5**. The first assertion explains the missing assignment. Restore the binding. If the second assertion fires, check that the target has a collider and that you selected the ball rather than its parent.

If the script is missing from **Lua Behaviour**, confirm that Assets lists the file as a Lua script and refresh the catalog. **File → Open Lua package** loads an [Editor extension](Packages.md), which has a different entry point.

For a complete input example, open [MarbleController.lua](Examples/Marble/Assets/Scripts/MarbleController.lua). For a contact example, inspect `FinishZone.lua` on **Finish pad**. The [Lua reference](Lua.md) lists the signatures used by both.
