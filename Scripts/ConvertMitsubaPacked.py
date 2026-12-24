"""Convert a Mitsuba 3 Evermotion gallery scene (unpacked XML) to glTF 2.0.

python -m pip install numpy lz4 "pillow>=11.3"
python Scripts/ConvertMitsubaPacked.py AI57_001/AI57_001.xml Assets --sky-scale 0.075 --exposure 0.5
Requires ImageMagick 7 (magick on PATH) for the EXR sky.

Target: Archinteriors 57 #1. Static packed triangles, perspective sensors,
Principled materials, mesh emitters, directional and rectangular lights.
Approximates texture graphs and layered BSDFs. Ignores custom plugins,
visibility masks, portals and postprocessing. Never runs scene Python code.

Source scenes can be found at: https://mitsuba.readthedocs.io/en/stable/src/gallery.html
"""

import argparse
import json
import math
import re
import shutil
import struct
import subprocess
import xml.etree.ElementTree as ET
from collections import Counter
from pathlib import Path

import lz4.block
import numpy as np
from PIL import Image


def read(f, fmt):
    return struct.unpack(fmt, f.read(struct.calcsize(fmt)))


def array(f, expected):
    size, block = read(f, "<QI")
    if size != expected or not 0 < block <= 16 << 20:
        raise ValueError(f"Bad array header {size}, {block}, expected {expected}")
    data = bytearray()
    while len(data) < size:
        (count,) = read(f, "<I")
        n = min(size - len(data), block)
        piece = lz4.block.decompress(f.read(count), uncompressed_size=n)
        if len(piece) != n:
            raise ValueError("Truncated block")
        data.extend(piece)
    return data


class Packed:
    # https://mitsuba.readthedocs.io/en/stable/src/key_topics/file_formats.html#sec-packed-format
    def __init__(self, f):
        self.f = f
        magic, version, count, offset = read(f, "<8sHH4xQ")
        if magic != b"MIPACKED" or version != 1:
            raise ValueError(f"Unsupported packed container {f.name}")
        f.seek(offset)
        entries = [read(f, "<QQII") for _ in range(count)]
        names = f.read()
        self.offsets = [e[0] for e in entries]
        self.names = [names[i : i + n].decode() for _, _, i, n in entries]
        self.by_name = dict(zip(self.names, self.offsets))

    def mesh(self, index):
        f = self.f
        f.seek(self.offsets[index])
        magic, version, flags, nv, nf, _, _, attrs = read(f, "<4s7I")
        if magic != b"MESH" or version != 1 or flags & 2 or not flags & 1:
            raise ValueError(f"Unsupported mesh {index}, flags {flags}")
        for _ in range(attrs):
            (length,) = read(f, "<I")
            f.seek(length + 2, 1)
        vertices = np.frombuffer(array(f, nv * 32), "<f4").reshape(nv, 8)
        faces = np.frombuffer(array(f, nf * 16), "<u4").reshape(nf, 4)
        if faces[:, :3].max() >= nv or not np.isfinite(vertices).all():
            raise ValueError(f"Invalid mesh {index}")
        return vertices, faces[:, :3], bool(flags & 4)

    def bitmap(self, name, limit):
        f = self.f
        f.seek(self.by_name[name])
        magic, version, fmt, _srgb, _levels, _channels, w, h = read(f, "<4sI4BII")
        if magic != b"BTEX" or version != 1:
            raise ValueError(f"Invalid bitmap {name}")
        size = ((w + 3) // 4) * ((h + 3) // 4) * (8 if fmt == 4 else 16)
        data = array(f, size)
        mode = {4: "L", 5: "RGB", 7: "RGBA"}[fmt]
        im = Image.frombytes(mode, (w, h), bytes(data), "bcn", fmt, f"BC{fmt}")
        im.thumbnail((limit, limit), Image.Resampling.LANCZOS)
        if fmt == 5:  # Two-channel tangent-space normal
            xy = np.asarray(im)[:, :, :2].astype(np.float32) / 127.5 - 1
            z = np.sqrt(np.maximum(0, 1 - (xy * xy).sum(axis=2)))
            im = Image.merge("RGB", (*im.split()[:2], Image.fromarray(np.rint((z + 1) * 127.5).astype("u1"))))
        return im


def value(node, name, default=None):
    param = node.find(f"./*[@name='{name}']") if node is not None else None
    return default if param is None else param.get("value", default)


def vec(s):
    return np.fromstring(s.replace(",", " "), sep=" ")


def unit(v):
    return v / np.linalg.norm(v)


def transform(node):
    result = np.eye(4)
    for op in node.findall("transform[@name='to_world']/*"):
        m = np.eye(4)
        xyz = (
            np.array([float(op.get(k, op.get("value", 1 if op.tag == "scale" else 0))) for k in "xyz"])
            if op.tag != "matrix"
            else None
        )
        if op.tag == "matrix":
            m = vec(op.get("value")).reshape(4, 4)
        elif op.tag == "translate":
            m[:3, 3] = xyz
        elif op.tag == "scale":
            m[:3, :3] = np.diag(xyz)
        elif op.tag == "rotate":
            a = math.radians(float(op.get("angle")))
            x, y, z = unit(xyz)
            k = np.array([[0, -z, y], [z, 0, -x], [-y, x, 0]])
            m[:3, :3] += math.sin(a) * k + (1 - math.cos(a)) * (k @ k)
        elif op.tag == "lookat":
            m[:3, 3] = vec(op.get("origin"))
            forward = unit(vec(op.get("target")) - m[:3, 3])
            left = unit(np.cross(vec(op.get("up")), forward))
            m[:3, :3] = np.column_stack([left, np.cross(forward, left), forward])
        else:
            raise ValueError(op.tag)
        result = m @ result
    return result


def texture(node, name):
    return node.find(f".//texture[@name='{name}']")


def bitmap(tex):
    if tex is None or tex.get("type") == "bitmap":
        return tex
    return tex.find(".//texture[@type='bitmap']")


def remap(im, expr):
    # Common exported glossiness -> roughness and levels nodes.
    match = re.fullmatch(
        r"lerp\(\(([01]\.0)\), \(([01]\.0)\), clip\(\(in\[0\] - ([\d.e+-]+)\) \* ([\d.e+-]+), 0, 1\)\)", expr
    )
    if match:
        lo, hi, offset, gain = map(float, match.groups())
        return im.point(lambda v: round(255 * (lo + (hi - lo) * min(1, max(0, (v / 255 - offset) * gain)))))
    return im


def tint(im, expr):
    # Lerp with a constant in linear RGB. Unsupported graphs use the first bitmap.
    match = re.search(r"clip\(\(([\d.e+-]+)\), 0, 1\); lerp\(in\[0\], rgb\(([^)]+)\)", expr)
    if not match:
        return im
    t = float(match[1])
    c = np.arange(256) / 255
    linear = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    x = linear + (vec(match[2])[:, None] - linear) * t
    srgb = np.where(x <= 0.0031308, 12.92 * x, 1.055 * x ** (1 / 2.4) - 0.055)
    return im.point(np.rint(srgb.clip(0, 1) * 255).astype(int).ravel().tolist())


def tangents(pos, normal, uv, faces):
    """Average UV derivatives at shared vertices and orthogonalize to shading normals."""
    i, j, k = faces.T
    e1, e2 = pos[j] - pos[i], pos[k] - pos[i]
    u1, v1 = (uv[j] - uv[i]).T
    u2, v2 = (uv[k] - uv[i]).T
    det = u1 * v2 - u2 * v1
    # Area weight. Collapsed UV triangles contribute nothing.
    scale = np.linalg.norm(np.cross(e1, e2), axis=1)
    weight = np.divide(scale, det, out=np.zeros_like(scale), where=np.abs(det) > 1e-14)

    def accumulate(x, y):
        deriv = (e1 * x[:, None] - e2 * y[:, None]) * weight[:, None]
        return sum(
            np.column_stack([np.bincount(idx, c, minlength=len(pos)) for c in deriv.T]) for idx in (i, j, k)
        )

    t = accumulate(v2, v1)
    b = accumulate(-u2, -u1)
    t -= normal * np.sum(normal * t, axis=1, keepdims=True)
    bad = np.linalg.norm(t, axis=1) < 1e-12
    n = normal[bad]
    t[bad] = np.cross(n, np.eye(3)[np.argmin(np.abs(n), axis=1)])
    t /= np.linalg.norm(t, axis=1, keepdims=True)
    sign = np.where(np.sum(np.cross(normal, t) * b, axis=1) < 0, -1.0, 1.0)
    return np.column_stack([t, sign])


class Converter:
    def __init__(self, root, out, meshes, textures, limit):
        self.root, self.out, self.limit = root, out, limit
        self.meshes, self.textures = meshes, textures
        self.bsdfs = {b.get("id"): b for b in root.findall("bsdf")}
        self.materials = {}
        self.images = {}
        self.used = set()
        self.stats = Counter()
        self.g = {
            "asset": {"version": "2.0", "generator": "ConvertMitsubaPacked.py"},
            "scene": 0,
            "scenes": [{}],
            "nodes": [],
            "cameras": [],
            "buffers": [],
            "bufferViews": [],
            "accessors": [],
            "meshes": [],
            "materials": [],
            "images": [],
            "textures": [],
        }
        (out / "textures").mkdir(exist_ok=True, parents=True)

    def add(self, table, obj):
        table = self.g[table]
        table.append(obj)
        return len(table) - 1

    def extension(self, obj, key, data):
        obj.setdefault("extensions", {})[key] = data
        self.used.add(key)

    def image(self, tex, kind, alpha=None):
        source, mask = bitmap(tex), bitmap(alpha)
        name, alpha_name = value(source, "name"), value(mask, "name")
        expr = value(tex, "expr", "")
        key = kind, name, expr if kind != "normal" else "", alpha_name
        if key in self.images:
            return self.images[key]
        im = self.textures.bitmap(name, self.limit) if name else None
        if kind == "color":
            if im is not None:
                im = tint(im.convert("RGB"), expr)
            if mask is not None:
                a = self.textures.bitmap(alpha_name, self.limit).getchannel(0)
                if im is None:
                    im = Image.new("RGB", a.size, "white")
                im.putalpha(a.resize(im.size))
        elif kind == "roughness":
            im = remap(im.getchannel(0), expr)
            white = Image.new("L", im.size, 255)
            im = Image.merge("RGB", (white, im, white))
        else:
            im = im.convert("RGB")
        stem = re.sub(r"[^a-zA-Z0-9_-]", "_", (name or alpha_name).split("/")[-1])[:70]
        uri = f"textures/{len(self.images):03}_{stem}_{kind}"
        if kind == "color" and mask is None:
            uri += ".jpg"
            im.save(self.out / uri, quality=95, subsampling=0)
        else:
            uri += ".png"
            im.save(self.out / uri, compress_level=2)
        idx = self.add("textures", {"source": self.add("images", {"uri": uri})})
        self.images[key] = idx
        return idx

    def material(self, shape):
        name = shape.find("ref[@name='bsdf']").get("id")
        b = self.bsdfs[name]
        if b.get("type") == "shadowless":
            name = b.find("ref").get("id")
            b = self.bsdfs[name]
        emitter = shape.find("emitter")
        radiance = value(emitter, "radiance")
        key = name, radiance, value(emitter, "twosided")
        if key in self.materials:
            return self.materials[key]
        bsdfs = list(b.iter("bsdf"))
        types = {s.get("type") for s in bsdfs}
        base = next((s for s in bsdfs if s.get("type") == "principled"), bsdfs[-1])
        kind = base.get("type")
        glass = kind == "dielectric"
        metal = kind == "conductor"
        color = (
            "specular_reflectance"
            if metal
            else "specular_transmittance"
            if glass
            else "reflectance"
            if kind == "diffuse"
            else "base_color"
        )
        color_tex = texture(base, color)
        rough = texture(base, "roughness")
        opacity = texture(b, "opacity")
        alpha = float(vec(value(b, "opacity", "1"))[0])
        rgb = vec(value(base, color, "1 1 1")).clip(0, 1)
        pbr = {
            "baseColorFactor": [*rgb, alpha],
            "metallicFactor": float(vec(value(base, "metallic", str(int(metal))))[0]),
            "roughnessFactor": float(vec(value(base, "roughness", "0" if glass or metal else "1"))[0]),
        }
        mat = {
            "name": name,
            "pbrMetallicRoughness": pbr,
            "doubleSided": "twosided" in types or value(emitter, "twosided") == "true",
        }
        if color_tex is not None or opacity is not None:
            pbr["baseColorTexture"] = {"index": self.image(color_tex, "color", opacity)}
        if opacity is not None:
            mat.update(alphaMode="MASK", alphaCutoff=0.5)
        elif alpha < 1:
            mat["alphaMode"] = "BLEND"
        if rough is not None and bitmap(rough) is None:
            gray = round(255 * vec(value(rough, "in0"))[0])
            pbr["roughnessFactor"] = (
                remap(Image.new("L", (1, 1), gray), value(rough, "expr")).getpixel((0, 0)) / 255
            )
        elif rough is not None:
            pbr["metallicRoughnessTexture"] = {"index": self.image(rough, "roughness")}
        normal = texture(b, "normalmap")
        if normal is not None and normal.get("type") != "blender_bumpmap":
            strength = re.search(r"max\(\(([\d.e+-]+)\)", value(normal, "expr", ""))
            mat["normalTexture"] = {
                "index": self.image(normal, "normal"),
                "scale": float(strength[1]) if strength else 1.0,
            }
        transmission = float(value(base, "spec_trans", int(glass)))
        if transmission:
            self.extension(mat, "KHR_materials_transmission", {"transmissionFactor": transmission})
            self.extension(
                mat, "KHR_materials_ior", {"ior": float(value(base, "int_ior", value(base, "eta", 1.5)))}
            )
        if radiance:
            emission = vec(radiance)
            strength = max(1.0, emission.max())
            mat["emissiveFactor"] = (emission / strength).tolist()
            self.extension(mat, "KHR_materials_emissive_strength", {"emissiveStrength": strength})
        uv = np.eye(4)
        bm = b.find(".//texture[@type='bitmap']/transform/matrix")
        if bm is not None:
            uv = vec(bm.get("value")).reshape(4, 4)
        self.materials[key] = self.add("materials", mat), uv
        return self.materials[key]

    def accessor(self, data, kind, bounds=False):
        indices = kind == "SCALAR"
        data = np.ascontiguousarray(data, dtype="<u4" if indices else "<f4")
        view = self.add(
            "bufferViews",
            {
                "buffer": 0,
                "byteOffset": self.bin.tell(),
                "byteLength": data.nbytes,
                "target": 34963 if indices else 34962,
            },
        )
        self.bin.write(data)
        desc = {"bufferView": view, "count": len(data), "componentType": 5125 if indices else 5126, "type": kind}
        if bounds:
            desc.update(min=data.min(axis=0).tolist(), max=data.max(axis=0).tolist())
        return self.add("accessors", desc)

    def shape(self, shape):
        index = int(value(shape, "index"))
        v, faces, has_uv = self.meshes.mesh(index)
        material, uv = self.material(shape)
        mat = self.g["materials"][material]
        name = self.meshes.names[index]
        # Bake scale, rotation and shear into static geometry, keeping the pivot.
        m = transform(shape)
        linear = m[:3, :3]
        if np.linalg.det(linear) < 0:
            faces = faces[:, ::-1]
        pos = v[:, :3] @ linear.T
        normals = v[:, 3:6] @ np.linalg.inv(linear)
        length = np.linalg.norm(normals, axis=1)
        normals[length < 1e-10] = (0, 1, 0)
        normals /= np.linalg.norm(normals, axis=1)[:, None]
        attrs = {"POSITION": self.accessor(pos, "VEC3", True), "NORMAL": self.accessor(normals, "VEC3")}
        pbr = mat["pbrMetallicRoughness"]
        if has_uv or "normalTexture" in mat or "baseColorTexture" in pbr or "metallicRoughnessTexture" in pbr:
            coords = v[:, 6:] @ uv[:2, :2].T + uv[:2, 3]
            attrs["TEXCOORD_0"] = self.accessor(coords, "VEC2")
            if "normalTexture" in mat:
                attrs["TANGENT"] = self.accessor(tangents(pos, normals, coords, faces), "VEC4")
        prim = {"attributes": attrs, "indices": self.accessor(faces.ravel(), "SCALAR"), "material": material}
        mesh = self.add("meshes", {"name": name, "primitives": [prim]})
        self.add("nodes", {"name": f"{name}_{index}", "mesh": mesh, "translation": m[:3, 3].tolist()})
        self.stats["triangles"] += len(faces)
        self.stats["vertices"] += len(v)

    def camera(self, sensor, number):
        # Mitsuba faces +Z with +X pointing left. glTF looks down -Z.
        m = transform(sensor) @ np.diag([-1, 1, -1, 1])
        defaults = {"$" + n.get("name"): n.get("value") for n in self.root.findall("default")}
        w, h = [value(sensor.find("film"), k) for k in ("width", "height")]
        aspect = float(defaults.get(w, w)) / float(defaults.get(h, h))
        fov = math.radians(float(value(sensor, "fov")))
        if value(sensor, "fov_axis", "x") == "x":
            fov = 2 * math.atan(math.tan(fov / 2) / aspect)
        camera = {
            "yfov": fov,
            "aspectRatio": aspect,
            "znear": float(value(sensor, "near_clip", 0.01)),
            "zfar": float(value(sensor, "far_clip", 1000)),
        }
        name = f"Camera_{number:02}"
        idx = self.add("cameras", {"name": name, "type": "perspective", "perspective": camera})
        self.add("nodes", {"name": name, "camera": idx, "matrix": m.T.ravel().tolist()})

    def lights(self):
        for rect, key, path in [
            (False, "KHR_lights_punctual", "emitter[@type='directional']"),
            (True, "EXT_lights_area", "shape[@type='rectangle'][emitter]"),
        ]:
            lights = []
            for src in self.root.findall(path):
                m = transform(src)
                name = src.get("name")
                if rect:
                    rgb = vec(value(src.find("emitter"), "radiance"))
                    w, h, _ = np.linalg.norm(m[:3, :3], axis=0)
                    m[:3, :3] /= np.linalg.norm(m[:3, :3], axis=0)
                    # The Mitsuba rectangle spans [-1, 1] on each axis.
                    # Foundation divides power by pi * area to recover radiance.
                    light = {
                        "type": "rect",
                        "size": 2 * h,
                        "rect": {"aspect": w / h},
                        "intensity": rgb.max() * math.pi * 4 * w * h,
                    }
                else:
                    rgb = vec(value(src, "irradiance"))
                    light = {"type": "directional", "intensity": rgb.max() * 683}
                if value(src, "flip_normals") != "true":
                    m = m @ np.diag([-1, 1, -1, 1])
                light.update(name=name, color=(rgb / rgb.max()).tolist())
                node = {"name": name, "matrix": m.T.ravel().tolist()}
                self.extension(node, key, {"light": len(lights)})
                self.add("nodes", node)
                lights.append(light)
            if lights:
                self.extension(self.g, key, {"lights": lights})

    def run(self, src, sky_scale=1.0, exposure=None):
        out = self.out
        if self.root.find(".//shape[@type='instance']") is not None:
            raise ValueError("Instance groups are not supported in this static converter")
        if exposure is not None:
            self.extension(self.g, "EXT_foundation_colormanagement", {"postExposure": exposure})
        for filename in ("LICENSE.txt", "README.txt"):
            shutil.copyfile(src.with_name(filename), out / filename)
        credit = (
            (out / "README.txt")
            .read_text(encoding="utf8")
            .split("reasonably similar one:")[-1]
            .strip()
            .split("\n\n")[0]
        )
        credit = " ".join(credit.split())
        self.g["asset"]["copyright"] = credit
        (out / "ATTRIBUTION.txt").write_text(
            f"{credit}\nhttps://creativecommons.org/licenses/by/4.0/\n"
            f"Source: https://files.mitsuba-renderer.org/evermotion/{src.stem}.zip\n"
            "Modified for glTF: static mesh transforms, resampled textures, "
            "approximate materials and lighting. Custom plugins omitted.\n",
            encoding="utf8",
        )
        for number, sensor in enumerate(self.root.findall("sensor"), 1):
            self.camera(sensor, number)
        self.lights()
        scene = self.g["scenes"][0]
        env = self.root.find("emitter[@type='envmap']")
        if env is not None:
            sky = src.parent / "textures" / Path(value(env, "filename")).name
            # ImageMagick reports the linear EXR samples as sRGB. Relabel without a transfer function.
            subprocess.run(["magick", str(sky), "-set", "colorspace", "RGB", str(out / "sky.hdr")], check=True)
            rot = transform(env)
            offset = math.pi / 2 - math.atan2(rot[0, 2], rot[2, 2])
            self.extension(
                scene,
                "EXT_foundation_environment",
                {
                    "type": "hdri",
                    "uri": "sky.hdr",
                    "strength": sky_scale * float(value(env, "scale", 1)),
                    "azimuthOffset": offset,
                },
            )
        binary = out / (src.stem + ".bin")
        with binary.open("wb") as self.bin:
            for shape in self.root.findall("shape"):
                kind = shape.get("type")
                self.stats[kind] += 1
                if kind == "packed":
                    self.shape(shape)
            self.add("buffers", {"uri": binary.name, "byteLength": self.bin.tell()})
        scene["nodes"] = list(range(len(self.g["nodes"])))
        self.g["extensionsUsed"] = sorted(self.used)
        (out / (src.stem + ".gltf")).write_text(json.dumps(self.g, allow_nan=False, indent=2), encoding="utf8")
        print(dict(self.stats), len(self.materials), "materials,", len(self.images), "images")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--max-size", type=int, default=2048)
    parser.add_argument("--sky-scale", type=float, default=1.0, help="Foundation environment multiplier")
    parser.add_argument("--exposure", type=float, help="Foundation post exposure in EV")
    args = parser.parse_args()
    src = args.source
    with src.with_name("meshes.packed").open("rb") as mf, src.with_name("textures.packed").open("rb") as tf:
        Converter(ET.parse(src).getroot(), args.out, Packed(mf), Packed(tf), args.max_size).run(
            src, args.sky_scale, args.exposure
        )
