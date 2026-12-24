"""Regenerate Assets/Meridian.glb in Y-up metres with NumPy and Pillow."""

import io
import json
import random
import struct
from collections import defaultdict
from itertools import pairwise
from math import cos, pi, sin, tau
from pathlib import Path

import numpy as np
from PIL import Image

rng = random.Random(103)
origin = (0, 0, 0)
identity = np.eye(3)
materials = []
shapes = []
nodes = []
images = []


def rx(a):
    c, s = cos(a), sin(a)
    return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def ry(a):
    c, s = cos(a), sin(a)
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])


def rz(a):
    c, s = cos(a), sin(a)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


face = rx(-pi / 2)


def material(name, color, rough=0.75, metal=0, glow=None):
    pbr = {"baseColorFactor": [*color, 1], "roughnessFactor": rough, "metallicFactor": metal}
    item = {"name": name, "pbrMetallicRoughness": pbr}
    if glow:
        item["emissiveFactor"] = [v / max(glow) for v in glow]
        item["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": max(glow)}}
    materials.append(item)
    return len(materials) - 1


stone = material("Sandstone", (0.50, 0.39, 0.26))
chalk = material("Alabaster", (0.72, 0.66, 0.5), 0.42)
pier = material("Limestone", (0.43, 0.41, 0.335))
slate = material("Bluestone", (0.156, 0.181, 0.209), 0.48)
basalt = material("Basalt", (0.038, 0.052, 0.063))
bronze = material("Weathered bronze", (0.34, 0.139, 0.045), 0.43, 0.55)
gold = material("Brass", (0.93, 0.467, 0.106), 0.29, 0.72)
glint = material("Leaf gold", (0.96, 0.65, 0.235), 0.22, 0.77)
enamel = material("Celestial blue", (0.025, 0.152, 0.19), 0.23, 0.32)
sunstone = material("Sunstone", (0.91, 0.39, 0.13), 0.19, 0.3, (5.3, 1.8, 0.22))
flame = material("Lamp flame", (1, 0.48, 0.06), 0.37, 0, (16, 4.6, 0.53))
water = material("Water", (0.044, 0.141, 0.157), 0.065, 0.56)
foliage = [
    material("Myrtle", (0.029, 0.125, 0.058)),
    material("Fern", (0.114, 0.284, 0.067)),
    material("New leaves", (0.34, 0.49, 0.085)),
]
for i in [*foliage, chalk]:
    materials[i]["doubleSided"] = True


def textures():
    random_field = np.random.default_rng(341)
    f = np.fft.fftfreq(256) * 256
    u, v = np.meshgrid(f, f)

    def noise(x, y):
        wave = np.fft.fft2(random_field.standard_normal(u.shape))
        a = np.fft.ifft2(wave * np.exp(-0.5 * ((u / x) ** 2 + (v / y) ** 2))).real
        return (a - a.mean()) / a.std()

    def normal(a, scale):
        slopes = [np.roll(a, 1, i) - np.roll(a, -1, i) for i in (1, 0)]
        n = np.dstack([*slopes, np.full_like(a, max(s.std() for s in slopes) / scale)])
        return 127.5 * (1 + n / np.linalg.norm(n, axis=2, keepdims=True))

    strata = noise(2, 4) + 0.57 * noise(5, 17) + 0.41 * noise(21, 37) + 0.24 * noise(88, 90)
    pitted = np.minimum(0, noise(48, 43) + 1.16)
    mineral = 208 + 21 * strata + 33 * pitted
    images.append(("Mineral", np.dstack([mineral, mineral, mineral])))
    images.append(("Pitting", normal(strata + pitted, 0.102)))
    waves = noise(3, 5) + 0.44 * noise(8, 18) + 0.12 * noise(14, 33) + 0.045 * noise(42, 68)
    images.append(("Ripples", normal(waves, 0.033)))
    for m in (stone, pier, slate, basalt):
        materials[m]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
        materials[m]["normalTexture"] = {"index": 1}
    materials[water]["normalTexture"] = {"index": 2}


textures()


class Model:
    def __init__(self, name, pos=origin, parent=0):
        self.name = name
        self.parts = defaultdict(list)
        self.index = len(shapes)
        shapes.append(self)
        self.node = self.instance(name, pos, parent)

    def instance(self, name, pos, parent=0):
        if nodes:
            nodes[parent].setdefault("children", []).append(len(nodes))
        nodes.append({"name": name, "translation": pos, "mesh": self.index})
        return len(nodes) - 1

    def strip(self, m, grid):
        a, b = grid[:-1], grid[1:]
        tris = np.stack([a[:, :-1], b[:, :-1], b[:, 1:], a[:, :-1], b[:, 1:], a[:, 1:]], axis=-2)
        self.parts[m].append(tris.reshape(-1, 3, 3))

    def box(self, m, p, size, rot=identity):
        verts = np.array(
            [[-1, -1, -1], [1, -1, -1], [1, -1, 1], [-1, -1, 1], [-1, 1, -1], [1, 1, -1], [1, 1, 1], [-1, 1, 1]]
        )
        faces = np.array([[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1], [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]])
        corners = (verts * size * 0.5) @ rot.T + p
        self.parts[m].append(corners[faces[:, [0, 1, 2, 0, 2, 3]]].reshape(-1, 3, 3))

    def turn(self, m, p, profile, n=48, rot=identity, span=(0, tau)):
        a = np.linspace(*span, n + 1)
        r, h = np.array(profile).T[:, :, None]
        grid = np.stack([r * np.cos(a), h + np.zeros_like(a), r * np.sin(a)], axis=-1) @ rot.T + p
        self.strip(m, grid)
        if span[1] - span[0] < tau:
            for edge in (grid[::-1, 0], grid[:, -1]):
                self.parts[m].append(np.array([[edge[0], b, c] for b, c in pairwise(edge[1:])]))

    def band(self, m, p, r, R, depth, rot=identity, n=72, span=(0, tau)):
        d = depth * 0.5
        self.turn(m, p, [(r, -d), (R, -d), (R, d), (r, d), (r, -d)], n, rot, span)

    def orb(self, m, p, radius, n=18):
        self.turn(m, p, [(radius * cos(t), radius * sin(t)) for t in np.linspace(-pi / 2, pi / 2, n // 2 + 1)], n)


hall = Model("Meridian Hall", (0, 0.35, 0))
hall.box(basalt, (-1, -0.55, 0), (36, 0.4, 35))
hall.box(slate, (-1, 8.5, -16), (36, 19, 0.5))
for x in (-18, 15):
    hall.box(slate, (x, 6, -1), (0.6, 14, 34))

pool = Model("Mirror pool")
pool.box(water, (0, -0.09, 0), (24, 0.18, 29))

roof = Model("Clerestory")
for x0, x1, z0, z1 in [
    (-18, 16, -12.8, -11.35),
    (-18, 16, -6.6, 18),
    (-18, -17.1, -11.35, -6.6),
    (-4.1, 16, -11.35, -6.6),
]:
    roof.box(basalt, ((x0 + x1) / 2, 11.82, (z0 + z1) / 2), (x1 - x0, 0.62, z1 - z0))

shutters = Model("Roof shutters", (-9.7, 11.46, -8.975), parent=roof.node)
# Open intervals along the skylight in world-space X.
slots = [
    (-16.03, -15.46),
    (-14.53, -14.04),
    (-13.56, -13.25),
    (-12.78, -11.91),
    (-11.32, -10.64),
    (-9.67, -9.35),
    (-8.94, -7.71),
    (-6.43, -5.76),
]
for x0, x1 in zip([-17.2] + [b for a, b in slots], [a for a, b in slots] + [-4]):
    shutters.box(bronze, ((x0 + x1) / 2 + 9.7, 0, 0), (x1 - x0, 0.1, 4.9))

gallery = Model("Gallery steps")
for j in range(4):
    h = 0.18 * (j + 1)
    gallery.box(pier, (0, h - 0.32, -12.62 - j * 0.36), (29, 0.64, 9))
    for s in (1, -1):
        x = 5.7 + j * 0.24
        gallery.box(pier, (s * (x + 4.5), h - 0.32, 1.94 - j * 0.18), (9, 0.64, 20.12 + j * 0.36))
        gallery.box(bronze, (s * (x - 0.01), h - 0.047, 1.94 - j * 0.18), (0.029, 0.026, 20.12 + j * 0.36))
    gallery.box(bronze, (0, h - 0.048, -8.11 - j * 0.36), (18, 0.024, 0.035))

back = [-12.55, -7.3, -3.58, 0.15, 7.1, 11.6]
stations = [-11.8, -6.8, -1.8, 3.2, 8.2]
bases = [(x, 0.72, -11.8) for x in back]
bases += [(x, 0.72, z) for x in (-7.3, 7.1) for z in stations[1:]]
arches = Model("Arcades")
pier_model = Model("Pier 01", bases[0], arches.node)
for i, pos in enumerate(bases[1:], 2):
    pier_model.instance(f"Pier {i:02d}", pos, arches.node)
for h, w, d in (
    (0.095, 1.56, 0.19),
    (0.32, 1.32, 0.27),
    (0.51, 1.42, 0.11),
    (4.81, 1.34, 0.14),
    (4.94, 1.48, 0.12),
):
    pier_model.box(slate, (0, h, 0), (w, d, w))
pier_model.turn(
    pier,
    origin,
    [
        (0.68, 0.55),
        (0.68, 0.63),
        (0.59, 0.74),
        (0.52, 0.86),
        (0.5, 1.1),
        (0.435, 4.34),
        (0.48, 4.39),
        (0.48, 4.47),
        (0.61, 4.69),
        (0.66, 4.75),
    ],
    40,
)
for h, r, d in (
    (0.65, 0.664, 0.044),
    (0.85, 0.557, 0.11),
    (1.01, 0.536, 0.025),
    (4.32, 0.485, 0.085),
    (4.48, 0.517, 0.04),
    (4.75, 0.69, 0.048),
):
    pier_model.band(bronze, (0, h, 0), r - 0.1, r, d, n=36)
for t in np.arange(16) * tau / 16:
    pier_model.box(pier, (0.481 * cos(t), 2.69, 0.481 * sin(t)), (0.067, 3.25, 0.079), ry(-t))
    pier_model.box(gold, (0.52 * cos(t), 4.55, 0.52 * sin(t)), (0.068, 0.127, 0.093), ry(-t) @ rx(pi / 4))
for r, h in ((0.555, 0.875), (0.521, 1.1), (0.52, 4.27), (0.665, 4.731)):
    pier_model.band(gold, (0, h, 0), r - 0.052, r, 0.032, n=40)


def arch(center, radius, rot=identity):
    r = radius - 0.47
    rot = rot @ face
    for i in range(19):
        a, b = pi * i / 19 + 0.0012, pi * (i + 1) / 19 - 0.0012
        arches.band(rng.choice([pier, pier, stone]), center, r, radius, 0.96, rot, 2, (a, b))
    for m, ri, ro, width in [
        (slate, r - 0.06, r + 0.035, 1.07),
        (bronze, r + 0.074, r + 0.11, 1.02),
        (slate, radius - 0.066, radius + 0.03, 1.06),
    ]:
        arches.band(m, center, ri, ro, width, rot, 48, (0, pi))


for x0, x1 in pairwise(back):
    arch(((x0 + x1) / 2, 5.72, -11.8), (x1 - x0) / 2)
for x in (-7.3, 7.1):
    for z0, z1 in pairwise(stations):
        arch((x, 5.72, (z0 + z1) / 2), 2.5, ry(pi / 2))
    arches.box(slate, (x, 8.37, -1.8), (1.3, 0.39, 20.8))
    arches.box(stone, (x, 8.64, -1.8), (1.52, 0.16, 20.8))

screens = Model("Apse screens")
for x in np.arange(-13.5, 14, 1.5):
    screens.box(basalt, (x, 4.3, -15.47), (0.28, 8.1, 0.47))
    screens.box(slate, (x, 4.3, -15.1), (0.145, 8, 0.4))
    screens.box(bronze, (x, 4.2, -14.88), (0.034, 7.8, 0.06))
for y in (1.25, 1.5, 5.28, 8.22, 8.58):
    screens.box(slate, (0, y, -15.25), (29, 0.16, 0.95))
screens.box(slate, (0, 9.43, -12.12), (28, 0.52, 1.4))
screens.box(stone, (0, 9.72, -12.12), (28, 0.11, 1.53))
screens.box(basalt, (0, 10.72, -12.17), (29, 2.01, 0.75))
for y in (9.96, 11.29):
    screens.box(slate, (0, y, -11.74), (29, 0.2, 0.39))
for x in np.arange(-14, 14.1, 0.8):
    screens.box(pier, (x, 10.625, -11.75), (0.16, 1.15, 0.27))
    screens.box(bronze, (x + 0.4, 10.625, -11.73), (0.29, 0.29, 0.22), rz(pi / 4))
for x in back:
    screens.box(slate, (x, 7.43, -12.19), (1.18, 3.62, 0.65))
    screens.band(bronze, (x, 7.85, -11.77), 0.24, 0.36, 0.19, face, 32)
    screens.box(gold, (x, 7.85, -11.68), (0.216, 0.216, 0.09), rz(pi / 4))

lamps = [
    (7.1, 4.04, 0.7),
    (-7.3, 3.86, 0.7),
    (7.1, 3.5, -4.3),
    (-7.3, 3.66, -4.3),
    (-5.44, 4.28, -11.8),
    (-1.715, 4.55, -11.8),
]
lamp = Model("Lantern 01", lamps[0], arches.node)
for i, pos in enumerate(lamps[1:], 2):
    lamp.instance(f"Lantern {i:02d}", pos, arches.node)
for x, y, z in lamps:
    top = 7.29 if z == -11.8 else 7.95
    arches.turn(bronze, (x, 0, z), [(0.017, y + 0.38), (0.017, top)], 8)
lamp.turn(
    gold,
    origin,
    [(0, -0.52), (0.049, -0.41), (0.05, -0.36), (0.18, -0.23), (0.18, -0.18), (0.11, -0.15), (0, -0.15)],
    8,
)
lamp.turn(
    bronze,
    origin,
    [
        (0, 0.15),
        (0.18, 0.15),
        (0.235, 0.192),
        (0.235, 0.22),
        (0.176, 0.23),
        (0.1, 0.35),
        (0.056, 0.368),
        (0.02, 0.49),
    ],
    8,
)
lamp.turn(flame, origin, [(0, -0.18), (0.094, -0.13), (0.13, 0.035), (0.094, 0.16), (0, 0.17)], 12)
for a in np.arange(8) * tau / 8:
    lamp.box(bronze, (0.142 * cos(a), 0, 0.142 * sin(a)), (0.019, 0.39, 0.018), ry(-a))
for h in (0.19, -0.18):
    lamp.band(glint, (0, h, 0), 0.141, 0.188, 0.032, n=8)
lamp.orb(gold, (0, 0.57, 0), 0.064, 8)

platform = Model("Meridian steps", (2.18, 0, 0.43))
for i in range(4):
    h, r = 0.165 * (i + 1), 3.46 - 0.4 * i
    platform.turn(
        slate,
        origin,
        [
            (0, h - 0.235),
            (r - 0.055, h - 0.235),
            (r - 0.055, h - 0.068),
            (r, h - 0.066),
            (r, h - 0.022),
            (r - 0.024, h),
            (0, h),
        ],
        112,
    )
    platform.band(bronze, (0, h - 0.067, 0), r - 0.068, r - 0.009, 0.024, n=112)
    for k in range(32):
        span = ((k + 0.025) * tau / 32, (k + 0.975) * tau / 32)
        platform.band(
            rng.choice([pier, stone, pier]), (0, h + 0.006, 0), r - 0.422, r - 0.056, 0.016, n=4, span=span
        )
platform.band(stone, (0, 0.665, 0), 0.55, 1.64, 0.02, n=96)
platform.band(gold, (0, 0.679, 0), 1.45, 1.49, 0.008, n=96)
for t in np.arange(64) * tau / 64:
    platform.box(bronze, (1.29 * cos(t), 0.68, 1.29 * sin(t)), (0.18, 0.012, 0.037), ry(-t))

plinth = Model("Pedestal", parent=platform.node)
plinth.turn(
    slate,
    origin,
    [
        (0, 0.65),
        (0.99, 0.65),
        (0.99, 0.74),
        (0.94, 0.76),
        (0.94, 0.81),
        (0.84, 0.86),
        (0.7, 0.91),
        (0.65, 0.97),
        (0.58, 1.15),
        (0.67, 1.23),
        (0.67, 1.3),
        (0.48, 1.36),
        (0.35, 1.42),
        (0, 1.42),
    ],
    48,
)
for r, h, d in (
    (0.98, 0.775, 0.03),
    (0.753, 0.91, 0.049),
    (0.675, 0.97, 0.024),
    (0.68, 1.215, 0.026),
    (0.7, 1.29, 0.07),
):
    plinth.band(gold, (0, h, 0), r - 0.124, r, d)
plinth.turn(gold, origin, [(0.425, 1.32), (0.29, 1.51), (0.22, 1.67), (0, 1.67)])

instrument = Model("Armillary", (0, 2.965, 0), parent=platform.node)
axis = ry(-0.21) @ rz(0.32)
instrument.band(bronze, origin, 1.335, 1.47, 0.126, face, 128)
for r in (1.328, 1.454):
    instrument.band(gold, origin, r, r + 0.024, 0.17, face, 128)
for i in range(96):
    t = tau * i / 96
    instrument.box(
        glint, (1.396 * cos(t), 1.396 * sin(t), 0.068), (0.087 if i % 4 == 0 else 0.043, 0.012, 0.02), rz(t)
    )
    if i % 12 == 0:
        instrument.box(gold, (1.49 * cos(t), 1.49 * sin(t), 0.02), (0.118, 0.118, 0.143), rz(t + pi / 4))
        instrument.orb(glint, (1.49 * cos(t), 1.49 * sin(t), 0.095), 0.04, 10)
for ang, r in [(-0.78, 1.266), (0.61, 1.22), (-1.43, 1.18)]:
    instrument.band(gold, origin, r - 0.045, r, 0.058, axis @ ry(ang) @ face, 96)
ecliptic = rz(0.44) @ rx(0.31)
instrument.band(enamel, origin, 1.222, 1.308, 0.194, ecliptic, 128)
for y in (-0.099, 0.099):
    instrument.band(glint, ecliptic @ (0, y, 0), 1.207, 1.32, 0.027, ecliptic, 128)
for i in range(24):
    a = i * tau / 24
    p = ecliptic @ [1.315 * cos(a), 0, 1.315 * sin(a)]
    instrument.box(gold, p, (0.025, 0.074, 0.074), ecliptic @ ry(-a) @ rx(pi / 4))
instrument.turn(gold, origin, [(0.026, -1.65), (0.026, 1.62), (0.085, 1.67), (0, 1.96)], 24, axis)
for h, r in ((-1.49, 0.085), (1.49, 0.085), (1.62, 0.096)):
    instrument.orb(glint, axis @ (0, h, 0), r)
instrument.orb(sunstone, origin, 0.38, 40)
instrument.band(glint, origin, 0.384, 0.412, 0.041, axis, 96)
for i in range(2):
    tilt = rz(-0.51 + i * 0.21) @ rx(0.45 + i * 0.14)
    instrument.band(gold, origin, 0.74 + 0.19 * i, 0.762 + 0.19 * i, 0.026, tilt)
    angle = 0.11 + pi * i
    instrument.orb(
        glint, tilt @ [cos(angle) * (0.75 + i * 0.19), 0, sin(angle) * (0.75 + i * 0.19)], 0.097 - 0.02 * i
    )


def leaf(model, pos, length, width, orientation, color):
    points = np.array(
        [
            [0, 0, 0],
            [-0.55, 0.03, 0.21],
            [-0.48, 0, 0.56],
            [0, -0.22, 1],
            [0.48, 0, 0.56],
            [0.55, 0.03, 0.21],
            [0, 0.17, 0.41],
        ]
    )
    points = np.array(pos) + (points * [width, width, length]) @ orientation.T
    model.parts[color].append(points[[[i, (i + 1) % 6, 6] for i in range(6)]])


def verdure():
    uniform = rng.uniform
    plant = Model("Hanging ivy")

    def drape(x, y, z, length):
        phi = uniform(0, tau)
        start = np.array([x, y, z])
        for i in range(int(12 * length)):
            t = (i + 1) / 12
            shift = [sin(t * 6 + phi) * 0.069, -t, cos(t * 5 - phi) * 0.056]
            p = np.array([x, y, z]) + shift
            v = [0.009, 0.002, 0.005]
            plant.strip(foliage[0], np.array([[start - v, start + v], [p - v, p + v]]))
            angle = phi + i * 2.4 + uniform(-0.45, 0.45)
            size = uniform(0.1, 0.255) * (1 - 0.57 * t / length)
            leaf(plant, p, size, size * 0.74, ry(angle) @ rx(uniform(0.06, 1.24)), rng.choice(foliage))
            start = p

    for s, x in [(-1, -7.3), (1, 7.1)]:
        for z, height, count, size in [
            (3.2, 5.72, 10, 1.76),
            (-1.8, 5.72, 14, 2.35),
            (-6.8, 5.72, 5, 1.33),
            (-4.85, 8.65, 11, 2.16),
            (-9.14, 8.65, 9, 1.9),
        ]:
            for j in range(count):
                width = 0.69 if height < 7 else 1.64
                drape(x - s * uniform(0.68, 0.74), height, z + uniform(-width, width), size * uniform(0.23, 1))
    for x in (-12.3, -7.69, -6.26, -5.72):
        for _ in range(7):
            drape(x + uniform(-0.47, 0.47), 11.53, -6.57 + uniform(0, 0.08), uniform(0.32, 1.98))
    for x in (-7.3, 0.15, 7.1):
        for _ in range(6):
            drape(x + uniform(-0.56, 0.56), 9.75, -11.41, uniform(0.48, 1.67))

    plants = Model("Marsh garden")
    for side in (-1, 1):
        for z, j in [(-6.5, 0), (-4.9, 1), (-1.8, 0), (-1.3, 1), (2.64, 0), (3.1, 1), (4.2, 0)]:
            for _ in range(5):
                p = np.array([side * (5.66 + j * 0.24), j * 0.18 - 0.02, z + uniform(-0.49, 0.49)])
                for i in range(11):
                    leaf(
                        plants,
                        p,
                        uniform(0.12, 0.57),
                        uniform(0.052, 0.11),
                        ry(i * 2.4) @ rx(uniform(-1.53, -0.28)),
                        rng.choice(foliage[:2]),
                    )

    pads = Model("Water lilies")
    for x, z in [
        (-2.35, 6.47),
        (-4.58, 4.36),
        (-3.08, 1.36),
        (-4.74, -1.56),
        (-1.22, 5.12),
        (3.89, 6.18),
        (4.78, 3.75),
    ]:
        for i in range(8):
            a = uniform(0, tau)
            r = uniform(0.13, 1.07)
            radius = uniform(0.072, 0.277)
            p = (x + r * cos(a), uniform(0.006, 0.027), z + r * sin(a))
            tips = np.linspace(0, tau - 0.39, 14) + a
            rim = [[p[0] + radius * cos(t), p[1] + uniform(0, 0.029), p[2] + radius * sin(t)] for t in tips]
            pads.parts[rng.choice(foliage[:2])].append(np.array([[p, b, a] for a, b in pairwise(rim)]))
        for j in range(rng.choice([1, 1, 2])):
            c = np.array([x + uniform(-0.38, 0.38), 0.029, z + uniform(-0.34, 0.34)])
            for i in range(13):
                leaf(pads, c, 0.17 - i * 0.003, 0.074, ry(i * 2.4) @ rx(-0.27 - i * 0.074), chalk)
            pads.orb(glint, c + [0, 0.081, 0], 0.05, 8)


verdure()


def export(path):
    gltf = {
        "asset": {"version": "2.0", "generator": "Meridian"},
        "nodes": nodes,
        "meshes": [],
        "materials": materials,
        "scenes": [{"nodes": [0]}],
        "scene": 0,
        "bufferViews": [],
        "accessors": [],
    }
    binary = bytearray()

    def view(data):
        binary.extend(bytes(-len(binary) % 4))
        gltf["bufferViews"].append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
        binary.extend(data)
        return len(gltf["bufferViews"]) - 1

    def attr(data, kind, bounds=False):
        indices = kind == "SCALAR"
        array = data.astype(("<u2" if data.max() < 65536 else "<u4") if indices else "<f4")
        entry = {
            "bufferView": view(array.tobytes()),
            "count": len(array),
            "type": kind,
            "componentType": (5123 if array.itemsize == 2 else 5125) if indices else 5126,
        }
        if bounds:
            entry.update(min=array.min(axis=0).tolist(), max=array.max(axis=0).tolist())
        gltf["accessors"].append(entry)
        return len(gltf["accessors"]) - 1

    gltf["extensionsUsed"] = ["KHR_materials_emissive_strength"]
    gltf["textures"], gltf["images"] = [], []
    for name, pixels in images:
        blob = io.BytesIO()
        Image.fromarray(np.uint8(np.clip(pixels, 0, 255))).save(blob, format="PNG")
        gltf["textures"].append({"name": name, "source": len(gltf["images"])})
        gltf["images"].append({"name": name, "bufferView": view(blob.getvalue()), "mimeType": "image/png"})
    count = 0
    for shape in shapes:
        primitives = []
        for m, chunks in shape.parts.items():
            xyz = np.concatenate(chunks)
            normals = np.cross(xyz[:, 1] - xyz[:, 0], xyz[:, 2] - xyz[:, 0])
            length = np.linalg.norm(normals, axis=1)
            valid = length > 1e-10
            normals = np.repeat(normals[valid] / length[valid, None], 3, axis=0)
            positions = xyz[valid].reshape(-1, 3)
            count += len(positions) // 3
            if m in (*foliage, chalk, sunstone):
                pts, ids = np.unique(positions, axis=0, return_inverse=True)
                averaged = np.zeros_like(pts)
                np.add.at(averaged, ids.ravel(), normals)
                normals = (averaged / np.linalg.norm(averaged, axis=1, keepdims=True))[ids.ravel()]
            data, idx = np.unique(np.round(np.hstack([positions, normals]), 6), axis=0, return_inverse=True)
            attributes = {"POSITION": attr(data[:, :3], "VEC3", True), "NORMAL": attr(data[:, 3:6], "VEC3")}
            if "normalTexture" in materials[m]:
                axes = np.argmax(np.abs(data[:, 3:]), axis=1)
                uv = np.stack(
                    [np.where(axes == 0, data[:, 2], data[:, 0]), np.where(axes == 1, data[:, 2], data[:, 1])],
                    axis=-1,
                )
                attributes["TEXCOORD_0"] = attr(uv / (5.4 if m == water else 3.43), "VEC2")
            primitives.append({"attributes": attributes, "indices": attr(idx.ravel(), "SCALAR"), "material": m})
        gltf["meshes"].append({"name": shape.name, "primitives": primitives})
    binary.extend(bytes(-len(binary) % 4))
    gltf["buffers"] = [{"byteLength": len(binary)}]
    data = json.dumps(gltf, separators=(",", ":")).encode()
    data += b" " * (-len(data) % 4)
    header = struct.pack("<4sIIII", b"glTF", 2, 28 + len(data) + len(binary), len(data), 0x4E4F534A)
    path.write_bytes(header + data + struct.pack("<II", len(binary), 0x004E4942) + binary)
    print(count, "triangles,", len(binary), "bytes")


if __name__ == "__main__":
    export(Path(__file__).resolve().parent / "Assets" / "Meridian.glb")
