"""Run the same control-flow cases through SUB and the dynamic transpilers."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXT = ".exe" if os.name == "nt" else ""
SUB = ROOT / ("sub" + EXT)
SUBI = ROOT / ("subi" + EXT)

SOURCE = '''
let err = "outer"
try {
    throw 41
} catch (err) {
    print(err + 1)
} finally {
    print("cleanup")
}
print(err)
try {
    try {
        throw "inner"
    } finally {
        print("before catch")
    }
} catch (reason) {
    print(reason)
}
try {
    try {
        throw 4
    } catch (x) {
        throw x + 1
    } finally {
        print("before rethrow")
    }
} catch (y) {
    print(y)
}
fn answer() {
    try {
        return 7
    } finally {
        print("before return")
    }
}
print(answer())
for step in range(3) {
    try {
        if step == 0 { continue }
        if step == 1 { break }
    } finally {
        print(step)
    }
}
try {
    try {
        throw "original"
    } finally {
        throw "replacement"
    }
} catch (replacement) {
    print(replacement)
}
let count = 0
do {
    count = count + 1
    if count < 4 {
        continue
    }
} while (count < 2)
print(count)
let bound = 3
for i in range(0, bound) {
    print(i)
    bound = 1
    i = 10
}
let pick = true ? "yes" : "no"
print(pick)

fn truth(v) {
    if v { print("yes") } else { print("no") }
    print(!v)
    print(v || false)
    print(true && v)
}
truth([])
truth({})
truth(0)
truth("")
truth([1])
truth("ok")
fn side_effect() {
    print("evaluated")
    return true
}
print(false && side_effect())
print(true || side_effect())
print(true && side_effect())
let n = 3
for n in range(n) { print(n) }
print(n)
let items = [4, 5]
for items in items { print(items) }
print(items)
let rows = [[1, 2], [3]]
for rows in rows {
    for rows in rows { print(rows) }
    print(rows)
}
print(rows)
let empty = []
if false { print("bad") } elif empty { print("bad") } else { print("empty") }
while empty { print("bad"); break }
let turns = 0
do {
    turns = turns + 1
    if turns > 1 { break }
} while (empty)
print(turns)
'''
EXPECTED = ["42", "cleanup", "outer", "before catch", "inner", "before rethrow",
            "5", "before return", "7", "0", "1", "replacement", "2", "0", "1", "2", "yes"]
EXPECTED += ["no", "true", "false", "false"] * 4
EXPECTED += ["yes", "false", "true", "true"] * 2
EXPECTED += ["false", "true", "evaluated", "true", "0", "1", "2", "3", "4", "5", "[4, 5]"]
EXPECTED += ["1", "2", "[1, 2]", "3", "[3]", "[[1, 2], [3]]", "empty", "1"]


class TranspilerFlow(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.source = self.work / "flow.sb"
        self.source.write_text(SOURCE, encoding="utf-8")

    def invoke(self, *args):
        result = subprocess.run(args, cwd=self.work, capture_output=True, text=True, timeout=40)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.splitlines()

    def check_target(self, target, suffix, *runner):
        out = self.work / ("flow." + suffix)
        self.invoke(SUB, self.source, target, out)
        if not shutil.which(runner[0]):
            self.skipTest(f"{runner[0]} unavailable")
        self.assertEqual(self.invoke(*runner, out), EXPECTED)

    def test_unsupported_targets_report_the_source(self):
        self.source.write_text('try { throw 1 } catch (e) { print(e) }\n')
        for target in ("java", "rust", "swift", "kotlin"):
            for driver in (SUB, ROOT / ("subc" + EXT)):
                with self.subTest(target=target, driver=driver):
                    out = self.work / "output"
                    result = subprocess.run([driver, self.source, target, out], cwd=self.work,
                                            capture_output=True, text=True, timeout=30)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(f"not supported by the {target} transpiler", result.stderr)
                    self.assertIn("flow.sb:1:1", result.stderr)
                    self.assertIn("= help:", result.stderr)
                    self.assertFalse(out.exists())

    def test_interpreter(self):
        self.assertEqual(self.invoke(SUBI, self.source), EXPECTED)

    def test_python(self):
        import sys
        self.check_target("python", "py", sys.executable)

    def test_javascript(self):
        self.check_target("javascript", "js", "node")

    def test_typescript(self):
        if not shutil.which("node") or subprocess.run(
                ["node", "--experimental-strip-types", "-e", "const n: number = 1"],
                capture_output=True, timeout=40).returncode:
            self.skipTest("Node type stripping unavailable")
        self.check_target("typescript", "ts", "node", "--experimental-strip-types")

    def test_ruby(self):
        self.check_target("ruby", "rb", "ruby")


if __name__ == "__main__":
    unittest.main()
