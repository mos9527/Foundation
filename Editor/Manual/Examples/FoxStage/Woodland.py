"""Rebuild the trail meshes with blender --background --factory-startup --python Woodland.py."""
import math
import random
from collections import defaultdict
from pathlib import Path

import bpy
from mathutils import Vector

if not bpy.app.background:
    raise RuntimeError("Run in a separate background Blender process")

bpy.ops.wm.read_factory_settings(use_empty=True)
rng = random.Random(83)
rand = rng.uniform
choose = rng.choice
batches = defaultdict(lambda: ([], []))

# Use Foundation's Y-up coordinates throughout. Each batch becomes one rigid primitive.
def tube(name, start, end, bottom, top, sides=7, phase=0):
    verts, faces = batches[name]
    a, b = Vector(start), Vector(end)
    axis = (b - a).normalized()
    side = axis.orthogonal().normalized()
    up = axis.cross(side)
    first = len(verts)
    for center, radius in ((a, bottom), (b, top)):
        for i in range(sides):
            t = phase + i * math.tau / sides
            v = center + radius * (side * math.cos(t) + up * math.sin(t))
            verts.append((v.x, -v.z, v.y))
    for i in range(sides):
        p, q = first + i, first + (i + 1) % sides
        faces.append((p, q, q + sides, p + sides))
    faces.append(tuple(reversed(range(first, first + sides))))
    faces.append(tuple(range(first + sides, first + 2 * sides)))


def column(name, x, y, z, h, base, tip, sides=7):
    tube(name, (x, y, z), (x, y + h, z), base, tip, sides, (x + z) % 1)


def gem(name, x, y, z, radius, h, sides=6):
    column(name, x, y - h, z, h, .001, radius, sides)
    column(name, x, y, z, h, radius, .001, sides)


# The narrow ridge leaves room for the camera on the negative X side.
def ridge(name, width, level, bottom, jitter):
    verts, faces = batches[name]
    for i in range(61):
        z = i * .5 - 6
        for sign in (-1, 1):
            x = sign * (width + rand(-jitter, jitter))
            verts.extend([(x, -z, level), (x * 1.1, -z, bottom)])
        j = 4 * i
        if i:
            faces.extend([(j-4, j, j+2, j-2), (j-3, j+1, j, j-4), (j-2, j+2, j+3, j-1)])


ridge("Ochre trail", .51, 0, -.09, .064)
ridge("Moss bank", 1.07, -.035, -.33, .10)
ridge("Brook", 12, -.23, -.6, 0)
for i in range(185):
    z, x = rand(-4, 21), rand(-.5, .5)
    r = rand(.012, .065)
    column(choose(["Clay", "Sand"]), x, .001, z, .003, r, r, 5)
for i in range(155):
    z = rand(-5, 22)
    x = choose([-1, 1]) * rand(.68, 1.24)
    r = rand(.06, .23)
    gem(choose(["Slate", "Lichen", "Granite"]), x, -.085, z, r, r * rand(.5, 1.1))
for i in range(135):
    x, z = rand(1.2, 4.5), rand(-8, 22)
    tube("Ripples", (x, -.23, z), (x, -.23, z + rand(.04, .57)), .009, .004, 4)

# Faceted conifers, in three layers across the brook.
for row, count in enumerate([26, 34, 42]):
    for i in range(count):
        x = [2.5, 4.9, 7.8][row] + rand(-.52, .6)
        z = -14 + 40 * (i + rand(0, .65)) / count
        h = rand(2.1, 4.6) + row * .86
        r = rand(.61, 1.19)
        gem("Granite" if not row else "Haze", x, -.23, z, r * 1.3, rand(.32, .86))
        column("Bark" if not row else "Haze", x, -.25, z, h * .82, .17, .07)
        for j in range(3):
            mat = [["Fir", "Spruce", "Needles"], ["Dusk", "Lake", "Lake"], ["Haze"] * 3][row][j]
            if row == 0 and 6 < z < 12:
                mat = ["Russet", "Maple", "Amber"][j]
            column(mat, x, h * (.19 + .17 * j), z, h * .48, r * (1 - j * .173), .012, 8)
for i in range(360):
    z = rand(-4, 21)
    sign = choose([-1, 1])
    x = sign * rand(.54, 1.06)
    for j in range(4):
        h = rand(.075, .26 if sign > 0 else .16)
        tube(choose(["Sage", "Fern", "Lime"]), (x, -.045, z),
             (x + rand(-.13, .13), h, z + rand(-.13, .13)), .031, .001, 3)
    if i % 5 == 0:
        h = rand(.07, .15)
        column("Ivory", x, -.035, z, h + .035, .026, .017)
        column("Caps", x, h, z, .065, .082, .021)
    elif i % 3 == 0:
        gem(choose(["Honey", "Ivory"]), x, .13, z, .031, .033, 5)
for i in range(140):
    gem("Pollen", rand(.95, 3.8), rand(.23, 2.2), rand(-6, 21), .009, .014, 4)

def strand(z, t):
    return (1.37, 1.81 - 1.52 * t * (1 - t), z + 3 * t)


# A strand of lights marks the end of the trail.
for z in [13, 16, 19]:
    column("Bark", 1.37, -.26, z, 2.16, .065, .044)
    gem("Beacon", 1.37, 1.91, z, .074, .13)
    if z == 19:
        break
    for i in range(10):
        tube("Bark", strand(z, i / 10), strand(z, (i + 1) / 10), .008, .008, 4)
        x, y, along = strand(z, (i + .5) / 10)
        gem("Beacon", x, y-.071, along, .041, .074)

# The two eyes share one head attachment. Dimensions here are in the rig's source units.
for sign in (-1, 1):
    center = Vector((18, 4.5, sign * 6.99))
    normal = Vector((.485, .336, sign * .807))
    tube("Onyx", center - normal * .45, center + normal * .72, 1.52, 1.12, 8)
    gem("Catchlight", *(center + normal * .78 + Vector((.28, .41, 0))), .37, .39)

# Reusable lantern, centred on its timing ring. The firefly travels up and down through it.
for y, h, a, b, mat in [
    (-.89, .13, .23, .19, "Stone"), (-.76, .055, .2, .14, "Brass"),
    (-.705, .36, .12, .076, "Stone"), (-.345, .072, .1, .19, "Stone"),
    (-.273, .05, .18, .12, "Brass")]:
    column(mat, 0, y, 0, h, a, b, 8)


def ring_point(t, r):
    return (r * .34 * math.cos(t), r * math.sin(t), r * .94 * math.cos(t))


for i in range(24):
    t = i * math.tau / 24
    tube("Gold rim", ring_point(t, .203), ring_point(t + math.tau/24, .203), .019, .019, 6)
    if i % 6 == 0:
        gem("Brass", *ring_point(t, .217), .043, .058, 4)
gem("Flame", 0, 0, 0, .116, .163, 8)
gem("Spark", 0, 0, 0, .051, .067, 8)
for sign in (-1, 1):
    tube("Wings", (0, 0, 0), (sign * .04, .065, sign * .077), .009, .029, 5)
    tube("Wings", (0, 0, 0), (sign * .034, -.028, sign * .057), .007, .018, 5)

for name, (verts, faces) in batches.items():
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata(verts, [], faces)
    mesh.update()
    obj = bpy.data.objects.new(name, mesh)
    bpy.context.scene.collection.objects.link(obj)
bpy.ops.export_scene.gltf(filepath=str(Path(__file__).parent / "Assets" / "Woodland.glb"),
                          export_format="GLB", export_yup=True, export_animations=False)
