"""Run a Foundation scene job and optionally narrow the JSON report."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path, help="Saved .fndoc project")
    parser.add_argument("job", nargs="?", help="JSON file, '-' for stdin, or omit for inventory")
    suffix = ".exe" if sys.platform == "win32" else ""
    parser.add_argument("--editor", default=f"cmake-build-release/bin/Editor{suffix}")
    parser.add_argument("--only", nargs="+", metavar="KEY", help="Keep selected top-level report keys")
    args = parser.parse_args()

    with TemporaryDirectory() as temp:
        job = args.job
        if job is None or job == "-":
            job = Path(temp) / "job.json"
            job.write_bytes(sys.stdin.buffer.read() if args.job == "-" else b"{}")
        result = subprocess.run([args.editor, "--job", args.project, job], stdout=subprocess.PIPE)

    if result.returncode or not args.only:
        sys.stdout.buffer.write(result.stdout)
    else:
        report = json.loads(result.stdout)
        keys = {"ok", "saved", *args.only}
        print(json.dumps({k: v for k, v in report.items() if k in keys}))
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
