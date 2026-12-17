"""Run with Python 3 and the path to ExampleRenderer_Gltf on an inline RT device."""
import base64
import json
import math
from pathlib import Path
import re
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


def check_generated(folder, field):
    # One UV stream per cooked mesh. FLM3 contains only bindings and texels.
    data = field.read_bytes()
    magic, version, size, count, _, _, _, corners = struct.unpack_from("<8I", data)
    assert (magic, version, size, count, corners) == (0x334d4c46, 3, 128, 2, 0)
    assert len(data) == 48 + count*24 + size*size*28
    first, second = struct.iter_unpack("<II4f", data[48:48+count*24])
    assert first[:2] == (0,0) and second[:2] == (1,0)
    sx,sy,ox,oy = first[2:]
    tx,ty,px,py = second[2:]
    assert 3.5 < tx*ty/(sx*sy) < 4.5
    assert (ox+sx <= px or px+tx <= ox or oy+sy <= py or py+ty <= oy)
    assert not (folder/"LightmapUV.bin").exists()
    manifest = json.loads((folder/"manifest.json").read_text())
    assert [(b["firstIndex"],b["indexCount"]) for b in manifest["bindings"]] == [(0,6),(6,6)]
    assert all("scale" not in b for b in manifest["bindings"])

    def read(file):
        glb = (folder/file).read_bytes()
        length, = struct.unpack_from("<I", glb, 12)
        doc = json.loads(glb[20:20+length])
        primitive = doc["meshes"][0]["primitives"][0]

        def stream(index, layout):
            view = doc["bufferViews"][doc["accessors"][index]["bufferView"]]
            begin = 28+length+view["byteOffset"]
            return list(struct.iter_unpack(layout, glb[begin:begin+view["byteLength"]]))

        attrs = primitive["attributes"]
        return {name:stream(attrs[name], "<ff") for name in attrs if name.startswith("TEXCOORD")}, [
            i for i, in stream(primitive["indices"], "<I")]

    attrs, indices = read(manifest["receivers"])
    unlit, unlit_indices = read("Unlit.glb")
    assert indices == unlit_indices and len(indices) == 12
    assert attrs["TEXCOORD_1"] == unlit["TEXCOORD_0"]
    assert set(attrs["TEXCOORD_0"]) == {(0,0),(2,0),(2,2),(0,2)}
    coords = attrs["TEXCOORD_1"]
    assert len(coords) == 8 and all(0 <= u <= 1 and 0 <= v <= 1 for u,v in coords)
    # Undo each ST to recover the same local UV1. Winding flips for the mirrored instance.
    for (u,v),(x,y) in zip(coords[:4],coords[4:]):
        assert abs((u-ox)/sx - (x-px)/tx) < 1e-6
        assert abs((v-oy)/sy - (y-py)/ty) < 1e-6
    assert indices[6:] == [4+indices[i] for i in (0,2,1,3,5,4)]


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
        return result.stdout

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
    quad(scene, copies=2, uv=False)
    doc = json.loads(scene.read_text())
    doc["nodes"][1].update(scale=[-2,2,1], translation=[5,0,0])
    scene.write_text(json.dumps(doc))
    original = scene.read_bytes()
    generated = root/"generated"
    run(bake, "--size=128", "--samples=65", "--bounces=0", f"--export={generated}")
    assert scene.read_bytes() == original
    check_generated(generated, field)
    saved = field.read_bytes()
    run(load, f"--export={root/'again'}")
    for file in generated.iterdir():
        assert file.read_bytes() == (root/"again"/file.name).read_bytes()
    field.write_bytes(saved[:96] + bytes([saved[96]^1]) + saved[97:])
    run(load, failure="corrupt")
    run(bake, "--grid", failure="TEXCOORD_1")
    run(bake, "--grid", "--unwrap", failure="or --grid")
    run(bake, "--size=4", failure="8..4096")
    quad(scene, copies=2)
    run(bake, "--unwrap", "--size=128", "--samples=1", "--indirect-only", f"--export={root/'repacked'}")
    assert (root/"repacked"/"Receivers.glb").is_file()
    assert not (root/"repacked"/"Unlit.glb").exists()
    run(f"--bake-lightmap={scene}", failure="separate")
    # Every early-retired block must cover the whole hemisphere. The first
    # 256 elevations of a 1025-sample fixed sequence would give Eref ~0.25.
    quad(scene)
    adaptive = run(bake, "--size=16", "--bounces=0", "--surface-cache", "--samples=1025",
                   "--min-samples=256", "--target-gather-rse=0.05")
    assert "Surface cache:" not in adaptive
    assert "256 converged, 0 capped, 65536 paths" in adaptive, adaptive
    for values in struct.iter_unpack("<I12e", field.read_bytes()[72:]):
        assert abs(values[5]+1.02333) < .005
        assert max(abs(x-1) for x in values[4::4]) < .005
    # Uniform radiance gives a uniform guide. A single block cannot use
    # its own pilot. A partial second block must still count every path.
    run(bake, "--size=16", "--samples=64", "--no-guided-gather")
    uniform = field.read_bytes()
    output = run(bake, "--size=16", "--samples=64", "--guided-gather")
    assert "Guided gather:" not in output and field.read_bytes() == uniform
    output = run(bake, "--size=16", "--samples=65")
    assert "Guided gather: 256 paths" in output, output
    for values in struct.iter_unpack("<I12e", field.read_bytes()[72:]):
        assert max(abs(x-1) for x in values[4::4]) < .02

    # No feedback is needed until another block can consume the update.
    run(bake, "--size=16", "--samples=256", "--no-guide-feedback")
    frozen = field.read_bytes()
    output = run(bake, "--size=16", "--samples=256")
    assert "Guide feedback:" not in output and field.read_bytes() == frozen
    for limit in (257, 4097):
        output = run(bake, "--size=16", f"--samples={limit}")
        assert f"Guided gather: {256*(limit-64)} paths" in output, output
        assert f"Guide feedback: {256*(limit-256)} paths" in output, output
        for values in struct.iter_unpack("<I12e", field.read_bytes()[72:]):
            assert max(abs(x-1) for x in values[4::4]) < .01

    # Skip compaction until the minimum. The first eligibility check can
    # happen mid-submission, after several full batches were queued ahead.
    delayed = run(bake, "--size=16", "--samples=2049", "--min-samples=1537", "--target-gather-rse=0.05")
    assert "256 converged, 0 capped, 409600 paths" in delayed, delayed
    run(bake, "--samples=256", "--min-samples=512", "--target-gather-rse=0.02",
        failure="Invalid lightmap cache")
    run(bake, "--surface-cache", "--training-samples=0", failure="Invalid lightmap cache")

    # Two facing, differently oriented receivers span multiple upload chunks.
    # Sparse initial training forces refinement. A non-aligned cap exercises
    # both compacted submissions and the final single-lane tail.
    quad(scene, copies=2)
    doc = json.loads(scene.read_text())
    doc["nodes"][1].update(rotation=[0,1,0,0], translation=[0,0,-1])
    scene.write_text(json.dumps(doc))
    walls = (bake, "--size=192", "--grid")
    run(*walls, "--samples=4096", "--no-guided-gather")
    def reference_rgb():
        return [v[4::4] for v in struct.iter_unpack("<I12e", field.read_bytes()[96:])]
    reference = reference_rgb()
    output = run(*walls, "--samples=1025", "--no-guided-gather", "--surface-cache", "--training-samples=8",
                 "--cache-cell-size=0.04", "--target-gather-rse=0.004")
    assert "Guided gather:" not in output and "Guide feedback:" not in output, output
    training, refinement, reused = map(int, re.search(
        r"(\d+) initial paths, (\d+) refinement paths, (\d+) reused paths", output).groups())
    converged, capped, paths = map(int, re.search(
        r"(\d+) converged, (\d+) capped, (\d+) paths", output).groups())
    occupied, met, black, limited = map(int, re.search(
        r"(\d+) occupied, (\d+) met target, (\d+) black, (\d+) above target", output).groups())
    assert occupied == met + black + limited and occupied > 0, output
    assert refinement % 64 == 0 and limited * 1024 <= refinement <= occupied * 1024, output
    assert training == 8 * (converged + capped) and training > 8 * 8192
    assert refinement > 0 and 0 < reused < paths and min(converged, capped) > 0, output
    assert 256 * converged <= paths - capped * 1025 <= 1024 * converged
    assert (paths - capped * 1025) % 64 == 0
    error = sum((x-y)**2 for a,b in zip(reference_rgb(), reference) for x,y in zip(a,b))
    assert error / sum(x*x for a in reference for x in a) < .001, error

    # After compaction, neighbors must still use the original task indices.
    for flags in [["--no-guide-feedback"], []]:
        guided = run(*walls, "--samples=1025", *flags, "--surface-cache",
                     "--training-samples=8", "--cache-cell-size=0.04", "--target-gather-rse=0.004")
        converged, capped, paths = map(int, re.search(
            r"(\d+) converged, (\d+) capped, (\d+) paths", guided).groups())
        assert min(converged, capped) > 0 and f"Guided gather: {paths-64*(converged+capped)} paths" in guided, guided
        if "--no-guide-feedback" in flags:
            assert "Guide feedback:" not in guided, guided
        else:
            assert f"Guide feedback: {paths-256*(converged+capped)} paths" in guided, guided
        error = sum((x-y)**2 for a,b in zip(reference_rgb(), reference) for x,y in zip(a,b))
        assert error / sum(x*x for a in reference for x in a) < .001, error

    # For these walls all hits are closer than the diagonal of a coarse cell.
    # The cache must fall back to tracing, without changing even one texel.
    run(*walls, "--samples=129", "--no-guided-gather")
    fallback = field.read_bytes()
    output = run(*walls, "--samples=129", "--no-guided-gather", "--surface-cache", "--cache-cell-size=8",
                 "--target-cache-rse=0")
    assert "Cache cells:" not in output
    assert "0 reused paths (0.00%)" in output and field.read_bytes() == fallback, output

    # Fixed training and fixed gather also work independently. A miss must
    # follow the original reference sequence, including indirect-only escape.
    quad(scene)
    output = run(bake, "--size=16", "--indirect-only", "--samples=513", "--no-guided-gather",
                 "--surface-cache", "--training-samples=65", "--target-cache-rse=0")
    assert "16640 initial paths, 0 refinement paths, 0 reused paths" in output, output
    assert not any(field.read_bytes()[72:])
    # A parallel square at unit distance has a closed-form cosine integral.
    # Check both a small sunlit reflector and a larger emitter where the two
    # first-segment MIS techniques must use identical competing PDFs.
    def corner(x, y):
        u, v = math.hypot(1, x), math.hypot(1, y)
        return (x/u*math.atan(y/u) + y/v*math.atan(x/v)) / (2*math.pi)

    for emissive, offset, radius in [(False, 1.25, .2), (True, 0., .85)]:
        quad(scene, copies=2, color=0)
        doc = json.loads(scene.read_text())
        doc["nodes"][1].update(scale=[radius,radius,1], translation=[offset,0,-1], rotation=[0,1,0,0])
        mat = doc["materials"][0]
        mat["pbrMetallicRoughness"]["baseColorFactor"] = [1]*4
        if emissive:
            mat["emissiveFactor"] = [1]*3
            mode = ["--bounces=0"]
        else:
            doc["extensionsUsed"].append(ext)
            doc["extensions"] = {ext:dict(lights=[dict(type="directional", intensity=683*math.pi)])}
            doc["nodes"].append(dict(extensions={ext:dict(light=0)}))
            doc["scenes"][0]["nodes"].append(2)
            mode = ["--indirect-only", "--bounces=1"]
        scene.write_text(json.dumps(doc))
        size = 256
        width = size//2 - 4
        expected = []
        for row in range(width):
            for col in range(width):
                x, y = offset + 1 - (col+.5)*2/width, 1 - (row+.5)*2/width
                expected.append(sum(i*j*corner(x+i*radius, y+j*radius) for i in (1,-1) for j in (1,-1)))

        # Use the same randomized 64-path blocks with early termination disabled.
        errors = []
        for flags in [["--no-guided-gather"], ["--no-guide-feedback"], []]:
            run(bake, "--grid", f"--size={size}", "--samples=1024", "--min-samples=1024",
                "--target-gather-rse=0.01", *mode, *flags)
            pixels = reference_rgb()
            actual = [pixels[(row+2)*size+col+2][0] for row in range(width) for col in range(width)]
            assert abs(sum(actual) / sum(expected) - 1) < .015
            errors.append(sum((a-b)**2 for a,b in zip(actual, expected)))
        assert max(errors[1:]) < .65 * errors[0], errors
        if not emissive:
            assert errors[2] < errors[1], errors
    print("Lightmap integration checks passed.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test(Path(sys.argv[1]).resolve(), Path(directory))
