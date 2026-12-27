# Orbit

![Orbit winks while waving in Foundation Editor](Orbit.png)

Open [Orbit.fndoc](Orbit.fndoc) in Foundation Editor. Select **Face** under **Orbit** and expand **Properties → Object → Shape Keys**. Try **Smile** and **JawOpen** together. Choose **Reset all**, then press **F5** and focus Game.

The four-second **Hello** clip moves the body, head, wrist and aerial while five shape keys animate the face. Hold **W** to wink, **S** to smile and blush, or **Space** to open the mouth. Combine them and release each to resume that part of the performance. **Shift+F5** returns to the authored pose.

Switch to Edit during Play to inspect the **Live** column. **Morning star** and **Evening star** share a mesh without a skeleton. [Expression.lua](Assets/Expression.lua) pulses their **Twinkle** weights in opposite phases.

## Edit the performance

[Orbit.blend](Orbit.blend) contains the original rig, the **Face** shape keys and the two active actions. Scrub frames 1–121 at 30 fps. Export [Assets/Orbit.glb](Assets/Orbit.glb) with Y up, skinning, shape keys, shape key normals, camera and punctual lights enabled. Export **Active Actions** together as **Hello**. Keep the node names, key order and asset metadata files. Reimport the model in the Editor.

## Replay and cook

From the checkout root with the built tools on PATH, run

```text
Editor --project Editor/Manual/Examples/Orbit/Orbit.fndoc
Editor --job Editor/Manual/Examples/Orbit/Orbit.fndoc Editor/Manual/Examples/Orbit/play.json
SceneCooker Editor/Manual/Examples/Orbit/Orbit.fndoc out/Orbit.fscn
```

The replay watches the face, head and both stars. At tick 62 the left eye is closed, the right eye is open and the stars have opposite weights. At tick 85 the clip controls both eyes again. The **EditorOrbit** test exercises both the editable and cooked versions.
