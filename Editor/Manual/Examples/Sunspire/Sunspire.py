"""Build the original Sunspire geometry and link the editable example. Requires numpy and Pillow."""

import io
import itertools
import json
import random
import struct
import subprocess
import sys
from collections import defaultdict
from math import cos, pi, sin, sqrt
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image, ImageDraw

root = Path(__file__).resolve().parent
assets = root / "Assets"
editor = Path(sys.argv[1]).resolve()
doc = root / "Sunspire.fndoc"
rng = random.Random(817)
tau = 2 * pi
g = {
    "asset": {"version": "2.0", "generator": "Sunspire"},
    "nodes": [],
    "meshes": [],
    "materials": [],
    "scenes": [{"nodes": []}],
    "scene": 0,
    "bufferViews": [],
    "accessors": [],
}
binary = bytearray()
parts = defaultdict(list)


def view(data):
    binary.extend(bytes(-len(binary) % 4))
    g["bufferViews"].append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
    binary.extend(data)
    return len(g["bufferViews"]) - 1


def attr(array, kind="VEC3", indices=False, bounds=False):
    a = np.asarray(array, dtype="<u4" if indices else "<f4")
    entry = {
        "bufferView": view(a.tobytes()),
        "count": len(a),
        "type": kind,
        "componentType": 5125 if indices else 5126,
    }
    if bounds:
        entry.update(min=a.min(axis=0).tolist(), max=a.max(axis=0).tolist())
    g["accessors"].append(entry)
    return len(g["accessors"]) - 1


def node(name, parent=None, pos=(0, 0, 0)):
    i = len(g["nodes"])
    g["nodes"].append({"name": name, "translation": pos})
    if parent is None:
        g["scenes"][0]["nodes"].append(i)
    else:
        g["nodes"][parent].setdefault("children", []).append(i)
    return i


def material(name, rgb, metal=0, rough=0.8, glow=None):
    pbr = {"baseColorFactor": [*rgb, 1], "metallicFactor": metal, "roughnessFactor": rough}
    entry = {"name": name, "pbrMetallicRoughness": pbr}
    if glow:
        entry["emissiveFactor"] = glow
    g["materials"].append(entry)
    return len(g["materials"]) - 1


def mesh(owner, primitives):
    name = g["nodes"][owner]["name"]
    g["nodes"][owner]["mesh"] = len(g["meshes"])
    g["meshes"].append({"name": name, "primitives": primitives})


def quad(o, m, a, b, c, d):
    parts[o, m].extend(((a, b, c), (a, c, d)))


def lathe(o, m, center, rings, n=16, rot=0):
    x, y, z = center
    loops = []
    for row in rings:
        h, r = row[:2]
        s = row[2] if len(row) > 2 else r
        shift = row[3] if len(row) > 3 else 0
        loops.append(
            [(x + r * cos(t * tau / n + rot), y + h, z + shift + s * sin(t * tau / n + rot)) for t in range(n)]
        )
    for a, b in itertools.pairwise(loops):
        for i in range(n):
            quad(o, m, a[i - 1], b[i - 1], b[i], a[i])
    for i in range(1, n - 1):
        parts[o, m].extend(
            ((loops[0][0], loops[0][i], loops[0][i + 1]), (loops[-1][0], loops[-1][i + 1], loops[-1][i]))
        )


def orb(o, m, p, r, n=12):
    x, y, z = r
    lathe(o, m, p, [(y * sin(a), x * cos(a), z * cos(a)) for a in np.linspace(-1.51, 1.51, 9)], n)


def box(o, m, p, extent, angle=0):
    x, y, z = p
    a, b, c = (d / 2 for d in extent)
    v = [
        (x + u * cos(angle) + w * sin(angle), y + h, z + w * cos(angle) - u * sin(angle))
        for h in (-b, b)
        for u, w in [(-a, -c), (a, -c), (a, c), (-a, c)]
    ]
    for ids in [(0, 1, 2, 3), (4, 7, 6, 5), (0, 4, 5, 1), (1, 5, 6, 2), (2, 6, 7, 3), (3, 7, 4, 0)]:
        quad(o, m, *(v[i] for i in ids))


def arc(o, m, center, r, R, lo, hi, depth, angle=0, n=24):
    x, y, z = center

    def sweep(a):
        return [
            (x + u * cos(angle) + w * sin(angle), y + v, z + w * cos(angle) - u * sin(angle))
            for t, h in [(r, -depth), (R, -depth), (R, depth), (r, depth)]
            for u, v, w in [(t * cos(a), t * sin(a), h / 2)]
        ]

    a = sweep(lo)
    quad(o, m, *a)
    for t in range(1, n + 1):
        b = sweep(lo + (hi - lo) * t / n)
        for j in range(4):
            quad(o, m, a[j - 1], b[j - 1], b[j], a[j])
        a = b
    quad(o, m, *reversed(a))


def ring(o, m, r, R, h, n=96):
    def at(a, t):
        return (t * cos(a), h, t * sin(a))

    for i in range(n):
        a, b = tau * i / n, tau * (i + 1) / n
        quad(o, m, at(a, r), at(b, r), at(b, R), at(a, R))


steel = material("Midnight enamel", (0.022, 0.066, 0.103), 0.34, 0.32)
ink = material("Visor", (0.004, 0.009, 0.016), 0.23, 0.28)
teal = material("Verdigris", (0.032, 0.26, 0.27), 0.27, 0.48)
gold = material("Gilt edges", (0.92, 0.47, 0.092), 0.62, 0.27)
bone = material("Ivory", (0.9, 0.78, 0.54), 0.18, 0.42)
leather = material("Oiled leather", (0.119, 0.039, 0.021), 0.08, 0.59)
red = material("Vermilion", (0.64, 0.024, 0.019), 0, 0.69)
bright = material("Sun thread", (1, 0.58, 0.12), 0.18, 0.35, (1, 0.46, 0.075))
aqua = material("Aether", (0.06, 0.83, 0.84), 0.09, 0.27, (0.11, 0.84, 0.86))
hero = node("Courier", None, (0, 0, 6))
chest = node("chest", hero, (0, 0.876, 0))
lathe(
    chest,
    steel,
    (0, 0, 0),
    [(-0.105, 0.283, 0.20), (0.04, 0.235, 0.168), (0.18, 0.20, 0.15), (0.425, 0.30, 0.185), (0.53, 0.28, 0.16)],
    16,
)
lathe(chest, gold, (0, 0, 0), [(-0.102, 0.286, 0.201), (-0.08, 0.283, 0.20)])
lathe(chest, leather, (0, 0, 0), [(0.038, 0.248, 0.183), (0.119, 0.246, 0.173)])
box(chest, gold, (0, 0.078, -0.182), (0.116, 0.085, 0.03))
box(chest, ink, (0, 0.078, -0.2), (0.07, 0.048, 0.013))
lathe(
    chest, teal, (0, 0, 0), [(0.16, 0.218, 0.165), (0.31, 0.283, 0.19), (0.44, 0.305, 0.195), (0.49, 0.26, 0.168)]
)
for y, r in [(0.18, 0.227), (0.21, 0.238), (0.375, 0.30)]:
    lathe(chest, gold, (0, y, 0), [(0, r, r * 0.697), (0.014, r + 0.005, r * 0.697)])
# Domed helmet, deep visor, twin sun fins and a swept plume.
orb(chest, ink, (0, 0.745, -0.02), (0.255, 0.265, 0.234), 20)
for sign in [-1, 1]:
    orb(chest, aqua, (0.087 * sign, 0.755, -0.244), (0.019, 0.052, 0.015))
lathe(
    chest,
    steel,
    (0, 0.745, 0),
    [
        (-0.152, 0.262, 0.187, 0.06),
        (0.052, 0.289, 0.222, 0.03),
        (0.099, 0.291, 0.269),
        (0.18, 0.267, 0.246),
        (0.264, 0.196, 0.183),
        (0.30, 0.11, 0.12),
        (0.315, 0.045, 0.07),
    ],
    24,
)
lathe(chest, gold, (0, 0.745, 0), [(0.06, 0.299, 0.276), (0.092, 0.301, 0.277), (0.11, 0.29, 0.268)], 24)
lathe(chest, gold, (0, 1.046, 0), [(0, 0.081), (0.045, 0.063), (0.064, 0.039)])
for i in range(9):
    f = i / 8
    orb(
        chest,
        red,
        (0, 1.13 + 0.093 * sin(f * pi) - 0.058 * f, 0.046 + 0.35 * f),
        (0.047 * (1 - 0.56 * f), 0.059 * (1 - 0.56 * f), 0.065),
        10,
    )
for s, side in [(-1, "L"), (1, "R")]:
    orb(chest, gold, (0.267 * s, 0.735, 0), (0.041, 0.088, 0.088))
    orb(chest, teal, (0.304 * s, 0.735, 0), (0.014, 0.059, 0.058))
    for i in range(3):
        for j in range(6):
            t = j / 5
            orb(
                chest,
                bone,
                (
                    s * (0.268 + (0.14 - 0.027 * i) * t),
                    0.76 - 0.033 * i + (0.248 - 0.052 * i) * t,
                    0.11 * t + 0.03 * i,
                ),
                (0.035 - 0.026 * t, 0.048 - 0.03 * t, 0.049 - 0.033 * t),
                8,
            )
    arm = node("arm" + side, chest, (s * 0.31, 0.48, 0))
    lathe(arm, steel, (0, 0, 0), [(-0.335, 0.072), (-0.088, 0.111), (0, 0.108)], 12)
    orb(arm, teal, (s * 0.02, -0.012, 0), (0.148, 0.135, 0.153))
    lathe(arm, gold, (s * 0.02, 0, 0), [(-0.084, 0.147), (-0.054, 0.15), (-0.047, 0.147)], 14)
    elbow = node("elbow" + side, arm, (0, -0.305, 0))
    orb(elbow, ink, (0, 0, 0), (0.082, 0.089, 0.085))
    lathe(elbow, leather, (0, 0, 0), [(-0.233, 0.074), (-0.062, 0.096), (-0.016, 0.084)], 12)
    for y in [-0.216, -0.06]:
        lathe(elbow, gold, (0, y, 0), [(0, 0.096), (0.026, 0.098)], 12)
    orb(elbow, steel, (0, -0.289, -0.013), (0.085, 0.108, 0.085))
    orb(elbow, leather, (-s * 0.056, -0.26, -0.073), (0.044, 0.062, 0.04))
    leg = node("hip" + side, hero, (s * 0.127, 0.876, 0))
    lathe(leg, ink, (0, 0, 0), [(-0.386, 0.088), (-0.24, 0.112), (-0.02, 0.119, 0.139)], 12)
    knee = node("knee" + side, leg, (0, -0.38, 0))
    orb(knee, steel, (0, -0.005, -0.021), (0.113, 0.127, 0.115))
    orb(knee, gold, (0, -0.01, -0.123), (0.048, 0.065, 0.018))
    lathe(
        knee,
        leather,
        (0, 0, 0),
        [(-0.38, 0.09, 0.099), (-0.268, 0.092, 0.11), (-0.122, 0.122, 0.126), (-0.076, 0.12)],
        12,
    )
    for y, r in [(-0.13, 0.126), (-0.335, 0.104)]:
        lathe(knee, gold, (0, y, 0), [(0, r, r + 0.004), (0.024, r + 0.002, r + 0.006)], 12)
    foot = node("foot" + side, knee, (0, -0.38, 0))
    lathe(foot, ink, (0, -0.117, -0.048), [(0, 0.112, 0.184), (0.04, 0.115, 0.189)], 14)
    lathe(
        foot,
        leather,
        (0, -0.083, -0.048),
        [(0, 0.116, 0.186), (0.078, 0.11, 0.181), (0.129, 0.095, 0.115, 0.042)],
        14,
    )
    orb(foot, steel, (0, -0.043, -0.162), (0.105, 0.063, 0.084))
for y, r, z in [(0.53, 0.296, 0), (0.577, 0.288, -0.021), (0.62, 0.259, 0)]:
    orb(chest, red, (0, y, z), (r, 0.083, 0.24), 20)
orb(chest, gold, (0, 0.529, -0.239), (0.065, 0.065, 0.026))
orb(chest, aqua, (0, 0.53, -0.262), (0.035, 0.036, 0.012))


# Embroidered, double-sided cloth with an eleven-column deformation lattice.
w, h = 11, 15
anchor = node("Collar", chest, (0, 0.527, 0.217))
silk = node("silk", anchor)
grid = []
for j in range(h):
    v = j / (h - 1)
    for i in range(w):
        u = i / (w - 1)
        grid.append(
            (
                (u - 0.5) * (0.58 + 0.37 * v),
                -v * (1.006 - 0.103 * abs(2 * u - 1) ** 2),
                0.027 + 0.228 * v + (0.016 + 0.042 * v) * sin(6 * pi * u) + 0.035 * sin(pi * u),
            )
        )
bones = [node(f"Thread {i % w:02d}-{i // w:02d}", anchor, p) for i, p in enumerate(grid)]
inverse = np.tile(np.eye(4), (len(grid), 1, 1))
inverse[:, 3, :3] = -np.array(grid)
g["skins"] = [
    {"name": "Sun mantle", "joints": bones, "skeleton": anchor, "inverseBindMatrices": attr(inverse, "MAT4")}
]
g["nodes"][silk]["skin"] = 0
uv = [(i / (w - 1), j / (h - 1)) for j in range(h) for i in range(w)]
tri = []
for i in range(w + 1, w * h):
    if i % w:
        tri.extend((i - w - 1, i - 1, i - w, i - w, i - 1, i))
joints = np.zeros((len(grid), 4), dtype="<u2")
joints[:, 0] = np.arange(len(grid))
g["accessors"].append(
    {"bufferView": view(joints.tobytes()), "count": len(grid), "type": "VEC4", "componentType": 5123}
)
ji = len(g["accessors"]) - 1
cloth = material("Solstice brocade", (1, 1, 1), 0.06, 0.64)
g["materials"][cloth].update(doubleSided=True)
g["materials"][cloth]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
lattice = np.array(grid).reshape(h, w, 3)
dy, dx = np.gradient(lattice, axis=(0, 1))
normals = np.cross(dy, dx).reshape(-1, 3)
normals /= np.linalg.norm(normals, axis=1)[:, None]
attributes = {
    "POSITION": attr(grid, bounds=True),
    "NORMAL": attr(normals),
    "TEXCOORD_0": attr(uv, "VEC2"),
    "JOINTS_0": ji,
    "WEIGHTS_0": attr([[1, 0, 0, 0]] * len(grid), "VEC4"),
}
mesh(silk, [{"attributes": attributes, "indices": attr(tri, "SCALAR", True), "material": cloth}])
# Procedural UV pattern in the GLB. Gold compass, orbital rings and diamond stitching.
im = Image.new("RGB", (768, 1024), (183, 18, 32))
d = ImageDraw.Draw(im)
thread = (255, 192, 75)
shadow = (114, 12, 38)
for y in range(1024):
    t = y / 1024
    d.line((0, y, 768, y), fill=(int(198 - 46 * t), int(20 + 8 * t), int(31 + 13 * t)))
for i, color, width in [(10, shadow, 20), (24, thread, 8), (45, thread, 3), (55, shadow, 2)]:
    d.rectangle((i, i, 767 - i, 1023 - i), outline=color, width=width)
for y in range(70, 980, 48):
    for x in [38, 729]:
        d.polygon([(x, y - 9), (x - 7, y), (x, y + 9), (x + 7, y)], thread)
for y in [128, 857, 902, 949]:
    for x in range(96, 710, 48):
        d.polygon([(x, y - 8), (x - 8, y), (x, y + 8), (x + 8, y)], thread)
cx, cy = 384, 426
for r, c, k in [(182, shadow, 12), (173, thread, 6), (146, thread, 3), (104, shadow, 8)]:
    d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=c, width=k)
for i in range(16):
    a = tau * i / 16
    radius = 204 if i % 2 else 254 if i % 4 else 291 if i % 8 else 338

    def ray(r, b=0, a=a):
        return cx + r * sin(a) + b * cos(a), cy - r * cos(a) + b * sin(a)

    d.polygon([ray(92), ray(132, -14), ray(radius), ray(132, 14)], thread)
for r, c in [(94, thread), (78, shadow), (62, thread), (52, (255, 229, 149))]:
    d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=c)
for x in range(113, 710, 90):
    d.polygon([(x, 772), (x + 20, 806), (x, 840), (x - 20, 806)], outline=thread, width=5)
raw = io.BytesIO()
im.save(raw, format="PNG")
g["images"] = [{"name": "Dawn", "bufferView": view(raw.getvalue()), "mimeType": "image/png"}]
g["textures"] = [{"source": 0}]

# A garden above a sea of hazy basalt pillars.
stage = node("Sunspire")
limestone = material("Limestone", (0.74, 0.604, 0.42))
cap = material("Chalk", (0.9, 0.813, 0.64))
slate = material("Slate", (0.085, 0.178, 0.212))
paving = [
    material(f"Sandstone {i}", (0.59 + t, 0.43 + t, 0.281 + t)) for i, t in enumerate([0.0, 0.05, 0.085, 0.13])
]
grass = [
    material(f"Sage {i}", rgb)
    for i, rgb in enumerate([(0.115, 0.289, 0.156), (0.25, 0.435, 0.135), (0.39, 0.515, 0.137)])
]
rock = [
    material(f"Quartz {i}", rgb)
    for i, rgb in enumerate([(0.14, 0.263, 0.36), (0.205, 0.357, 0.44), (0.34, 0.487, 0.58)])
]
orange = [
    material(f"Autumn {i}", rgb)
    for i, rgb in enumerate([(0.81, 0.17, 0.028), (1, 0.35, 0.035), (0.99, 0.546, 0.051)])
]
evergreen = material("Cypress", (0.015, 0.14, 0.122))
lathe(stage, slate, (0, 0, 0), [(-2, 15.9), (-0.35, 17.6), (-0.04, 17.6)], 96)
lathe(stage, grass[0], (0, 0, 0), [(-0.15, 17.56), (-0.018, 17.56)], 96)
for i in range(12):
    r = i * 0.975 + 0.01
    R = r + 0.954
    count = max(8, round(tau * (r + 0.48) / 1.25))
    for j in range(count):
        a = tau * (j + 0.5 * (i % 2)) / count
        b = a + tau / count

        def pt(angle, radius):
            return (radius * cos(angle), 0, radius * sin(angle))

        mid = (a + b) * 0.5
        if i > 2 and i < 10 and min(abs(sin(mid)), abs(cos(mid))) * (r + 0.45) > 1.86:
            continue
        dA = 0.009 / (r + 0.48)
        m = rng.choice(paving)
        quad(stage, m, pt(a + dA, r), pt(b - dA, r), pt(b - dA, R), pt(a + dA, R))
for r in [2.75, 2.85, 9.84, 11.4]:
    ring(stage, slate, r - 0.035, r + 0.053, 0.003)
    ring(stage, gold, r, r + 0.026, 0.005)
for j in range(16):
    a = tau * j / 16

    def dial(t, k, a=a):
        return (t * cos(a) - k * sin(a), 0.006, t * sin(a) + k * cos(a))

    quad(stage, teal, dial(0.48, 0), dial(0.96, 0.18), dial(2.54 if j % 2 == 0 else 1.79, 0), dial(0.96, -0.18))
ring(stage, gold, 0.89, 1.04, 0.009)
ring(stage, teal, 0, 0.875, 0.01)
# Open colonnade, with a large gateway and a suspended gilded sun at the north end.
for i in range(16):
    angle = tau * i / 16

    def radial(t, z, y, angle=angle):
        return (z * sin(angle) + t * cos(angle), y, -z * cos(angle) + t * sin(angle))

    if i % 4 == 0:
        y = 4.48 if i == 0 else 3.18
        for sign in [-1, 1]:
            base = radial(sign * 2.66, 16.8, 0)
            lathe(stage, limestone, base, [(-3, 0.87), (0.34, 0.87), (0.56, 0.65), (y, 0.59)], 12)
            for height, r, h2, col in [
                (0.08, 0.95, 0.18, slate),
                (0.47, 0.738, 0.13, gold),
                (y - 0.59, 0.63, 0.11, teal),
                (y - 0.25, 0.7, 0.21, gold),
                (y - 0.1, 0.831, 0.24, cap),
            ]:
                lathe(stage, col, (base[0], height, base[2]), [(0, r), (h2, r)], 12)
        arc(stage, limestone, radial(0, 16.8, y), 2.06, 3.26, 0, pi, 1.08, -angle)
        arc(stage, gold, radial(0, 16.8, y), 2.17, 2.25, 0, pi, 1.14, -angle)
        arc(stage, teal, radial(0, 16.8, y), 2.92, 3.14, 0, pi, 1.12, -angle)
        box(stage, gold, radial(0, 16.8, y + 2.69), (0.49, 1.45, 1.21), -angle)
        if i == 0:
            arc(stage, gold, radial(0, 17, 4.16), 1.18, 1.32, 0, tau, 0.22, 0, 48)
            orb(stage, bright, (0, 4.16, -17), (0.81, 0.81, 0.3), 24)
            for q in range(24):
                a = q * tau / 24
                orb(stage, gold, (1.57 * cos(a), 4.16 + 1.57 * sin(a), -17), (0.085, 0.085, 0.085), 6)
    elif i % 2:
        pos = radial(0, 15.92, 0)
        ht = rng.uniform(2.65, 4.05)
        lathe(stage, cap, pos, [(-1.6, 0.62), (0.3, 0.62), (0.47, 0.42), (ht, 0.36), (ht + 0.19, 0.545)], 10)
        for y, r in [(0.36, 0.553), (ht - 0.29, 0.43), (ht + 0.23, 0.56)]:
            lathe(stage, gold, (pos[0], y, pos[2]), [(0, r), (0.075, r)], 10)
        orb(stage, aqua, (pos[0], ht + 0.56, pos[2]), (0.243, 0.266, 0.243))
    # Perimeter trees sit beyond the walking area.
    for j in [-1, 1]:
        x, y, z = radial(j * 1.82, rng.uniform(16.1, 17.3), 0)
        ht = rng.uniform(2.7, 5.5)
        lathe(stage, leather, (x, 0, z), [(-0.9, 0.238), (ht * 0.69, 0.097)], 8)
        if j == -1 and i % 2:
            for k in range(7):
                pt = (x + rng.uniform(-1.16, 1.16), ht + rng.uniform(-0.87, 0.56), z + rng.uniform(-1, 1))
                orb(stage, rng.choice(orange), pt, (1.37, 1.13, 1.27), 8)
        else:
            lathe(
                stage, evergreen, (x, 0, z), [(0.47, 0.36), (ht * 0.42, 0.71), (ht * 0.84, 0.35), (ht, 0.021)], 9
            )
for i in range(1650):
    x, z = rng.uniform(-12, 12), rng.uniform(-12, 12)
    r = sqrt(x * x + z * z)
    if (r < 11.75 and (r > 9.5 or min(abs(x), abs(z)) < 2.46)) or r > 12.9:
        continue
    for a in [0, 2, 4]:
        h2 = rng.uniform(0.045, 0.19)
        p = (x - 0.031 * cos(a), -0.02, z - 0.031 * sin(a))
        q = (x + 0.031 * cos(a), -0.02, z + 0.031 * sin(a))
        apex = (x - 0.09 * sin(a), h2, z + 0.09 * cos(a))
        parts[stage, rng.choice(grass)].extend([(p, q, apex), (p, apex, q)])
    if i % 8 == 0:
        orb(stage, rng.choice([orange[1], bone, bright]), (x, 0.153, z), (0.051, 0.068, 0.055), 6)
for j in range(88):
    a = tau * j / 88
    dist = rng.uniform(26, 62)
    h2 = rng.uniform(-3, 12)
    radius = rng.uniform(1, 5.9)
    p = (sin(a) * dist, h2, cos(a) * dist)
    lathe(
        stage,
        rng.choice(rock),
        p,
        [(-18, radius * 0.48), (-1, radius), (0.4, radius * 0.92), (1.5, radius * 0.41)],
        7,
        a,
    )
    if j % 4 == 0:
        lathe(stage, cap, p, [(1.5, 0.79), (2, 0.79), (2.21, 0.52), (5.6, 0.4), (6.68, 0.03)], 7)


def export():
    groups = defaultdict(list)
    for (owner, mat), tris in parts.items():
        xyz = np.array(tris, dtype=float)
        normals = np.cross(xyz[:, 1] - xyz[:, 0], xyz[:, 2] - xyz[:, 0])
        length = np.linalg.norm(normals, axis=1)
        valid = length > 1.0e-8
        normals = normals[valid] / length[valid, None]
        xyz = xyz[valid].reshape(-1, 3)
        attributes = {"POSITION": attr(xyz, bounds=True), "NORMAL": attr(np.repeat(normals, 3, axis=0))}
        groups[owner].append(
            {"attributes": attributes, "indices": attr(np.arange(len(xyz)), "SCALAR", True), "material": mat}
        )
    for owner, primitives in groups.items():
        mesh(owner, primitives)
    binary.extend(bytes(-len(binary) % 4))
    g["buffers"] = [{"byteLength": len(binary)}]
    data = json.dumps(g, separators=(",", ":")).encode()
    data += b" " * (-len(data) % 4)
    out = struct.pack("<4sIIII", b"glTF", 2, 28 + len(data) + len(binary), len(data), 0x4E4F534A)
    (assets / "Sunspire.glb").write_bytes(out + data + struct.pack("<II", len(binary), 0x004E4942) + binary)


def build():
    export()
    if doc.exists():
        print("Updated geometry only. Move the document aside to regenerate its bindings.")
        return
    pitch = 0.16
    # Rotate the light's local -Z onto the incoming afternoon sun.
    ray = np.array([0.64, -1, -0.48])
    ray /= np.linalg.norm(ray)
    q = np.array([ray[1], -ray[0], 0, 1 - ray[2]])
    scene = {
        "format": "Foundation Scene",
        "version": 1,
        "assetFolder": "Assets",
        "settings": {"name": "Sunspire", "environment": [0.39, 0.585, 0.856], "exposure": 0},
        "nodes": [
            {
                "id": 1,
                "name": "Chase",
                "position": [0.52, 1.045 + 4.08 * sin(pitch), 6 + 4.08 * cos(pitch)],
                "rotation": [-sin(pitch / 2), 0, 0, cos(pitch / 2)],
            },
            {"id": 2, "name": "Afternoon", "position": [0, 10, 0], "rotation": (q / np.linalg.norm(q)).tolist()},
        ],
        "lights": [
            {
                "id": 3,
                "node": 1,
                "flags": 513,
                "color": [1, 0.845, 0.647],
                "power": 6.5,
                "params": [0.024, 0, 0, 0],
            }
        ],
        "cameras": [{"id": 4, "node": 0, "projection": 0, "fov": 0.842, "nearClip": 0.04, "farClip": 130}],
    }
    doc.write_text(json.dumps(scene))
    fields = {
        key: key
        for key in (
            "silk",
            "chest",
            "hipL",
            "hipR",
            "kneeL",
            "kneeR",
            "footL",
            "footR",
            "armL",
            "armR",
            "elbowL",
            "elbowR",
        )
    }
    fields["camera"] = "Chase"
    job = {
        "place": [{"asset": "Sunspire.glb"}],
        "attach": [{"node": "Courier", "script": "Courier.lua", "fields": fields}],
        "save": True,
    }
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "create.json"
        path.write_text(json.dumps(job))
        result = subprocess.run([editor, "--job", doc, path], check=False, stdout=subprocess.PIPE)
        if result.returncode:
            raise RuntimeError(result.stdout.decode())
    saved = json.loads(doc.read_text())
    for instance in saved["instances"]:
        instance["contributeGI"] = saved["nodes"][instance["node"]]["name"] == "Sunspire"
    doc.write_text(json.dumps(saved, indent=2) + "\n")


build()
