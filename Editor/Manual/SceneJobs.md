# Scene jobs

[Editor manual](Guide.md) · [Batch import and cooking](BatchMode.md) · [Scene format](SceneFormat.md) · [Gameplay Lua](Lua.md)

Run `Editor --job project.fndoc job.json` to work on a saved project without opening a window. Each invocation reads the files on disk. Save any interactive changes first and reopen the project after an external edit.

In Codex, invoke [`$foundation-scene`](../../.agents/skills/foundation-scene/SKILL.md) from this checkout to guide a scene edit or playtest. The skill includes a Python runner that accepts jobs on standard input and can filter large reports.

Start with `{}` for an inventory. The JSON report on stdout lists indexed asset paths and UUIDs, live nodes and world positions, components, visible mesh bounds, probe boxes in `probes` and shared grid and bake counts in `probeField`. Use a node's unique name or numeric document ID in a job. Ambiguous names fail. Asset paths are relative to the document's `assetFolder` and use forward slashes.

## Play a Blender example

Build **Editor** and **SceneCooker**. From the repository root, use a fresh output directory.

```text
blender --background --factory-startup --python-exit-code 1 --python Editor/Manual/Examples/SunRun/SunRun.py -- cmake-build-release/bin build/SunRun --bake
cmake-build-release/bin/Editor --project build/SunRun/SunRun.fndoc
```

[SunRun.py](Examples/SunRun/SunRun.py) copies the [Lightwell](Examples/Lightwell/README.md) gallery, exports a new three-material collectible from Blender, places three copies and attaches [Collect.lua](Examples/SunRun/Collect.lua). It fits a grid, optionally bakes it, reopens the saved scene, [plays the route](Examples/SunRun/play.json), checks all pickups and reset, then cooks `SunRun.fscn`. Omit `--bake` for a CPU-only build.

Press **F5**, click Game and press **E** to open the skylight. Use **WASD** and the mouse to collect the three suns through the doorway to the atrium. **R** resets the run.

## Iterate from a script

After changing `build/SunRun/Assets/Collect.lua`, run the saved replay. Use `subprocess.run` to wait for the Windows GUI executable and capture its report.

```python
import json
from pathlib import Path
import subprocess

root = Path("build/SunRun")
doc = root / "SunRun.fndoc"
editor = "cmake-build-release/bin/Editor"

def run(job):
    path = root / "check.json"
    path.write_text(json.dumps(job, allow_nan=False), encoding="utf-8")
    result = subprocess.run([editor, "--job", doc, path], stdout=subprocess.PIPE, check=True)
    return json.loads(result.stdout)

replay = json.loads((root / "play.json").read_text(encoding="utf-8"))
print([step["status"] for step in run(replay)["play"]])
# Inspect the first camera after the shutter opens, before the first pickup.
run({"play": replay["play"][:1],
     "capture": {"camera": "Eye", "path": str(root / "open.png"), "samples": 64}})
```

Keep creation and replay separate. **Each placement appends another instance.** Re-exporting geometry to the same GLB and keeping its `.meta` lets existing links pick up matching mesh parts. For a changed hierarchy, regenerate the placements from a clean input or edit the [document](SceneFormat.md). Run [batch import](BatchMode.md) to validate every source, including unused scripts. Rerun SceneCooker to update the standalone scene.

## Authoring options

The job is a UTF-8 JSON object. All keys are optional. Processing follows the order below regardless of key order.

| Key | Effect |
| --- | --- |
| `place` | Array of model placements. `{"asset":"Sun.glb"}` keeps the default scene transforms. Set `useWorld:true` on a default scene placement to replace the environment, exposure and SDR view from the model. Omit it to keep the project world. Optional `part` takes a model catalog ID. With `at:[x,y,z]` the visible bottom centre moves to that point and `name` can rename the placement root. `contributeGI:false` excludes the placement's meshes and lights from baking. |
| `attach` | Array of Lua bindings. Each names a `node` and a `script` path. The editor discovers defaults and types from Lua. Optional `fields` maps names to values. Node references accept names or IDs, clip references take IDs, and zero clears either. Repeating a unique node/script pair refreshes its declarations and preserves compatible values. |
| `excludeGI` | Array of nodes whose own mesh instances and lights should stop contributing to baked lighting. Include moving rigid bodies, Lua-driven props and handheld lights. |
| `fitProbes` | An object or array of objects. `{}` fits the visible meshes and creates a box if needed. Use `node` to choose an owner or add a box to another node. `lower` and `upper` specify bounds in metres along its world axes. `minLevel` and `maxLevel` set required and allowed detail from 0 (base) through 1 (3×) to 2 (9×). `levels` is an alias for `maxLevel`. `spacing` and `samples` are shared across the scene. |
| `play` | Array of input steps. Each supplies `ticks` at 60 Hz. `input` maps registered action names to values from −1 to 1. Omitted actions return to zero. `pointer:[dx,dy,wheel]` applies once at the start of the step. `watch` lists nodes to sample at the end. The report includes action names, cumulative ticks, status and watched world positions. Watched nodes with morph targets include a `shapeKeys` object mapping names to evaluated weights. An empty array starts Play and lists the actions. |
| `bake` | Array containing any of `"probes"`, `"reflections"` and `"lightmap"`. The probes job merges all visible boxes into one bake. Reflection probes keep individual captures. Jobs use the authored pose and saved sampling settings. Requires `save:true`. |
| `capture` | Object with a `path` ending in `.png` or `.hdr`, relative to the working directory or absolute. Optional `camera` names a camera node. Defaults to the first scene camera, `width:960`, `height:540`, `samples:16`. The progressive path tracer renders the final Play pose, or the authored scene if Play was omitted. Stills use scene exposure and omit the HUD. Use Raster in the Editor to inspect baked lighting. |
| `save` | Defaults to false. True writes the edited source document after the requested steps succeed. Play runs on a separate snapshot. Its poses stay out of the save. |

For example, on a **fresh copy** of Lightwell with `Sun.glb` and `Collect.lua` in Assets, the following job creates a small test scene.

```json
{
  "place": [
    {"asset":"Sun.glb", "name":"Hall", "at":[9.5,1.16,7.65], "contributeGI":false},
    {"asset":"Sun.glb", "name":"Door", "at":[7.3,1.16,4.5], "contributeGI":false},
    {"asset":"Sun.glb", "name":"Atrium", "at":[5,1.16,0], "contributeGI":false}
  ],
  "attach": [{"node":"Lightwell", "script":"Collect.lua",
              "fields":{"player":"Eye", "first":"Hall", "second":"Door", "third":"Atrium"}}],
  "excludeGI": ["Sliding roof", "Hand light", "Block 1", "Block 2", "Block 3"],
  "fitProbes": {"spacing":2, "levels":0, "samples":512},
  "save": true
}
```

## Bake and diagnose

To add local detail, fit two different nodes in one job. For example, `{"fitProbes":[{"node":"Hall","spacing":2,"maxLevel":1},{"node":"Doorway","lower":[0,0,0],"upper":[1,2,1],"minLevel":2,"maxLevel":2}]}` requests fine bricks only around the doorway. Use `probeField.base` for the number of unique base probes before refinement. Each cell chooses its detail within its local limits. Remove the retired `maxProbes` key from jobs. The report includes the logical vertex dimensions in `counts`, covered cells in `cells` and occupied base atlas tiles in `tiles`. Include the fit in the saved bake if you tried it without saving.

Use `{"bake":["probes"],"save":true}` on the resulting scene to refresh the diffuse lighting. The job saves APV and lightmap results in `Library/Baked/`. After a fresh checkout, rerun the desired bake targets before cooking. Reopen with `{}` and check `probeField.baked` and `lightmap` for the restored probe count and atlas size. Zero means that no usable local result was loaded.

For a quick lightmap test, set the document's top-level `lightmap` to `{"size":256,"samples":64,"minSamples":16}` before running a lightmap job. Check the resulting coverage in the Editor before increasing quality.

Only baking and camera capture require Vulkan ray queries. Play uses dummy audio, runs gameplay and physics, and skips interactive UI callbacks. Jobs can update the asset index, sidecars and Library even with saving disabled. Captures are separate outputs. Use trusted projects since attaching scripts evaluates Lua declarations and Play executes their callbacks.

Check exit status before using any files. Exit 0 indicates success, 1 indicates a failed job with an `error` in its JSON report, and 2 indicates a command-line usage error. Diagnostics go to stderr and `Editor.log`. After changing geometry used by both diffuse probes and a lightmap, request both in one job.
