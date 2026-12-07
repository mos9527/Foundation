"""Run blender --background --factory-startup --python Hollow.py from the project directory."""
import math
from pathlib import Path
import random
import sys

import bpy

if not bpy.app.background:
    raise RuntimeError("Run in a separate background Blender process")
bpy.ops.wm.read_factory_settings(use_empty=True)
sys.path.insert(0, str(Path(__file__).parent))
from ForestMeshes import batches, column, export, gem, tube

rng = random.Random(318)
rand, choose = rng.uniform, rng.choice
sin, cos, tau = math.sin, math.cos, math.tau
# The actor starts on the south spoke. The other three lead to the lanterns.
spokes = [(0, -6.85), (0, 4.9), (4.9, -1.45), (-4.9, -1.45)]


def polar(angle, radius):
    return sin(angle) * radius, cos(angle) * radius


def lane(x, z):
    def distance(dx, dz):
        t = min(1, max(0, (x*dx + z*dz) / (dx*dx + dz*dz)))
        return math.hypot(x - dx*t, z - dz*t)
    return min(distance(*v) for v in spokes)


column("Brook", 0, -.84, 0, .55, 26, 26, 64)
column("Granite", 0, -.45, 0, .32, 9.2, 8.85, 48)
column("Moss bank", 0, -.14, 0, .14, 8.9, 8.78, 64)
column("Ochre trail", 0, .001, 0, .004, 1.22, 1.22, 18)
column("Ochre trail", 0, .001, -6.85, .003, .74, .74, 16)
for j, (dx, dz) in enumerate(spokes):
    verts, faces = batches["Ochre trail"]
    length = math.hypot(dx, dz)
    for i in range(17):
        t = i / 16
        for side in (-1, 1):
            r = side * rand(.56, .74) + .19 * sin(t*tau)
            verts.append((dx*t + r*dz/length, -dz*t + r*dx/length, .002 + j*.00025))
        k = len(verts)
        if i:
            faces.append((k-4, k-2, k-1, k-3))
for i in range(530):
    x, z = polar(rand(0, tau), math.sqrt(rand(0, 71)))
    if lane(x, z) < .74:
        r = rand(.02, .095)
        column(choose(["Sand", "Clay"]), x, .005, z, .002, r, r, 5)
    else:
        r = rand(.09, .49)
        column(choose(["Sage", "Meadow", "Moss bank"]), x, 0, z, rand(.0003, .0014), r, r, 6)
for i in range(660):
    a, r = rand(0, tau), rand(1, 8.7)
    x, z = polar(a, r)
    if lane(x, z) < .85 or any(math.hypot(x-u, z-v) < 1.24 for u, v in spokes[1:]):
        continue
    h = rand(.06, .17) * (1.9 if r > 7.9 else 1)
    for _ in range(4):
        tube(choose(["Fern", "Lime", "Sage"]), (x, -.02, z),
             (x + rand(-.14, .14), h * rand(.6, 1.25), z + rand(-.14, .14)), .032, .001, 3)
    if i % 5 == 0:
        column("Ivory", x, 0, z, h, .028, .018)
        column("Caps", x, h, z, .066, .093, .021)
    elif i % 3 == 0:
        gem(choose(["Ivory", "Honey"]), x, h, z, .047, .042, 5)

# Keep the whole orbit clear. Faceted banks and layers of trees close the horizon.
for i in range(161):
    a = i * tau / 161
    x, z = polar(a, rand(8.61, 8.98))
    gem(choose(["Granite", "Lichen", "Granite"]), x, -.083, z, rand(.17, .47), rand(.19, .45))
    x, z = polar(a, rand(9.3, 13.2))
    tube("Ripples", (x, -.289, z), (x + .33, -.289, z), .012, .006, 4)
for row, count in enumerate([42, 51, 65]):
    for i in range(count):
        a = (i + rand(-.26, .26)) * tau / count
        x, z = polar(a, 14.3 + 3.2*row + rand(-.45, .52))
        h = rand(3.5, 6.5) + 1.9*row
        rad = rand(1.1, 1.7) + .32*row
        gem("Granite" if not row else "Far ridge", x, -.29, z, rad*1.38, rand(1.1, 2.3))
        column("Bark" if not row else "Far ridge", x, -.27, z, h*.79, .24, .1)
        colors = [["Fir", "Spruce", "Needles"], ["Dusk", "Blue spruce", "Blue spruce"], ["Far ridge"]*3][row]
        if row == 0 and (i % 7 in (0, 1) or i == count-1):
            colors = ["Russet", "Maple", "Amber"]
        for k, color in enumerate(colors):
            column(color, x, h*(.2 + .17*k), z, h*.49, rad*(1 - .17*k), .012, 8)
for i in range(180):
    x, z = polar(rand(0, tau), rand(6.6, 12))
    gem("Pollen", x, rand(.19, 2.4), z, .012, .018, 4)

# Hang warm lights across the brook, beyond the camera's longest reach.
for i in range(18):
    x, z = polar((i + .5)*tau/18, 13.25)
    column("Bark", x, -.31, z, 2.78, .098, .067)
    gem("Beacon", x, 2.54, z, .092, .17)
    end_x, end_z = polar((i + 1.5)*tau/18, 13.25)
    last = (x, 2.35, z)
    for j in range(1, 11):
        t = j/10
        pt = (x + (end_x-x)*t, 2.35 - 2.05*t*(1-t), z + (end_z-z)*t)
        tube("Bark", last, pt, .012, .012, 4)
        if j % 2:
            gem("Beacon", pt[0], pt[1]-.1, pt[2], .064, .11)
        last = pt

# Local origin at the landing surface. The same plinth can rise to different heights.
column("Stone", 0, -.94, 0, .815, 1.21, 1.16, 24)
column("Brass", 0, -.135, 0, .055, 1.18, 1.18, 24)
column("Slate", 0, -.081, 0, .08, 1.19, 1.16, 24)
column("Sandstone", 0, -.005, 0, .005, 1.037, 1.037, 24)
for i in range(12):
    x, z = polar(i*tau/12, .84)
    gem("Inlay", x, 0, z, .075, .019, 4)

# A floating eight-pointed compass with a cut crystal at its centre.
def point(t):
    return .4 * cos(t), .4 * sin(t), 0


for i in range(32):
    tube("Gold rim", point(i*tau/32), point((i+1)*tau/32), .027, .027, 6)
    if i % 4 == 0:
        gem("Brass star", *point(i*tau/32), .065, .09, 4)
gem("Crystal", 0, 0, 0, .135, .235)
export(Path(__file__).parent / "Assets" / "Hollow.glb")
