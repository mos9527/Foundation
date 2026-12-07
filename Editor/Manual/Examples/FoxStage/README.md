# Fox Stage

Open either scene in Foundation Editor, press **F5** and click in **Game**. Press **Shift+F5** to return to Edit. The two scenes share the fox rig, its animations and the woodland props.

## Firefly Hollow

Open **Hollow.fndoc**. Follow the turquoise firefly to the nearest unlit lantern. Jump into the blue crystals in any order to turn them gold. At the tallest pedestal, land on top and jump again. The clock starts when you move and stops on the third crystal. You can keep exploring after the finish.

| Control | Action |
| --- | --- |
| **W A S D** | Move relative to the camera |
| **Left Shift** | Hold while moving to sprint |
| **Space** | Jump |
| **Right-drag** or **arrow keys** | Orbit or tilt the camera |
| **Mouse wheel** or **Q / E** | Zoom in or out |
| **C** | Recenter behind the fox |
| **R** | Restart and keep the session best time |

[Hollow.lua](Assets/Hollow.lua) drives the fox pivot, the actor's facing direction and the orbit camera independently. It smooths camera translation and follows part of each jump so you can see the landing. The controller uses the island radius and three circular platform tops for collision. The perimeter leaves room for a full orbit. Trees and flowers are scenery.

The lantern nodes mark the tops of the platforms. Their child meshes and ignition sequences follow them. The paths are baked into the terrain mesh. To change the layout, update the spokes in [Hollow.py](Hollow.py) and move the corresponding nodes.

## Lantern Trail

Follow the firefly and light three lanterns as quickly as you can. The firefly gets faster after each success.

Open **FoxStage.fndoc**. The timer starts with your first step. The fox stops automatically at each lantern.

| Key | Action |
| --- | --- |
| **W** | Hold to walk. Release to look around. |
| **R** | Hold to run. Takes priority over W. |
| **E** | Hold on the trail to watch the firefly. At a lantern, release and tap when the firefly is inside the gold ring. The Game bar shows **E now!** |
| **Space** | Restart from the trailhead. Your best time survives until you stop Play. |

After a miss, wait for the next crossing and try again. Once the lantern glows, keep moving.

### How the trail works

[FoxController.lua](Assets/FoxController.lua) runs on **root**. The Animator crossfades between Survey, Walk and Run over 0.2 seconds. The **Watch firefly** aim constraint rotates the head along its local +X axis. Lua fades its weight after the base animation plays.

The fox and camera share **Trail dolly**, whose Timeline moves one metre along +Z per second. Lua seeks this sequence based on input and clamps progress at each lantern. The firefly has an independent hover sequence. The script checks its last displayed height when you tap E and plays the matching lantern's ignition sequence.

To tune the course, move a lantern along Z within the 18-metre dolly range. Keep all three in order and their rings at the same height. To change the difficulty, adjust the hover speed or the 0.17-metre tolerance in the controller.

Select **Brook mist** in Hierarchy to adjust the fog behind the trail. Under **Volume**, change **Density scale** for visibility or **Scattering albedo** for tint. The scene embeds an 8 × 16 × 16 density grid that thins toward the treetops and the near bank. The volume stays fixed as the camera moves.

**Self Shadowing** is off by default for the mist. Turn it on to let the volume absorb direct light on its way to scattering points inside the same volume. This is most visible in dense smoke or clouds. Raster, Realtime PT and Progressive PT all support the setting. Geometry shadows, attenuation through other volumes and fog along the camera ray remain active either way.

## Build and test

Copy the whole project with its `.meta` sidecars. Foundation rebuilds the local Library. With Editor and SceneCooker on your path, you can launch, import or cook from this folder.

```text
Editor --project Hollow.fndoc
Editor --batchmode Hollow.fndoc
SceneCooker Hollow.fndoc Hollow.fscn
Editor --project FoxStage.fndoc
Editor --batchmode FoxStage.fndoc
SceneCooker FoxStage.fndoc FoxStage.fscn
```

The **EditorFoxStage** CTest plays both editable scenes and their cooked copies. It checks camera control, movement, jumping, timed interaction, completion and restart.

To rebuild the geometry, run `blender --background --factory-startup --python Hollow.py` or `blender --background --factory-startup --python Woodland.py` from this folder, then repeat the batch import. Both generators use [ForestMeshes.py](ForestMeshes.py) and were tested with Blender 5.3. The scene documents supply the materials, placements, lights, cameras and animation bindings.

## Credits

The [Khronos Fox](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/Fox) GLB is unchanged. PixelMannen created the model in 2014 ([CC0](https://creativecommons.org/publicdomain/zero/1.0/)). tomkranis rigged and animated it in 2014. @AsoboStudio and @scurest converted it to glTF in 2017 ([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)). See [the original license](LICENSE.md) and [metadata](metadata.json).

This scene scales the rig, adds separate eyes attached to the head and drives the original animations with Lua and IK. [Woodland.py](Woodland.py) generates the woodland, firefly and lanterns.
