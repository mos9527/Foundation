# Lightwell

Open [Lightwell.fndoc](Lightwell.fndoc) and press **F5**. With Game focused, the first SDL gamepad works automatically, even if you connect it during Play. Button names below use the Xbox layout. For mouse look, click the Game image to capture the mouse and press **Esc** to release it. Press **Shift+F5** to stop Play.

## Try the lighting experiment

Stay at the starting position and press **E** or **Xbox X**. The shutter slides open over 2.4 seconds. Watch the shaded faces of the white blocks and the plaster beside the three ochre stripes. The terracotta fins on the right bounce warm light back into the hall. Press the same button again to reverse the shutter, even while it is moving.

Aim at a white box within four metres. When the dot turns amber, tap **E** or **Xbox X** to pick it up. Move it through the sunlight or carry it into another room, then tap again to drop it. The box stays physical and releases if it gets caught behind a wall or too far away. Look away from the boxes with empty hands to operate the shutter.

Play requests Realtime PT when ray queries are available and falls back to Raster otherwise. Auto exposure is enabled. For a fixed comparison, release the mouse and turn off **Auto exposure** in the Game view inspector. Switch rendering modes from the viewport toolbar. For a clean view, toggle **Game gizmos** in the Game bar.

Walk through the doorway on your left into the blue gallery. Turn left again for the central atrium or head straight to the sunlit arcade. Cross the courtyard to the red gallery. The low passage at the back leads around the concrete partition and returns to the service hall. Try the same route with the flashlight on.

| Keyboard and mouse | Xbox | Action |
| --- | --- | --- |
| WASD | Left stick | Walk and push the porcelain blocks |
| Mouse / arrows | Right stick | Look around |
| Hold Left Shift | Press and hold left stick (LS) | Sprint |
| Space | A | Jump |
| E | X | Drop the held box, pick up the targeted box, or operate the service hall shutter |
| F | Y | Toggle the flashlight |
| G | D-pad up | Outline the shutter and its travel, label its position and mark the blocks |
| R | View | Return to the starting position and reset the blocks, shutter and flashlight |

## How it works

[Walker.lua](Assets/Walker.lua) runs on **Eye**. The camera [follows the interpolated position](../../Lua.md#following-a-physics-body) of a rolling Jolt sphere. Mouse look controls yaw and pitch every frame. The flashlight is a spot light parented to the camera, so it follows the same motion.

The floor and walls use static box colliders. The three dynamic blocks share one mesh. Their guide markers use `body:render_position()` to stay aligned between physics ticks. Grabbing and carrying use the simulated positions. The shutter moves above the walking area, so it only needs a visual transform.

The HUD and guides use [Game gizmos](../../Lua.md#game-gizmos). The shutter outline shows through the ceiling. The small spheres above the movable blocks disappear behind walls. All drawing is optional and gameplay continues with the overlay hidden.

## Build and test

Keep the scene and Assets folder together, including the metadata sidecars. The checked-in project runs without Blender. From this directory with the built executables on PATH, run

```text
Editor --project Lightwell.fndoc
Editor --batchmode Lightwell.fndoc
SceneCooker Lightwell.fndoc Lightwell.fscn
```

The **EditorLightwell** CTest runs the editable project and its cooked copy with the source assets hidden. **EditorImmediateUI** tests the drawing callback, coordinate projection and handle lifetime.

[Lightwell.py](Lightwell.py) generates the geometry, colliders, materials and bindings. To regenerate from source, run the command below in a working copy. It replaces Gallery.glb and Lightwell.fndoc, including any edits made to the scene. The generator was tested with Blender 5.3.

```text
blender --background --factory-startup --python-exit-code 1 --python Lightwell.py -- Editor
```
