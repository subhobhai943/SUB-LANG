"""Build three standalone stages and exercise stage two without host tools."""
import argparse
import hashlib
import platform
import shutil
import time
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "selfhost/subc.sb"

CASES = {
    "branches": """
fn choose(a, b) {
    if a < b { return a - b } else { return a * b }
}
println(choose(4, 11))
println(choose(7, 2))
println(0)
""",
    "loops": """
let total = 0
for i in range(2, 5) {
    for j in range(3) { total = total + i * j }
}
while total > 20 { total = total - 3 }
println(total)
""",
    "forward": """
fn even(n) {
    if n == 0 { return 1 }
    return odd(n - 1)
}
fn odd(n) {
    if n == 0 { return 0 }
    return even(n - 1)
}
println(odd(13))
println(even(13))
""",
    "wide": """
println(0xff)
println(0b111)
println(0o12)
println(-9223372036854775807 - 1)
println(4294967297)
println(-4294967297)
println((15 & 6) | (4 ^ 1))
""",
}


def run(*args, expected=0, cwd=ROOT):
    result = subprocess.run(args, cwd=cwd, env={"PATH": ""}, timeout=30,
                            capture_output=True)
    if result.returncode != expected:
        raise AssertionError(f"{args} exited {result.returncode}: "
                             f"{result.stdout[:300]!r} {result.stderr[:300]!r}")
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path)
    output_dir = parser.parse_args().output_dir
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise SystemExit("The bootstrap compiler currently targets Linux x86-64")
    if output_dir:
        output_dir = output_dir.resolve()
        output_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output_dir) as directory:
        tmp = Path(directory)
        stage1, compiler, stage3 = [tmp / f"subc{i}" for i in (1, 2, 3)]
        start = time.monotonic()
        run(ROOT / "subc", DRIVER, "--native", "-o", stage1)
        run(stage1, DRIVER, compiler)
        # Rebuild from only SUB sources and subc2, outside the checkout.
        # An accidental dependency on the seed or its working directory
        # must not be enough to reproduce a compiler.
        isolated = tmp / "isolated"
        isolated.mkdir()
        shutil.copytree(DRIVER.parent, isolated / "selfhost")
        shutil.copy2(compiler, isolated / "subc2")
        run(isolated / "subc2", "selfhost/subc.sb", "subc3", cwd=isolated)
        (isolated / "subc3").replace(stage3)
        elapsed = time.monotonic() - start
        if compiler.read_bytes() != stage3.read_bytes():
            raise AssertionError("stage two and stage three differ")
        if elapsed >= 10:
            raise AssertionError(f"three-stage build exceeded 10s ({elapsed:.2f}s)")
        digest = hashlib.sha256(compiler.read_bytes()).hexdigest()
        print(f"subc2 == subc3, SHA-256 {digest}, three stages in {elapsed:.2f}s")
        files = [ROOT / "tests/conformance" / name for name in (
            "01_basics.sb", "02_functions.sb", "03_control_flow.sb", "04_recursion.sb",
            "06_strings.sb", "09_loops_and_control.sb", "14_array_bounds.sb",
            "16_shadowing.sb", "17_switch_edges.sb", "21_strings.sb", "22_char_at_range.sb",
            "24_string_methods.sb", "26_reference_semantics.sb", "29_multiline_calls.sb",
        )]
        for name, source in CASES.items():
            path = tmp / (name + ".sb")
            path.write_text(source)
            files.append(path)
        for path in files:
            reference = tmp / "seed"
            run(ROOT / "subc", path, "--native", "-o", reference)
            status = 70 if path.name.startswith(("14_", "22_")) else 0
            expected = run(reference, expected=status)
            interpreted = tmp / (path.stem + ".interpreted")
            native = tmp / (path.stem + ".native")
            run(ROOT / "subi", DRIVER, path, interpreted)
            run(compiler, path, native)
            third = tmp / (path.stem + ".third")
            run(stage3, path, third)
            if native.read_bytes() != third.read_bytes():
                raise AssertionError(f"stage output mismatch on {path}")
            if interpreted.read_bytes() != native.read_bytes():
                raise AssertionError(f"non-identical compiler outputs for {path}")
            if run(native, expected=status) != expected or not expected:
                raise AssertionError(f"output differs from seed for {path}")
            print(f"PASS {path.name}")
        for source in ['println(1.25)', "break", "println(1 + )"]:
            path = tmp / "invalid.sb"
            path.write_text(source)
            output = tmp / "rejected"
            run(compiler, path, output, expected=1)
            if output.exists():
                raise AssertionError(f"emitted executable for {source}")

        if output_dir:
            for stage in (stage1, compiler, stage3):
                stage.replace(output_dir / stage.name)
            print(f"Bootstrap compilers written to {output_dir}")


if __name__ == "__main__":
    main()
