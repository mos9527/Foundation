# Batch import and scene cooking

[Editor manual](Guide.md) · [Scene jobs](SceneJobs.md) · [JSON scene format](SceneFormat.md) · [Lua behaviours](Behaviours.md)

Use two commands when producing a scene without the interactive Editor. **Batch mode imports the project's assets. SceneCooker loads the document and writes a desktop scene.** A successful import alone can leave a broken hierarchy undetected.

## Run the example

Build the `Editor` and `SceneCooker` targets. Put their executable directory on `PATH` or use the full paths. From the repository root, run these commands on a copy of [Beacon](https://github.com/mos9527/Foundation/tree/dev/Editor/Manual/Examples/Beacon), or use the paths below directly to populate its local Library.

```text
Editor --batchmode Editor/Manual/Examples/Beacon/Beacon.fndoc
SceneCooker Editor/Manual/Examples/Beacon/Beacon.fndoc Beacon.fscn
```

Wait for each process to exit and check its return code before continuing. On Windows, a GUI executable launched from an interactive shell may return control early. The Python example below waits for both processes.

Expect two source assets, `Diamond.gltf` and `Watch.lua`. A successful scene cook reports one mesh and zero textures. The output file is separate from the editable source. To see the result, open `Beacon.fndoc` in the Editor, press **F5** and check the Console for `Beacon` messages.

## What each command checks

| Command | Reads | Writes | What success establishes |
| --- | --- | --- | --- |
| `Editor --batchmode project.fndoc` | Project header and supported files under `assetFolder`, including unused assets | Missing or updated `.meta` sidecars and derived products in `Library/PCVK-v4/` | The project opened, assets imported, WAV files decoded and Lua sources compiled for syntax |
| `SceneCooker input.fndoc output.fscn` | Saved scene records, references and required source assets | A desktop FSCN file, including attached project behaviour sources and assigned WAV clips | The scene loaded and passed the cooker's structural and binding checks |
| Editor Play | The editable scene and runtime scripts | A temporary session | Callbacks, simulation and animation can be exercised at runtime |

Use [`Editor --job`](SceneJobs.md) to place imported models, attach behaviours, exercise callbacks, capture a camera or bake lighting before cooking.

For [project modules](Lua.md#project-modules-and-behaviour-queries), the cooker embeds the entire
`Modules/` directory of indexed Lua sources once per scene. This includes modules selected dynamically
with `require`. Keep unrelated scripts outside that directory. Test in Play to catch
missing module names and errors that only occur when a module executes.

### Run the graphical Editor

Run `Editor Projects/Forest` to open a project or create it along with any missing parent folders. For a new folder with a file extension, use `Editor --project Projects/Forest.v2` to distinguish it from an asset to import. A `.fndoc` path must point to an existing document.

The Editor opens the [renderer saved in the document](SceneFormat.md#editor-render-settings). Use `--renderer` to override the initial viewport pipeline. Choose `0` for progressive path tracing (PPT), `1` for realtime path tracing (RTPT), or `2` for rasterization. Documents without a renderer default to PPT on devices with ray queries. Devices without ray queries use rasterization. Saving preserves the document's choice until you change the renderer in the Editor. A missing or invalid command-line value returns exit code 2.

```powershell
Editor --project Lightwell/Lightwell.fndoc --renderer 2 --frames 8
```

`--renderer=2` also works. Omit `--frames` for an interactive session. Batch import has no viewport and takes no renderer option.

### Batch arguments and return codes

The batch flag must be the first argument. `-batchmode` is also accepted. Supply exactly one `.fndoc` path, including the filename. `--project`, a directory, additional imports and `--frames` do not belong on that command line. SceneCooker takes exactly one input `.fndoc` and one output `.fscn`. Create the output directory first.

| Exit code | Editor batch import | SceneCooker |
| --- | --- | --- |
| 0 | Asset import completed | Output was written |
| 1 | Cannot open the project, invalid header or source folder, cache or import failure, or Lua syntax error | Document loading, asset resolution, scene validation or output writing failed |
| 2 | Wrong argument count or document extension | Wrong argument count or input/output extension |

Capture both output streams. Use the exit code as the success signal. An old `.fscn` may still exist after a failed cook. Use a fresh output path when testing.

## Create a project from source assets

1. Create a new directory with an `Assets` subdirectory. Place source files there, preserving relative paths to external glTF buffers and images.
2. Write `Stage.fndoc` with the header below. The source directory must already exist, remain inside the project and be separate from `Library`.
3. Run `Editor --batchmode Stage.fndoc`. The importer assigns asset UUIDs and writes metadata. It leaves the hierarchy in the document untouched.
4. Read the generated identities. Write nodes, resources, instances and component bindings using the [scene format](SceneFormat.md). Run SceneCooker on the completed document. Repeat batch import after source changes.

```json
{"format": "Foundation Scene", "version": 1, "assetFolder": "Assets"}
```

The scanner recognizes `.gltf`, `.glb`, `.lua`, `.wav`, `.hdr`, `.png`, `.jpg`, `.jpeg`, `.tga` and `.bmp`. An invalid Lua file under the source directory can fail batch import even if the current scene has no Lua components.

### Read generated metadata

A sidecar is line-oriented text. In `Diamond.gltf.meta` the `id` line identifies the whole file. The `catalog` line contains JSON. A Mesh entry's `members` array points into the catalog's `parts` array. Follow that array to the Primitive entry. For a rigid mesh the resource key joins the mesh ID, primitive ID and zero joint count with slashes. A script uses just the `id` line from `Watch.lua.meta`.

Preserve sidecars when moving or versioning a project. Deleting one can replace live asset identities. The Library contains disposable products. Do not derive IDs from product filenames.

SceneCooker embeds valid APV and lightmap results from `Library/Baked/`. Batch import alone does not bake lighting. A clean checkout can cook without either result. If the runtime needs baked lighting, run the [bake job](SceneJobs.md#bake-and-diagnose) on the build machine before cooking.

## A small authoring script

Run this Python 3 example from the repository root with `Editor` and `SceneCooker` on `PATH`. It creates a fresh project in a new temporary directory. It copies only the two sources, lets the importer assign new IDs, and uses Beacon as a scene template. It changes the sweep from horizontal to vertical and updates the material. The original project stays untouched.

```python
import json
import shutil
import subprocess
import tempfile
from pathlib import Path

template = Path("Editor/Manual/Examples/Beacon")
root = Path(tempfile.mkdtemp(prefix="foundation-scene-"))
assets = root / "Assets"
assets.mkdir()
doc = root / "Stage.fndoc"
print("Project:", root, flush=True)

def write_scene(data):
    text = json.dumps(data, indent=2, ensure_ascii=False, allow_nan=False)
    pending = doc.with_suffix(".tmp")
    pending.write_text(text + "\n", encoding="utf-8")
    pending.replace(doc)

for name in ("Diamond.gltf", "Watch.lua"):
    shutil.copyfile(template / "Assets" / name, assets / name)

write_scene({"format": "Foundation Scene", "version": 1, "assetFolder": "Assets"})
subprocess.run(["Editor", "--batchmode", str(doc)], check=True)

def metadata(name, key):
    lines = (assets / (name + ".meta")).read_text(encoding="utf-8").splitlines()
    return next(line.split(" ", 1)[1] for line in lines if line.startswith(key + " "))

parts = json.loads(metadata("Diamond.gltf", "catalog"))["parts"]
mesh = next(part for part in parts if part["type"] == "Mesh")
primitive = parts[mesh["members"][0]]
link = {
    "asset": metadata("Diamond.gltf", "id"),
    "part": mesh["id"] + "/" + primitive["id"] + "/0",
}

scene = json.loads((template / "Beacon.fndoc").read_text(encoding="utf-8"))
scene["settings"]["name"] = "Stage"
scene["meshResources"][0] = link
scene["meshes"][0].update(link)
watch = next(c for c in scene["components"] if c["id"] == 92)
watch["scriptAsset"] = metadata("Watch.lua", "id")
scene["materials"][0].update(name="Cyan", baseColorFactor=[0.05, 0.7, 1, 1],
                              emissiveFactor=[0.01, 0.45, 0.8])
scene["nodes"][1]["position"] = [0, -1, 0]
scene["clips"][0]["channels"][0]["values"] = [
    [0, -1, 0, 0], [0, 1, 0, 0], [0, -1, 0, 0]
]
write_scene(scene)
subprocess.run(["SceneCooker", str(doc), str(root / "Stage.fscn")], check=True)
```

Open the printed directory in the Editor. You should see a cyan diamond move vertically in Game. The original `Watch.lua` checks X, which now stays at zero. It prints **right** once. To report vertical crossings, change the copied script to read the second coordinate and label the two sides above and below. Rerun both commands to refresh the cook.

## Diagnose a failed run

| Symptom | First check |
| --- | --- |
| `project requires an assetFolder` | Confirm the exact header key and a nonempty relative directory name |
| `Cannot open project source folder` | Resolve the directory relative to the document, even if the command ran elsewhere |
| Batch import passes but SceneCooker rejects the document | Check duplicate IDs, parent-before-child order, component owners, asset UUIDs, mesh part keys and clip bindings |
| Scene cooks but the viewport is empty | Check the instance list and camera framing. Batch import only indexes model sources. |
| Play fails after a successful cook | Check attachment fields, required bodies, the Console and script callbacks. Syntax checking cannot validate gameplay assumptions. |

For an intentional failure test, change the first component's `owner` to `999` in a disposable copy of Beacon. Batch import still succeeds because the assets are healthy. SceneCooker exits with code 1 because there is no live node with that document ID.
