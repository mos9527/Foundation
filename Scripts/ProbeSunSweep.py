"""Compare Rooms sun reconstruction on held-out angles."""

import argparse
from itertools import combinations
from pathlib import Path
import struct
import subprocess

import numpy as np


KEYS = np.arange(-60, 61, 30)
TRAIN = np.arange(-60, 61, 15)
TEST = TRAIN[:-1] + 7.5
SEEDS = (3, 7, 11)


def bake(exe, directory, budget_test):
    directory.mkdir(parents=True, exist_ok=False)

    def run(name, *options):
        print(name, flush=True)
        command = [str(exe), "--visibility-only", "--fixed", "--receiver=0", "--debug=4", "--width=128",
                   f"--save={directory / name}.fapv", f"--capture={directory / 'preview.png'}", *options]
        with (directory / f"{name}.log").open("wb") as log:
            subprocess.run(command, cwd=exe.parent, stdout=log, stderr=subprocess.STDOUT, check=True)

    def sweep(label, angles, seed, paths):
        for angle in angles:
            run(f"{label}_{seed}_{angle:g}", f"--sun={angle:g}", "--no-prt", "--no-surface-cache",
                "--uniform-lights", f"--samples={paths}", f"--seed={seed}")

    for seed in (81, 82):
        sweep("static", np.sort(np.r_[TRAIN, TEST]), seed, 32768)
    for seed in SEEDS:
        for guide in ("uniform", "relit", "receiver"):
            run(f"{guide}_{seed}", "--sun=0", f"--guide={guide}", "--samples=4096",
                "--training-samples=2048", f"--seed={seed}")
    run("validate", f"--load={directory / 'receiver_3.fapv'}", "--sun=7.5", "--freeze")
    if budget_test:
        sweep("pilot", TRAIN, 29, 1024)
        for seed in SEEDS:
            for paths in (4096, 5120, 9216):
                sweep(f"fixed_{paths}", KEYS if paths == 9216 else TRAIN, seed, paths)


class Rooms:
    """Read only the classified single-level Rooms layout in FAPV v15."""

    def __init__(self, directory):
        self.directory = directory
        self.topology = None

    def read(self, name, prt=False):
        raw = (self.directory / f"{name}.fapv").read_bytes()
        dims = struct.unpack_from("<3I", raw, 48)
        n, bricks, children, flags = struct.unpack_from("<4I", raw, 96)
        if (struct.unpack_from("<4sI", raw) != (b"FAPV", 15) or dims != (16, 7, 10)
                or (n, bricks, children, flags) != (1120, 0, 0, 7 if prt else 1)):
            raise ValueError(f"Unexpected Rooms layout in {name}")
        # After RGB SH: base cells, probe validity bits, padded cell masks, relocated positions.
        cells = 15 * 6 * 9
        if struct.unpack_from("<I", raw, 152)[0] != cells:
            raise ValueError(f"Unexpected base coverage in {name}")
        sh = 156 + 12 * cells
        validity = sh + 56 * n + 4 * cells
        end = validity + n // 8 + 4 * ((cells + 3) // 4) + n * 12
        topology = raw[24:96] + raw[152:sh] + raw[sh + 56 * n:end]
        if len(raw) != end + (n * (234 + 270) if prt else 0):
            raise ValueError(f"Unexpected payload size in {name}")
        if self.topology is None:
            self.topology = topology
            self.valid = np.unpackbits(np.frombuffer(raw, "u1", n // 8, validity), bitorder="little").astype(bool)
            self.lower, upper = np.frombuffer(raw, "<f4", 6, 24).astype(float).reshape(2, 3)
            self.step = (upper - self.lower) / (np.array(dims) - 1)
        elif topology != self.topology:
            raise ValueError(f"Layout or validity changed in {name}")

        def halves(offset, width):
            return np.frombuffer(raw, "<f2", n * width, offset).reshape(n, width)[self.valid].astype(float)

        fixed = halves(sh, 28)[:, :27].reshape(-1, 9, 3)
        if not prt:
            return fixed
        # GPUScene/Probes.cpp Resolve, specialized to Rooms.cpp's constant sky and unit sun responses.
        transfer = halves(end, 117)
        sky = transfer[:, :9, None] * np.array([1] + [2/3] * 3 + [.25] * 5)[None, :, None]
        sky = sky + np.sqrt(4 * np.pi) * transfer[:, 9:36].reshape(-1, 9, 3)
        sun = halves(end + n * 234, 135).reshape(-1, 5, 9, 3).transpose(1, 0, 2, 3)
        return fixed + sky * [.12, .15, .2], sun * [2, 1.88, 1.6]

    def sweep(self, label, seed, angles):
        return np.stack([self.read(f"{label}_{seed}_{a:g}") for a in angles])

    def receiver(self, points, normals):
        # ProbeLighting.h SampleVolume with identity axes, no bricks and no octant masks.
        x, y, z = normals.T
        sh = np.stack((np.full_like(x, .28209479), .48860251*y, .48860251*z, .48860251*x,
                       1.09254843*x*y, 1.09254843*y*z, .315391565*(3*z*z-1),
                       1.09254843*x*z, .546274215*(x*x-y*y)), axis=1)
        grid = (points + normals * (.065 * self.step.min()) - self.lower) / self.step
        base = np.floor(grid).astype(int)
        f = grid - base
        ids, weights = [], []
        compact = self.valid.cumsum() - 1
        for corner in np.ndindex(2, 2, 2):
            idx = (base + corner) @ [1, 16, 112]
            ids.append(compact[idx])
            weights.append(self.valid[idx] * np.prod(np.where(corner, f, 1-f), axis=1))
        total = np.sum(weights, axis=0)
        if np.any(total < 1e-6):
            raise ValueError("Receiver has no valid corners")

        def evaluate(field):
            rgb = sum((w / total)[None, :, None] * np.einsum("tpdc,pd->tpc", field[:, i], sh)
                      for i, w in zip(ids, weights))
            return np.maximum(rgb, 0)
        return evaluate

    def receivers(self):
        # Exclude the partition footprint from the floor. Sample the sphere at seven positions.
        x, z = np.meshgrid((np.arange(80)+.5)/10-4, (np.arange(40)+.5)/10-2)
        p = np.stack((x, 0*z, z), axis=-1).reshape(-1, 3)
        p = p[(np.abs(p[:, 0]) >= .07) | (p[:, 2] >= -.4)]
        floor = self.receiver(p, np.tile([0., 1., 0.], (len(p), 1)))
        i = np.arange(512)
        y = (i+.5)/256-1
        phi = np.pi * (3-np.sqrt(5)) * i
        r = np.sqrt(1-y*y)
        normals = np.tile(np.stack((r*np.cos(phi), y, r*np.sin(phi)), axis=1), (7, 1))
        centers = np.repeat([[x, .55, .7] for x in range(-3, 4)], len(i), axis=0)
        return floor, self.receiver(centers + .48 * normals, normals)


def linear(keys, angles):
    return np.stack([np.interp(angles, keys, column) for column in np.eye(len(keys))], axis=1)


def cubic(angles):
    # Cubic Hermite with centered key differences and one-sided endpoint tangents.
    slopes = np.diff(np.eye(5), axis=0)
    tangent = np.vstack((slopes[0], (slopes[1:] + slopes[:-1]) / 2, slopes[-1]))
    u = (angles - KEYS[0]) / 30
    i = np.minimum(u.astype(int), 3)
    t = (u - i)[:, None]
    return (np.eye(5)[i] + (3-2*t)*t**2*slopes[i]
            + t*(1-t)**2*tangent[i] - t**2*(1-t)*tangent[i+1])


def project(weights, series):
    return np.einsum("ij,jpdc->ipdc", weights, series)


def fit_local(pilot):
    # The selector sees only the 1024-path pilot on the training grid.
    scores, matrices = [], []
    for internal in combinations(TRAIN[1:-1], 3):
        keys = [TRAIN[0], *internal, TRAIN[-1]]
        basis = linear(keys, TRAIN)
        inverse = np.linalg.pinv(basis)
        error = project(basis @ inverse, pilot) - pilot
        scores.append(np.mean(error**2, axis=(0, 2, 3)))
        matrices.append(linear(keys, TEST) @ inverse)
    return np.stack(matrices)[np.argmin(scores, axis=0)]


def field_rms(error):
    # Mean over angles, valid probes, RGB and uniformly distributed normals, before clamping.
    return np.sqrt(np.mean(np.sum(error**2, axis=-2)) / (4 * np.pi))


def compare(rooms, budget_test):
    a, b = [rooms.sweep("static", seed, TRAIN) for seed in (81, 82)]
    target = (rooms.sweep("static", 81, TEST) + rooms.sweep("static", 82, TEST)) / 2
    receivers = [(f, f(target)) for f in rooms.receivers()]
    print(f"Valid probes: {rooms.valid.sum()}")

    def midpoint_error(series):
        return series[1::2] - (series[:-1:2] + series[2::2]) / 2

    print("Midpoint residual and half-difference:", field_rms(midpoint_error((a+b)/2)),
          field_rms(midpoint_error((a-b)/2)))
    lin, hermite = linear(KEYS, TEST), cubic(TEST)
    dense = (a+b)/2
    ls = lin @ np.linalg.pinv(linear(KEYS, TRAIN))
    local = fit_local(rooms.sweep("pilot", 29, TRAIN)) if budget_test else None
    if budget_test:
        for label, prediction in [("Linear", project(lin, dense[::2])), ("LS", project(ls, dense)),
                                  ("Local LS", np.einsum("pij,jpdc->ipdc", local, dense))]:
            print(f"High-sample {label}: {field_rms(prediction - target):.6f}")

    rows = {}

    def score(label, prediction):
        values = [field_rms(prediction - target)]
        for evaluate, reference in receivers:
            error = evaluate(prediction) - reference
            per_point = np.sqrt(np.mean(error**2, axis=(0, 2)))
            values.extend([np.sqrt(np.mean(error**2)), np.sqrt(np.mean(np.diff(error, axis=0)**2)),
                           np.percentile(per_point, 95), np.max(per_point)])
        rows.setdefault(label, []).append(values)

    for seed in SEEDS:
        for guide in ("uniform", "relit", "receiver"):
            base, sun = rooms.read(f"{guide}_{seed}", prt=True)
            for mode, weights in (("linear", lin), ("cubic", hermite)):
                result = (base + project(weights, sun)).astype(np.float16).astype(float)
                if (seed, guide, mode) == (3, "receiver", "linear"):
                    diff = result[TEST == 7.5] - rooms.read("validate")
                    print(f"Linear vs --freeze at 7.5 degrees: {field_rms(diff):.3g}")
                    if field_rms(diff) > 1e-4:
                        raise ValueError("CPU reconstruction differs from the engine")
                score(f"{guide} {mode}", result)
        if budget_test:
            five = rooms.sweep("fixed_9216", seed, KEYS)
            nine = rooms.sweep("fixed_5120", seed, TRAIN)
            low = rooms.sweep("fixed_4096", seed, TRAIN)
            score("5 linear", project(lin, five))
            score("5 cubic", project(hermite, five))
            score("9 to 5 LS", project(ls, nine))
            score("9 to 5 local LS", np.einsum("pij,jpdc->ipdc", local, low))
            score("9 linear", project(linear(TRAIN, TEST), nine))
    print("Seed medians      SH       floor    delta    p95      max      sphere   delta    p95      max")
    for label, samples in rows.items():
        print(f"{label:16}", " ".join(f"{v:.6f}" for v in np.median(samples, axis=0)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Saved fields to analyze, or a new directory with --bake")
    parser.add_argument("--bake", type=Path, metavar="EXE", help="Run ExampleRenderer_Probes before analysis")
    parser.add_argument("--budget-test", action="store_true", help="Also compare equal-path static fitting")
    args = parser.parse_args()
    if args.bake:
        bake(args.bake.resolve(strict=True), args.directory.resolve(), args.budget_test)
    compare(Rooms(args.directory), args.budget_test)
