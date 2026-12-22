"""Build a new playable Lightwell variant from Blender. See ../../SceneJobs.md."""
import argparse
import json
from math import pi, sin, cos
from pathlib import Path
import shutil
import subprocess
import sys

import bpy


def material(name, color, metal, glow):
    mat = bpy.data.materials.new(name)
    if bpy.app.version < (5, 0, 0):
        mat.use_nodes = True
    shader = mat.node_tree.nodes.get("Principled BSDF").inputs
    shader["Base Color"].default_value = (*color, 1)
    shader["Metallic"].default_value = metal
    shader["Roughness"].default_value = .24
    shader["Emission Color"].default_value = (*color, 1)
    shader["Emission Strength"].default_value = glow
    return mat


def token(path):
    bpy.ops.wm.read_factory_settings(use_empty=True)
    brass = material("Brass", (1, .42, .055), .78, .18)
    amber = material("Amber", (1, .23, .014), .25, 2.8)
    core = material("Sunlight", (1, .75, .18), .1, 4)
    for radius, tube, mat in [(.29, .025, brass), (.24, .009, amber), (.124, .014, brass)]:
        bpy.ops.mesh.primitive_torus_add(major_radius=radius, minor_radius=tube, rotation=(pi/2, 0, 0))
        bpy.context.object.data.materials.append(mat)
    for i in range(12):
        a = i*pi/6
        bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=1, location=(.185*sin(a), 0, .185*cos(a)))
        ray = bpy.context.object
        ray.scale = (.022, .028, .06 if i % 2 == 0 else .04)
        ray.rotation_euler.y = a
        ray.data.materials.append(amber)
    bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=2, radius=.098)
    bpy.context.object.data.materials.append(core)
    bpy.ops.object.select_all(action="SELECT")
    bpy.ops.object.join()
    bpy.context.object.name = "Sun"
    bpy.context.object.data.name = "Sun"
    bpy.ops.export_scene.gltf(filepath=str(path), export_format="GLB", export_yup=True, export_animations=False)


if not bpy.app.background:
    raise RuntimeError("Run with blender --background")
parser = argparse.ArgumentParser()
parser.add_argument("bin", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--bake", action="store_true")
args = parser.parse_args(sys.argv[sys.argv.index("--") + 1:])
here = Path(__file__).resolve().parent
source = here.parent / "Lightwell"
root = args.output.resolve()
root.mkdir(parents=True, exist_ok=False)
doc = root / "SunRun.fndoc"
shutil.copytree(source / "Assets", root / "Assets")
shutil.copyfile(here / "Collect.lua", root / "Assets/Collect.lua")
scene = json.loads((source / "Lightwell.fndoc").read_text(encoding="utf-8"))
scene["settings"]["name"] = "Sun Run"
doc.write_text(json.dumps(scene, indent=2), encoding="utf-8")
token(root / "Assets/Sun.glb")

# 'at' is the bottom centre in Foundation's Y-up coordinates.
points = {"Hall": [9.5, 1.16, 7.65], "Door": [7.3, 1.16, 4.5], "Atrium": [5, 1.16, 0]}
job = {
    "place": [dict(asset="Sun.glb", name=name, at=at, contributeGI=False) for name, at in points.items()],
    "attach": [dict(node="Lightwell", script="Collect.lua",
                    fields=dict(player="Eye", first="Hall", second="Door", third="Atrium"))],
    "excludeGI": ["Sliding roof", "Hand light", "Block 1", "Block 2", "Block 3"],
    "fitProbes": {"spacing": 2, "levels": 0, "samples": 512},
    "save": True,
}
if args.bake:
    job["bake"] = ["probes"]
plan = root / "create.json"
plan.write_text(json.dumps(job, indent=2), encoding="utf-8")
editor = args.bin.resolve() / "Editor"
if sys.platform == "win32":
    editor = editor.with_suffix(".exe")
subprocess.run([editor, "--job", doc, plan], stdout=subprocess.PIPE, check=True)
replay = root / "play.json"
shutil.copyfile(here / "play.json", replay)
run = subprocess.run([editor, "--job", doc, replay], stdout=subprocess.PIPE, check=True)
report = json.loads(run.stdout)
if [step["status"] for step in report["play"]] != [f"Suns {n}/3" for n in (0, 1, 2, 2, 3, 0)]:
    raise RuntimeError(f"Pickup check failed {report['play']}")
subprocess.run([editor.with_name("SceneCooker" + editor.suffix), doc, doc.with_suffix(".fscn")], check=True)
print("Open", doc, "and press F5")
