"""Test explicit CPU fallback and optionally require real OpenCL execution."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SUBI = ROOT / ("subi.exe" if os.name == "nt" else "subi")
PROGRAM = """
let query = [0.5]
let document = [2.0]
for target in [1, 3, 63, 64, 65, 769, 16385] {
    while len(query) < target {
        push(query, 0.5)
        push(document, 2.0)
    }
    println(int(gpu_vec_dot(query, document)))
}
println(int(gpu_vec_dot([0.5, -2.0], [4, 3, 7])))
println(int(gpu_vec_dot([], [])))
"""


def check(device, expected):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "score.sb"
        source.write_text(PROGRAM)
        env = dict(os.environ, SUB_DOT_DEVICE=device, SUB_GPU_TRACE="1")
        r = subprocess.run([SUBI, source], cwd=ROOT, env=env,
                           capture_output=True, text=True, timeout=90)
        assert r.returncode == 0, r
        assert r.stdout.splitlines() == ["1", "3", "63", "64", "65", "769", "16385", "-4", "0"], r
        assert r.stderr.count("gpu_vec_dot: " + expected) == 8, r
        print(f"{device}: checked eight {expected} dispatches and empty input")


if __name__ == "__main__":
    check("cpu", "cpu")
    if "--opencl-cpu" in sys.argv:
        check("opencl-cpu", "opencl")
    if "--gpu" in sys.argv:
        check("gpu", "opencl")
