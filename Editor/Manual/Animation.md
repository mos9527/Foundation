# Animation and inverse kinematics

[Editor manual](Guide.md) · [Nodes and components](Nodes.md) · [Lua reference](Lua.md)

For skeletal animation, use a glTF or GLB with a skinned mesh, a skeleton and at least one animation that keys its joints. To try blending, use two takes bound to the same rig. To try inverse kinematics (IK), use a limb with three consecutive joints such as upper arm, forearm and hand.

## Edit shape keys

Open [Orbit](Examples/Orbit/README.md), select **Face** and expand **Properties → Object → Shape Keys**. Drag **Smile** or Ctrl-click its slider to enter a number. The slider covers 0 to 1 and numeric entry allows values outside that range. Type part of a name in the filter. **Reset** restores the imported default for one key and **Reset all** restores every key, including hidden rows. Edits support Undo and Redo.

**Weight** is the saved starting value. **Live** shows the evaluated result. A clip can animate the entire set of weights, so mute its strip or exit clip preview to see the starting expression. During Play the slider overrides one key until **Release**, a [Lua write](Lua.md#shape-keys) or the end of the session. Switch to Edit while Play runs to inspect the live values.

Import triangle meshes with glTF morph targets. The Editor reads target names from `extras.targetNames` and uses numbered names if absent. Each node starts with its own weights or the mesh defaults. Multiple materials on the same node share one set of controls. Two nodes using the same geometry can have different expressions.

Weight channels support step, linear and cubic interpolation. Preview or schedule them like transform channels. A mesh without a skeleton can use Timeline directly. For Animator playback, put an Animator on the mesh or its parent. Binding an external clip requires the same key names in the same order. Additive layers use the authored weights or the clip’s first frame as their reference.

The CPU applies position, normal and tangent deltas before skinning. For position-only targets it rebuilds normals from the surface. Deformable meshes use dynamic geometry and are excluded from baked lighting by default. Create targets and keyframes in your modeling tool and re-export the GLB to change them.

## Trace a pose through the scene

| Where to look | What the component owns | What to check |
| --- | --- | --- |
| Timeline player node | A sequence, playback settings, bindings and an independent clock | Which take is scheduled here, on which target, and at what influence? |
| Animator on the rig | Base motion, blend tree, layers, joint masks and IK constraints | What should the skeleton do between cues? |
| Armature on each skinned mesh | A root bone and a mapping from the mesh's skin to the joint hierarchy | Which skeleton deforms this particular mesh? |

Timeline can direct several actors. An Animator can also play a clip on its own. Several meshes, such as a body and a jacket, can follow one Animator through their own Armatures.

The order matters. Each tick starts with the Animator's base motion and layers. Timeline strips then contribute their keyed channels. Physics updates the bodies, Lua gets a `late_update` callback, and IK adjusts the pose before skinning. For example, a cue that keys one arm can leave the legs walking. When the cue ends, that arm returns to the current gameplay pose.

## Get a take moving

1. [Place the model](Nodes.md) in the scene. Select the rig container in Hierarchy. Importing keyed joints or binding the first external take adds an Animator. Its initial clip may be empty so Timeline can drive the rig.
2. Select a skinned mesh. Check **Armature → Root bone**. If the root is unbound, the mesh shows its bind pose. A replacement skeleton needs a compatible hierarchy. A matching display name alone is insufficient.
3. In Assets, expand the model and find an **Animation Clip**. To use a take from another compatible source, select the clip and choose **Bind to instance**. Pick the destination hierarchy.
4. For independent playback, select the bound clip on the Animator and enable autoplay. For a scheduled cue, use the Timeline steps below. If you are isolating the base animation, mute overlapping Timeline tracks first.

## Schedule a cue

Select the player node. Add **Timeline** from **Add Component** if needed, then click **Edit Timeline**. In **NLA timeline**, choose **+ Add Track**. Drop an Animation Clip from Assets into the lane. If the target is ambiguous, choose a hierarchy and click **Bind and add strip**.

Drag the ruler to scrub. Drag a strip sideways to retime it or vertically to move it between tracks. Hold Shift to snap to frames. Drag a track name vertically to change the order. Higher rows blend last. Escape cancels a drag. Removing a track removes its strips and leaves the source clips intact.

**Player settings** controls the saved clock and bindings. Two players can share one sequence and run at different times. Editing shared strips affects both. Choose **Make unique** before changing only one player's sequence. If the panel keeps showing a different player, clear **Pin**.

**Loop** beside the preview controls is temporary. **Loop by default** saves the player's loop setting. Set **Autoplay in Game** to start a player when you press F5. For a scripted cue, get its player with `game.timeline(self.node)` in a behaviour on that node. `pause()` holds its contribution, `stop()` releases it, and `seek(seconds)` holds the requested pose.

## Blend two clips

Select the rig and open **Animator → Edit Blend Tree, Layers & IK**.

1. In **Blend Tree**, click **Create blend tree**. This gives you a branch with two leaves. Click each leaf to choose its **Motion**, then select the branch and name its parameter `Speed`. On **A to B**, `0` selects A, `1` selects B and `0.5` gives each half the weight.
2. In **Layers**, add a motion if you want to override part of the pose. To affect only an arm, add a mask rule for the shoulder and include its children. An empty mask covers all keyed channels. Once a rule exists, uncovered channels have zero weight.
3. Choose **Additive** for a delta on top of the lower layers. Use the first frame as the reference if the clip begins in the neutral pose you want to subtract.
4. Click **Apply** before changing actors. The panel saves the whole draft as one history entry. **Revert** discards it.

The tree replaces the initial clip while it exists. A behaviour can set `actor:parameter("Speed", value)` with a value between zero and one. That value is a blend fraction. Convert a measured speed to a fraction before passing it in.

## Make a hand reach

1. Choose **Add → Empty node** for the target. Place it just in front of the hand. Keep it outside the driven limb so its position does not depend on the hand you are solving.
2. Select the rig again. In **IK**, click **Add two-bone IK**. Name the constraint `Reach` and pick the hand as **Tip joint**. Check the displayed chain. The first two joints should be the upper arm and forearm.
3. Use the **Target** eyedropper to pick the empty's ring. Leave **Pole** on **Automatic** initially. Set **Weight** to `1` and click **Apply**.
4. Move the target with the normal transform tool. The hand follows within reach. Farther away, the arm extends to its length limit. If the elbow bends the wrong way, add another empty on the desired side of the elbow and assign it as the pole.

Select the rig or target with script gizmos enabled to see the guides. For a head or eye, use **Add aim**, choose its joint and set the local axis that should point at the target.

## Fade the reach in Game

Save this as `Assets/Reach.lua`. [Attach it as a Lua Behaviour](Behaviours.md) on the node with the Animator. It expects the applied `Reach` constraint above. Focus Game and hold **E**. Release it to let the incoming pose take over.

```lua
local game = require("foundation")
local reach = {fields = {fade_seconds = 0.25}}

function reach:start()
    self.actor = assert(game.animator(self.node))
    self.hand = assert(self.actor:ik("Reach"), "Apply a constraint named Reach")
    self.hand:weight(0)
    game.bind_action("guide.reach", "E", "Reach")
end

function reach:late_update(dt)
    local step = dt / math.max(self.fade_seconds, dt)
    local delta = game.down("guide.reach") and step or -step
    self.hand:weight(math.max(0, math.min(1, self.hand:weight() + delta)))
end

return reach
```

If the tip is missing from the picker, check for three consecutive joints on the same Animator. If a valid chain stays still, check the weight, target, nonzero link lengths and uniform scale magnitude on the upper joint. Physics-owned joints cannot be driven by the IK solver. Check the Console for a missing constraint or an attachment on the mesh instead of the Animator.
