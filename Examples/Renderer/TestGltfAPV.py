"""Run with Python 3 and ExampleRenderer_Gltf on an inline RT device. Add --viewer to render two frames."""
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from TestLightmap import quad


def test(exe, root, viewer):
    scene = root / "planes.gltf"
    field = root / "two planes.fapv"
    bake = f"--bake-apv={field}"
    load = f"--load-apv={field}"

    def run(*args, failure=None):
        result = subprocess.run([exe, scene, *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=120, text=True, errors="replace")
        assert "VUID-" not in result.stdout and "SYNC-HAZARD" not in result.stdout, result.stdout
        if failure:
            assert result.returncode != 0 and failure in result.stdout, result.stdout
        else:
            assert result.returncode == 0, result.stdout
        return result.stdout

    help_text = run("--help")
    assert "--bake-apv" in help_text and "--load-apv" in help_text
    # A flat scene with a transformed parent, a mirrored instance and no UV1.
    quad(scene, copies=2, uv=False)
    doc = json.loads(scene.read_text())
    doc["nodes"][1].update(scale=[-2, 2, 1], translation=[5, 0, 0])
    doc["nodes"].append(dict(children=[0, 1], translation=[3, -1, 2]))
    doc["scenes"][0]["nodes"] = [2]
    scene.write_text(json.dumps(doc))
    original = scene.read_bytes()

    run(bake, "--samples=65", "--bounces=1", "--no-surface-cache")
    data = field.read_bytes()
    assert struct.unpack_from("<4sI", data) == (b"FAPV", 15)
    margin = math.hypot(8, 4) * .01
    bounds = struct.unpack_from("<6f", data, 24)
    expected = [2-margin, -3-margin, 2-margin, 10+margin, 1+margin, 2+margin]
    assert max(abs(a-b) for a, b in zip(bounds, expected)) < 1e-5, bounds
    assert struct.unpack_from("<3I", data, 48) == (13, 8, 2)
    count, bricks, _, flags, samples, bounces, options = struct.unpack_from("<7I", data, 96)
    assert bricks > 0 and 208 + 26*bricks <= count <= 208 + 56*bricks
    assert flags & 2 and options & 1 and not options >> 6 and (samples, bounces) == (65, 1)
    assert "Loaded APV" in run(load, "--frames=0")
    if viewer:
        run(load, "--frames=2")
        run("--frames=1")

    # Neither an old file version nor undefined option bits are supported.
    for offset, value in ((4, 14), (120, options | (1 << 8))):
        invalid = bytearray(data)
        struct.pack_into("<I", invalid, offset, value)
        field.write_bytes(invalid)
        run(load, "--frames=0", failure="invalid APV")

    static = (bake, "--spacing=2", "--levels=0", "--samples=64", "--bounces=0", "--no-prt")
    run(*static)
    data = field.read_bytes()
    assert struct.unpack_from("<3I", data, 48) == (6, 4, 2)
    count, bricks, _, flags, samples, bounces, options = struct.unpack_from("<7I", data, 96)
    assert (count, bricks, samples, bounces) == (48, 0, 64, 0) and not (flags & 2 or options & 1)
    cells, = struct.unpack_from("<I", data, 152)
    assert cells == 15
    sh = 156 + 12 * cells
    assert list(struct.iter_unpack("<3I", data[156:sh])) == [(x, y, 0) for y in range(3) for x in range(5)]
    assert any(data[sh:sh+count*56])
    run(load, "--frames=0")

    run("--bake-apv", failure="Usage")
    run(f"--bake-apv={scene}", failure="separate")
    run(bake, load, failure="Usage")
    run(bake, f"--bake-lightmap={root / 'test.flm'}", failure="Usage")
    run(load, f"--export={root / 'test'}", failure="Usage")
    run(bake, "--grid", failure="--bake-lightmap")
    for invalid in ("--levels=3", "--samples=0", "--bounces=17", "--spacing=0", "--spacing=1m"):
        run(bake, invalid, failure="--spacing")
    run(bake, "--budget=7", failure="--budget option was removed")
    assert field.read_bytes() == data and scene.read_bytes() == original

    doc["scenes"][0]["extensions"]["EXT_foundation_environment"]["strength"] = 0
    scene.write_text(json.dumps(doc))
    run(load, "--frames=0", failure="does not match")
    run(*static)
    assert not any(field.read_bytes()[sh:sh+count*56])
    field.write_bytes(data[:-1])
    run(load, "--frames=0", failure="invalid APV")
    print("glTF APV integration checks passed.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        test(Path(sys.argv[1]).resolve(), Path(directory), "--viewer" in sys.argv[2:])
