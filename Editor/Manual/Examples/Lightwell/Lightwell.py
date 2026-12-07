"""Rebuild GLB geometry and the editable document with Blender in background mode."""
from collections import defaultdict
import itertools
import json
import math
from pathlib import Path
import subprocess
import sys

import bpy
from mathutils import Vector

if not bpy.app.background:
    raise RuntimeError("Use a separate background Blender process")
bpy.ops.wm.read_factory_settings(use_empty=True)
root = Path(__file__).resolve().parent
assets = root / "Assets"
doc = root / "Lightwell.fndoc"
scene = dict(format="Foundation Scene", version=1, assetFolder="Assets")
ids = itertools.count(1)
nodes, components, materials, meshes, instances = [], [], [], [], []
batches = defaultdict(lambda: ([], []))


def node(name, pos=(0, 0, 0), parent=0, **kw):
    nodes.append(dict(id=next(ids), name=name, parent=parent, position=pos, **kw))
    return len(nodes)-1


def component(owner, kind, fields, **kw):
    components.append(dict(id=next(ids), owner=nodes[owner]["id"], type=kind,
                           fields=[dict(name=k, type=t, value=v) for k, t, v in fields], **kw))


def body(owner, size, dynamic=False):
    if isinstance(size, tuple):
        component(owner, "BoxCollider", [(k, "number", v) for k, v in zip(("width", "height", "depth"), size)])
    else:
        component(owner, "SphereCollider", [("radius", "number", size)])
    if dynamic:
        component(owner, "RigidBody", [("motion", "string", "dynamic")])


node("Lightwell", parent=-1)
shell = node("Gallery")
collision = node("Static colliders")
shutter = node("Sliding roof", (8.8, 4.96, 8.25))
player = node("Walker", (9.5, .43, 10.2))
body(player, .42, True)
camera = node("Eye", (9.5, 1.65, 10.2))
torch = node("Hand light", (.15, -.14, -.15), camera)
sun = node("Afternoon", (0, 10, 0))
# Blender quaternions iterate WXYZ. Document rotations are XYZW.
q = Vector((.95, -1, .12)).to_track_quat('-Z', 'Y')
nodes[sun]["rotation"] = [q.x, q.y, q.z, q.w]

palette = {
    "Plaster": ((.78, .75, .69), .8),
    "Concrete": ((.47, .46, .42), .72),
    "Joint": ((.23, .225, .205), .7),
    "Terrazzo": ((.44, .42, .37), .33),
    "Brick": ((.76, .075, .029), .72),
    "Ultramarine": ((.028, .12, .72), .68),
    "Steel": ((.055, .064, .073), .31),
    "Aluminium": ((.51, .53, .55), .27),
    "Ochre": ((.96, .47, .055), .46),
    "Porcelain": ((.83, .83, .81), .42),
}
for name, (color, rough) in palette.items():
    materials.append(dict(id=next(ids), name=name, baseColorFactor=[*color, 1], roughnessFactor=rough,
                          metallicFactor=.78 if name in ("Steel", "Aluminium") else 0,
                          ior=1.5, specularFactor=1, specularColorFactor=[1, 1, 1]))


def box(mat, x, y, z, w, h, d, solid=False, owner=shell):
    # Local Y-up metres. Combine trim and architecture by owner and finish.
    verts, faces = batches[owner, mat]
    base = len(verts)
    for i in range(8):
        verts.append((x + (w/2 if i & 1 else -w/2), -z - (d/2 if i & 4 else -d/2),
                      y + (h/2 if i & 2 else -h/2)))
    for face in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        faces.append(tuple(base+i for i in face))
    if solid:
        body(node(mat + " block", (x, y, z), collision), (w, h, d))


def wall(x1, z1, x2, z2, mat="Plaster", height=4.5):
    box(mat, (x1+x2)/2, height/2, (z1+z2)/2, x2-x1, height, z2-z1, True)


# A continuous walking surface with cast slab joints. The roof leaves an open court,
# a central lightwell, two narrow side slots and a closable aperture in the east hall.
box("Terrazzo", 0, -.2, -1, 28.8, .4, 26.8, True)
for x in range(-12, 14, 2):
    box("Joint", x, .0005, -1, .018, .002, 26)
for z in range(-12, 12, 2):
    box("Joint", 0, .0005, z, 28, .002, .018)
wall(-14.4, -14.4, 14.4, -14, "Concrete", 3.1)
wall(-14.4, -14, -14, 12, "Brick")
wall(14, -14, 14.4, 4.5, "Ultramarine")
wall(14, 4.5, 14.4, 12, "Brick")
wall(-14.4, 12, 14.4, 12.4, "Concrete")
for x in (-5, 5):
    for a, b in ((-4.5, -1.35), (1.35, 4.5)):
        wall(x-.2, a, x+.2, b)
    box("Concrete", x, 3.85, 0, .4, 1.3, 2.7)
for z, spans in [(-4.5, [(-14,-11), (-8,-2.6), (2.6,8), (11,14)]),
                 (4.5, [(-14,-11), (-8,-1.3), (1.3,6), (8.6,14)])]:
    for a, b in spans:
        wall(a, z-.2, b, z+.2)
    box("Concrete", 0, 4.1, z, 28, .8, .45)
# A dogleg prevents a direct line of sight from the atrium down the entire passage.
wall(-11.7, 7.1, -3.1, 7.5, "Concrete")
wall(-.2, 4.7, .2, 9.3)
wall(-5, 9.85, -4.6, 12, "Brick")


def roof(x1, z1, x2, z2):
    box("Concrete", (x1+x2)/2, 4.7, (z1+z2)/2, x2-x1, .4, z2-z1)


for a, b in [(-14.4,-13.6), (-11.9,-3.7), (3.7,11.9), (13.6,14.4)]:
    roof(a, -4.7, b, 4.7)
for a, b in [(-13.6,-11.9), (-3.7,3.7), (11.9,13.6)]:
    roof(a, -4.7, b, -3.3)
    roof(a, 3.3, b, 4.7)
# A narrow strip of sky keeps the shutter controls legible at fixed exposure.
roof(-14.4, 4.7, 1.35, 12.4)
roof(1.95, 4.7, 6.2, 12.4)
roof(1.35, 4.7, 1.95, 5.5)
roof(1.35, 10.9, 1.95, 12.4)
roof(11.4, 4.7, 14.4, 12.4)
roof(6.2, 4.7, 11.4, 6)
roof(6.2, 10.5, 11.4, 12.4)
# The moving panel overlaps the aperture on every edge. Its guide rails stay fixed.
box("Steel", 0, 0, 0, 5.65, .11, 4.86, owner=shutter)
for i in range(17):
    box("Aluminium", -2.56+i*.32, -.06, 0, .3, .02, 4.64, owner=shutter)
box("Ochre", 2.72, -.065, 0, .16, .025, 4.62, owner=shutter)
for z in (5.95, 10.55):
    box("Steel", 8.8, 4.42, z, 5.7, .16, .14)
for x in (6.1, 11.5):
    box("Steel", x, 4.42, 8.25, .14, .16, 4.48)
# Arcade, deep reveals and a rhythm of shadow-casting fins across the courtyard.
for x in (-12, -6, 0, 6, 12):
    box("Concrete", x, 2.25, -9.4, .64, 4.5, .64, True)
    box("Steel", x, .09, -9.4, .69, .18, .69)
box("Plaster", 0, 4.75, -9.4, 25, .5, 1)
for i in range(25):
    box("Concrete", i-12, 4.96, -7, .19, .47, 5.7)
for x in (-3.8, 3.8):
    for z in (-3.4, 3.4):
        box("Concrete", x, 2.25, z, .48, 4.5, .48, True)
for x in (-9.5, 9.5):
    for z in (-2.65, 2.65):
        box("Concrete", x, 4.22, z, 9, .56, .25)
    box("Plaster", x, .32, 1.9, 2.9, .64, 1.1, True)
    box("Steel", x, .65, 1.9, 2.96, .045, 1.16)
for x in (-11.5, 0, 11.5):
    box("Concrete", x, .23, -12.6, 3.6, .46, 1.05, True)
    box("Plaster", x, .48, -12.6, 3.67, .06, 1.11)
# Recessed service partitions and a slatted terracotta reflector.
for i in range(15):
    box("Brick", 13.91, 2.15, 5.2+i*.45, .2, 4.3, .13)
for x in (9.15, 11.4, 13.65):
    box("Aluminium", x, 2.1, 4.71, .028, 4.2, .025)
for i in range(3):
    box("Ochre", 9.6+i*.14, 1.51, 4.72, .075, .34, .03)
box("Steel", 11.4, .09, 4.74, 5.5, .18, .08)
# The same porcelain mesh is instanced on all three dynamic bodies.
crates = []
for i, pos in enumerate(((11.55,.49,7.2), (10.3,.49,6.3), (1.55,.49,-.65))):
    crates.append(node("Block " + str(i+1), pos))
    body(crates[-1], (.94,.94,.94), True)
box("Porcelain", 0, 0, 0, .94, .94, .94, owner=crates[0])

names = {}
for (owner, mat), (vertices, faces) in batches.items():
    name = nodes[owner]["name"] + " - " + mat
    names[name] = owner, mat
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(vertices, [], faces)
    mesh.update()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(obj)
    bevel = obj.modifiers.new("Eased edges", "BEVEL")
    bevel.width = .034 if mat == "Porcelain" else .016
    bevel.segments = 3
    bevel.use_clamp_overlap = False
    # Fine joints and metal trim are thinner than the architectural bevel.
    if mat in ("Steel", "Aluminium", "Ochre", "Joint"):
        bevel.width = .0006
bpy.ops.export_scene.gltf(filepath=str(assets / "Gallery.glb"), export_format="GLB",
                          export_apply=True, export_yup=True, export_animations=False)
if not doc.exists():
    doc.write_text(json.dumps(scene))
editor = sys.argv[sys.argv.index("--")+1] if "--" in sys.argv else "Editor"
subprocess.run([editor, "--batchmode", str(doc)], check=True)


def meta(filename):
    return dict(line.split(" ", 1) for line in (assets / (filename+".meta")).read_text().splitlines())


model = meta("Gallery.glb")
parts = json.loads(model["catalog"])["parts"]
resources = []
for part in parts:
    if part["type"] != "Mesh":
        continue
    owner, mat = names[part["name"]]
    key = part["id"] + "/" + parts[part["members"][0]]["id"] + "/0"
    link = dict(asset=model["id"], part=key)
    index = len(meshes)
    meshes.append(dict(id=next(ids), node=owner, skin=-1, resource=index, **link))
    resources.append(link)
    for target in crates if owner == crates[0] else [owner]:
        instances.append(dict(id=next(ids), node=target, mesh=index, material=list(palette).index(mat),
                              motionID=len(instances)+1))
assert len(meshes) == len(names)
bindings = dict(player=player, shutter=shutter, torch=torch, block1=crates[0], block2=crates[1], block3=crates[2])
component(camera, "LuaBehaviour", [(key, "Node", nodes[n]["id"]) for key, n in bindings.items()],
          scriptAsset=meta("Walker.lua")["id"], scriptName="Walker.lua")
scene.update(settings=dict(name="Lightwell", environment=[.38,.53,.76], exposure=.5),
             order=list(range(len(nodes))), nodes=nodes, materials=materials, instances=instances,
             meshResources=resources, meshes=meshes, components=components,
             cameras=[dict(id=next(ids), node=camera, fov=math.radians(70), nearClip=.04, farClip=150, projection=0)],
             lights=[dict(id=next(ids), node=sun, flags=513, color=[1,.89,.72], power=12, params=[.015,0,0,0]),
                     dict(id=next(ids), node=torch, flags=515, color=[1,.94,.84], power=0, params=[.025,.96,.87,0])])
doc.write_text(json.dumps(scene, indent=2) + "\n")

