"""Run with Python 3 and the path to ExampleRenderer_Gltf on an inline RT device."""
import base64
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib


def quad(path, copies=1, color=1, uv=True, scale=1):
    binary = bytearray()
    views, accessors = [], []

    def add(values, layout, n):
        data = struct.pack(f"<{len(values)}{'I' if n == 1 else 'f'}", *values)
        views.append(dict(buffer=0, byteOffset=len(binary), byteLength=len(data)))
        binary.extend(data)
        accessors.append(dict(bufferView=len(views)-1, count=len(values)//n, type=layout,
                              componentType=5125 if n == 1 else 5126))
        return len(accessors)-1

    attrs = dict(POSITION=add([-1,-1,0, 1,-1,0, 1,1,0, -1,1,0], "VEC3", 3),
                 NORMAL=add([0,0,-1]*4, "VEC3", 3),
                 TEXCOORD_0=add([0,0, 2,0, 2,2, 0,2], "VEC2", 2))
    accessors[0].update(min=[-1,-1,0], max=[1,1,0])
    if uv:
        attrs["TEXCOORD_1"] = add([0,0, scale,0, scale,scale, 0,scale], "VEC2", 2)
    indices = add([0,2,1, 0,3,2], "SCALAR", 1)
    sky = {"EXT_foundation_environment": dict(type="color", color=[color]*3, strength=1)}
    doc = dict(asset=dict(version="2.0"), extensionsUsed=list(sky), scene=0,
               scenes=[dict(nodes=list(range(copies)), extensions=sky)],
               nodes=[dict(mesh=0, translation=[i*3,0,0]) for i in range(copies)],
               materials=[dict(pbrMetallicRoughness=dict(baseColorFactor=[.25,.5,.75,1], metallicFactor=0))],
               meshes=[dict(primitives=[dict(attributes=attrs, indices=indices, material=0)])],
               buffers=[dict(byteLength=len(binary), uri="data:application/octet-stream;base64," +
                             base64.b64encode(binary).decode())], bufferViews=views, accessors=accessors)
    path.write_text(json.dumps(doc), encoding="utf8")


def texture(row):
    """Encode a two-texel RGBA8 row without external packages."""
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind+data))
    header = struct.pack(">2I5B", 2, 1, 8, 6, 0, 0, 0)
    data = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(bytes([0]+row))) + chunk(b"IEND", b""))
    return dict(uri="data:image/png;base64," + base64.b64encode(data).decode())


def first_exr_pixel(path, channels):
    """Read the first sample from each uncompressed half channel."""
    data = path.read_bytes()
    assert struct.unpack_from("<II", data) == (20000630, 2)
    pos = 8
    while data[pos]:
        key, kind, _ = data[pos:].split(b"\0", 2)
        pos += len(key) + len(kind) + 2
        length, = struct.unpack_from("<I", data, pos)
        pos += 4 + length
    start, = struct.unpack_from("<Q", data, pos+1)
    y, row_bytes = struct.unpack_from("<II", data, start)
    assert y == 0
    return [struct.unpack_from("<e", data, start+8+i*row_bytes//channels)[0]
            for i in reversed(range(channels))]


def check_glb(folder):
    data = (folder/"Unlit.glb").read_bytes()
    magic, version, size, length, kind = struct.unpack_from("<5I", data)
    assert (magic, version, size, kind) == (0x46546c67, 2, len(data), 0x4e4f534a)
    doc = json.loads(data[20:20+length])
    assert "KHR_materials_unlit" in doc["materials"][0]["extensions"]
    primitive = doc["meshes"][0]["primitives"][0]
    uv = doc["accessors"][primitive["attributes"]["TEXCOORD_0"]]
    assert uv["count"] == 4
    binary = 28+length
    offset = doc["bufferViews"][uv["bufferView"]]["byteOffset"]
    assert struct.unpack_from("<8f", data, binary+offset) == (0,0, 1,0, 1,1, 0,1)
    view = doc["bufferViews"][doc["images"][0]["bufferView"]]
    start = binary+view["byteOffset"]
    assert data[start:start+view["byteLength"]] == (folder/"Unlit.png").read_bytes()


def test(exe, root):
    scene = root/"quad.gltf"
    field = root/"quad.flm"
    bake = f"--bake-lightmap={field}"
    load = f"--load-lightmap={field}"

    def run(*args, failure=None):
        result = subprocess.run([exe, scene, *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=120, text=True, errors="replace")
        assert "VUID-" not in result.stdout and "SYNC-HAZARD" not in result.stdout, result.stdout
        if failure:
            assert result.returncode != 0 and failure in result.stdout, result.stdout
        else:
            assert result.returncode == 0, result.stdout

    quad(scene)
    out = root/"baked"
    run(bake, "--size=16", "--samples=513", "--bounces=0", f"--export={out}")
    data = field.read_bytes()
    assert struct.unpack_from("<8I", data) == (0x314d4c46,1,16,1,513,0,0,0)
    assert len(data) == 48+24+16*16*28
    for values in struct.iter_unpack("<I12e", data[72:]):
        dc = values[0]
        assert abs((dc & 511)*2**((dc >> 27)-24) - 1.77245) < .005
        assert abs(values[5]+1.02333) < .005  # signed Z lobe
        assert max(abs(x-1) for x in values[4::4]) < .005

    irradiance = first_exr_pixel(out/"Irradiance.exr", 3)
    direction = first_exr_pixel(out/"Direction.exr", 4)
    unlit = first_exr_pixel(out/"Unlit.exr", 4)
    assert max(abs(x-1) for x in irradiance) < .005
    assert abs((1-direction[2])/direction[3]-1) < .001
    assert max(abs(x-y) for x,y in zip(unlit, [.25,.5,.75,1])) < .005
    check_glb(out)

    second = root/"reloaded"
    run(load, f"--export={second}")
    for file in out.iterdir():
        assert file.read_bytes() == (second/file.name).read_bytes()
    field.write_bytes(data[:-1] + bytes([data[-1]^1]))
    run(load, failure="corrupt")
    field.write_bytes(data)
    quad(scene, color=.5)
    run(load, failure="does not match")
    quad(scene, copies=2)
    run(bake, "--size=32", failure="Overlapping UV1")
    assert field.read_bytes() == data
    run(bake, "--size=32", "--grid", "--indirect-only", "--samples=65", f"--export={root/'indirect'}")
    indirect = field.read_bytes()
    assert struct.unpack_from("<8I", indirect)[3:7] == (2,65,3,1)
    assert not any(indirect[96:])
    assert not (root/"indirect"/"Unlit.glb").exists()
    # Re-evaluate repeated material UVs on a larger export. A flat normal
    # exercises the signed SH path. The gray texel checks sRGB decoding.
    quad(scene)
    doc = json.loads(scene.read_text())
    doc["images"] = [texture([128,0,0,255, 0,255,0,255]), texture([128,128,255,255]*2)]
    doc["textures"] = [dict(source=0),dict(source=1)]
    mat = doc["materials"][0]
    mat["pbrMetallicRoughness"].update(baseColorTexture=dict(index=0), metallicFactor=.5)
    mat.update(normalTexture=dict(index=1,scale=0), emissiveFactor=[.01,.02,.03])
    scene.write_text(json.dumps(doc))
    run(bake, "--size=16", "--samples=129", "--output-size=32", f"--export={root/'mapped'}")
    expected = [.01+.25*.5*.5625*.21586, .02+.5*.5*.4375, .03, 1]
    actual = first_exr_pixel(root/"mapped"/"Unlit.exr",4)
    assert max(abs(x-y) for x,y in zip(actual, expected)) < .003, actual
    run(load)
    # A chart smaller than one texel still needs lighting at its UVs.
    # A directional source of intensity pi (after glTF unit conversion)
    # gives unit E/pi at normal incidence, independent of SH truncation.
    quad(scene, color=0, scale=.01)
    doc = json.loads(scene.read_text())
    ext = "KHR_lights_punctual"
    doc["extensionsUsed"].append(ext)
    doc["extensions"] = {ext:dict(lights=[dict(type="directional", intensity=683*3.14159265)])}
    doc["nodes"].append(dict(rotation=[0,1,0,0], extensions={ext:dict(light=0)}))
    doc["scenes"][0]["nodes"].append(1)
    scene.write_text(json.dumps(doc))
    run(bake, "--size=16", "--samples=256", "--bounces=0", f"--export={root/'direct'}")
    direct = first_exr_pixel(root/"direct"/"Irradiance.exr",3)
    assert max(abs(x-1) for x in direct) < .005, direct
    quad(scene, uv=False)
    run(bake, failure="TEXCOORD_1")
    run(f"--bake-lightmap={scene}", failure="separate")
    print("Lightmap integration checks passed.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test(Path(sys.argv[1]).resolve(), Path(directory))
