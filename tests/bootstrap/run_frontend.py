"""G2/G3/G4: compare interpreted and standalone SUB frontend dumps to the C seed."""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
CORPUS = ("tests/conformance", "tests/bootstrap/probes", "examples", "stdlib",
          "selfhost", "subpkg/src")
CASES = {
    "empty": "",
    "coordinates": "\tlet x = 3\r\n/* outer\n /* nested */ */ x // end",
    "keywords": """var const let function fn def return if elif else for while do
end break continue try catch finally throw why tx embed endembed cpp python
javascript rust import ffi ui class extends implements new this super static
private public protected async await yield int float string bool auto void
true false null nil switch case default in and or _foo42""",
    "operators": """(){}[],;?:@ . .. + += ++ - -= -- -> * *= ** **= / /= % %=
= == => ! != < <= << <<= > >= >> >>= & && &= | || |= ^ ^= ~""",
    "numbers": "0xAf_F0 0B10_01 0o7_0 1..9 .25 2. 3E-2 1_000.2_5e+1_0",
    "strings": r"""'one\n' "two\t\x41\\\"\'\$\b\f" `three
four` "π" "a\0b" "" """,
    "interpolation": '"hello $' + '{user} $' + '{fn1({key: "}"},\n 2)}!"',
    "directives": "#embed cpp\n#endembed\n# ordinary comment",
}


INVALID = {
    "break": "if true { break }",
    "continue": "switch 1 { case 1: continue }",
    "function-boundary": "while false { fn bad() { break } }",
    "return": "return 42",
    "missing": "println(unknown_name)",
    "scope": "if true { let temporary = 1 }\nprintln(temporary)",
    "typo": "let result = 3\nprintln(reslt)",
    "function-typo": 'prntln("hello")',
    "duplicate": "let x = 1\nlet x = 2",
    "uninitialized": "let x\nprintln(x)",
    "initializer": "const x",
    "constant": "const n = 2\nn = 3",
    "arity": "fn add(a, b) { return a + b }\nadd(1)",
    "argument": 'fn f(n: int) { return n }\nf("text")',
    "return-type": 'fn f(): int { return "text" }',
    "multiple": "break\ncontinue\nreturn 1",
}
ENV = {"PATH": "", "SUB_PATH": str(ROOT / "stdlib")}


def dump(command, path, invalid=False, diagnostics=False):
    result = subprocess.run([*command, path], cwd=ROOT, env=ENV,
                            capture_output=True, timeout=30)
    if result.returncode != int(invalid):
        raise RuntimeError(f"{command[0]} failed on {path} ({result.returncode})\n"
                           f"{(result.stderr + result.stdout).decode(errors='replace')[:500]}")
    if diagnostics:
        return b"".join(line for line in result.stderr.splitlines(keepends=True)
                        if not line.startswith(b"warning:"))
    return result.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["tokens", "ast", "check"])
    mode = parser.parse_args().mode
    driver = "selfhost/check.sb" if mode == "check" else f"selfhost/dump_{mode}.sb"
    gate = {"tokens": "G2", "ast": "G3", "check": "G4"}[mode]
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        reference = tmp / "seed"
        native = tmp / "frontend"
        # Discard unrelated compiler entry points in utils.c.
        subprocess.run([*shlex.split(os.getenv("CC") or "cc"), "-ffunction-sections",
                        "-Wl,--gc-sections", "-DSUB_DISABLE_ASM", "-Isrc/include",
                        "-Isrc/codegen", "-Isrc/core", "-Isrc/native", "-I.",
                        "tests/bootstrap/frontend_reference.c", "src/core/lexer.c",
                        "src/core/utils.c", "src/core/parser_enhanced.c", "src/core/module.c",
                        "src/core/semantic.c", "src/native/native_asm.c", "-o", reference],
                       cwd=ROOT, check=True)
        subprocess.run([ROOT / "subc", driver, "--native", "-o", native],
                       cwd=ROOT, env=ENV, check=True)
        files = [f for folder in CORPUS for f in sorted((ROOT / folder).glob("*.sb"))]
        cases = {"tokens": CASES, "ast": {}, "check": INVALID}[mode]
        for name, source in cases.items():
            path = tmp / (name + ".sb")
            path.write_bytes(source.encode())
            files.append(path)
        for path in files:
            invalid = mode == "check" and path.parent == tmp
            expected = dump([reference, mode], path, invalid, mode == "check")
            if invalid and b"Semantic error:" not in expected:
                raise AssertionError(f"{path} did not reach semantic analysis")
            for command in ([ROOT / "subi", driver], [native]):
                actual = dump(command, path, invalid)
                if actual != expected:
                    offset = next((i for i, (a, b) in enumerate(zip(actual, expected))
                                   if a != b), min(len(actual), len(expected)))
                    raise AssertionError(
                        f"{path} via {command[0]} at byte {offset}\n"
                        f"seed: {expected[offset:offset+80]!r}\n"
                        f"SUB:  {actual[offset:offset+80]!r}")
        print(f"{gate} passed on {len(files)} inputs across seed, subi and native")


if __name__ == "__main__":
    main()
