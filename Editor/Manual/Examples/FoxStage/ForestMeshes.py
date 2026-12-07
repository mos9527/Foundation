"""Shared low-poly mesh primitives for the two Fox Stage environments."""
import math
from collections import defaultdict

import bpy
from mathutils import Vector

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


def export(path):
    for name, (verts, faces) in batches.items():
        mesh = bpy.data.meshes.new(name)
        mesh.from_pydata(verts, [], faces)
        mesh.update()
        obj = bpy.data.objects.new(name, mesh)
        bpy.context.scene.collection.objects.link(obj)
    bpy.ops.export_scene.gltf(filepath=str(path),
                              export_format="GLB", export_yup=True, export_animations=False)
