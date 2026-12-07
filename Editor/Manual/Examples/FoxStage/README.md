# Fox Stage — Lantern Trail

Follow the firefly and light three lanterns as quickly as you can. The firefly gets faster after each success.

Open **FoxStage.fndoc** in Foundation Editor. Press **F5** and click in **Game**. The timer starts with your first step. The fox stops automatically at each lantern.

| Key | Action |
| --- | --- |
| **W** | Hold to walk. Release to look around. |
| **R** | Hold to run. Takes priority over W. |
| **E** | Hold on the trail to watch the firefly. At a lantern, release and tap when the firefly is inside the gold ring. The Game bar shows **E now!** |
| **Space** | Restart from the trailhead. Your best time survives until you stop Play. |

After a miss, wait for the next crossing and try again. Once the lantern glows, keep moving. Use **Shift+F5** to return to the original scene.

## How it works

[FoxController.lua](Assets/FoxController.lua) runs on **root**. The Animator crossfades between Survey, Walk and Run over 0.2 seconds. The **Watch firefly** aim constraint rotates the head along its local +X axis. Lua fades its weight after the base animation plays.

The fox and camera share **Trail dolly**, whose Timeline moves one metre along +Z per second. Lua seeks this sequence based on input and clamps progress at each lantern. The firefly has an independent hover sequence. The script checks its last displayed height when you tap E and plays the matching lantern's ignition sequence.

To tune the course, move a lantern along Z within the 18-metre dolly range. Keep all three in order and their rings at the same height. To change the difficulty, adjust the hover speed or the 0.17-metre tolerance in the controller.

Select **Brook mist** in Hierarchy to adjust the fog behind the trail. Under **Volume**, change **Density scale** for visibility or **Scattering albedo** for tint. The scene embeds an 8 × 16 × 16 density grid that thins toward the treetops and the near bank. The volume stays fixed as the camera moves.

## Build and test

Copy the whole project with its `.meta` sidecars. Foundation rebuilds the local Library. With Editor and SceneCooker on your path, you can launch, import or cook from this folder.

```text
Editor --project FoxStage.fndoc
Editor --batchmode FoxStage.fndoc
SceneCooker FoxStage.fndoc FoxStage.fscn
```

The **EditorFoxStage** CTest drives both the editable project and a cooked copy through misses, successful taps, completion and restart.

To rebuild the geometry, run `blender --background --factory-startup --python Woodland.py` from this folder, then repeat the batch import. The generator was tested with Blender 5.3. The scene document supplies the materials, placements, lights, camera and animation bindings.

## Credits

The [Khronos Fox](https://github.com/KhronosGroup/glTF-Sample-Assets/tree/main/Models/Fox) GLB is unchanged. PixelMannen created the model in 2014 ([CC0](https://creativecommons.org/publicdomain/zero/1.0/)). tomkranis rigged and animated it in 2014. @AsoboStudio and @scurest converted it to glTF in 2017 ([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)). See [the original license](LICENSE.md) and [metadata](metadata.json).

This scene scales the rig, adds separate eyes attached to the head and drives the original animations with Lua and IK. [Woodland.py](Woodland.py) generates the woodland, firefly and lanterns.
