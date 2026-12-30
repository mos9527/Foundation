---
name: foundation-scene
description: Build, edit, and playtest Foundation Engine .fndoc scenes through Editor --job. Use when creating playable Foundation worlds, importing Blender assets into Foundation, binding gameplay Lua, fitting and baking lighting probes, capturing a scene, or cooking .fscn files.
---

# Foundation scene authoring

Work from the Foundation checkout root. Links below are relative to `.agents/skills/foundation-scene/` in that checkout. Use [SceneJobs.md](../../../Editor/Manual/SceneJobs.md) for the job schema and Blender command. The Editor reads the **saved** project on each invocation. Keep unsaved interactive edits safe and reopen after external edits.

## Inspect first

Use `Editor --job project.fndoc job.json` or the Python helper below. It waits for the Windows GUI executable, accepts a job file or standard input (`-`), and defaults to an inventory (`{}`). Pass `--editor PATH` for other builds. Build targets `Editor` and `SceneCooker` in the configured CMake tree if needed.

```powershell
$run = ".agents/skills/foundation-scene/scripts/scene_job.py"
$doc = "build/SunRun/SunRun.fndoc"  # Replace with the target project
python $run $doc --only assets bounds nodes components probes probeField
'{"play":[]}' | python $run $doc - --only actions
```

Use a trusted project for Lua evaluation. Jobs only write the document with `"save":true`. Asset scanning can write metadata and caches, and a capture writes its own file. Check the exit code and read the error report before retrying.

## Author the world

- For a **blank stage**, use [SceneFormat.md](../../../Editor/Manual/SceneFormat.md) and create the referenced asset directory. For first-person controls or physics, study [Lightwell](../../../Editor/Manual/Examples/Lightwell/README.md). [SunRun.py](../../../Editor/Manual/Examples/SunRun/SunRun.py) demonstrates a full Blender build and playtest in a fresh directory. Lightwell's own generator overwrites its source project, so adapt it in a copy.
- Export **GLB** with Blender's `export_yup=True`. Foundation uses Y-up metres. Author colliders separately for walkable geometry. Use paths relative to `assetFolder` in jobs. `place.at` sets the visible bottom centre. Each saved placement **appends** an instance. Keep creation separate from replay. Re-export to the same path with stable part names and preserve `.meta` files.
- Use [Lua.md](../../../Editor/Manual/Lua.md) for **gameplay** callbacks and bindings. Declare typed fields on the returned table and resolve live objects in `start`. Use `attach` to bind or refresh a node/script pair. Select nodes by unique name or document ID. For direct document edits, distinguish array indices, document IDs and asset UUIDs as described in SceneFormat.

## Verify the result

- For gameplay, use the reported action names and record a short route like [play.json](../../../Editor/Manual/Examples/SunRun/play.json) beside the project. Run `python $run $doc (Join-Path (Split-Path $doc) play.json) --only play`. Steps advance at 60 Hz and omitted inputs return to zero. Check watched world positions and status at meaningful points such as spawn, interaction, completion and reset. Top-level `nodes` describes the authored scene. The simulated pose is in `play`.
- For lighting, exclude moving meshes and lights from GI. Try `{"fitProbes":{}}` without saving and inspect `probeField.counts` and `probeField.base`. Use `probes` for the placement boxes and their `minLevel` and `maxLevel` before baking. Include the fit again when saving. Request all stale targets together in `bake` with `"save":true`. Bakes use the authored pose. Verify the saved counts after reopening.
- For visual changes, capture a low-sample PNG from the intended camera and inspect it before increasing samples. A capture uses the **last Play pose** when present. Its path is relative to the working directory. This is a path-traced still without HUD. Inspect baked lighting in Raster. Only baking and capture require Vulkan ray queries.
- For delivery, rerun the relevant checks against the saved document. [BatchMode.md](../../../Editor/Manual/BatchMode.md) covers validation of unused sources and cooking to a fresh `.fscn`. Keep the editable document, source assets and `.meta` files together. APV and lightmap results live in the local `Library/Baked/` cache. When baked lighting is required, check `probeField.baked` and `lightmap` after reopening, and bake missing results before cooking. Include launch instructions and controls for playable projects.
