"""Compiler feedback and native/interpreter parity on Linux x86-64."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def run(*args, **kwargs):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=30, **kwargs)


class AgentVectors(unittest.TestCase):
    def check(self, source, stage=None):
        path = 'tools/"π-query"\\demo.sb'
        result = run("./sub", "--check", "--stdin", "--filename", path, "--json", input=source)
        self.assertEqual(result.returncode, int(stage is not None), result)
        data = json.loads(result.stdout)
        self.assertEqual(data["ok"], stage is None)
        if stage is None:
            self.assertEqual(data["diagnostics"], [])
            return
        error = data["diagnostics"][0]
        self.assertEqual(error["stage"], stage)
        self.assertEqual(error["file"], path)
        self.assertEqual(error["line"], 1)
        self.assertGreater(error["column"], 0)
        self.assertTrue(error["message"])
        return error

    def test_feedback(self):
        self.check('println(vec_dot([1], [2]))')
        self.check('let x = "unterminated', 'lexer')
        self.check('let x = 😀', 'lexer')
        self.check('let x =', 'parser')
        self.check('println(missing_name)', 'semantic')
        for call in ('vec_dot([1])', 'gpu_vec_dot([1])', 'vec_dot(1, [2])', 'vec_dot([true], [2])',
                     'vec_dot([1, "text"], [2])', 'vec_dot([], [], [])'):
            with self.subTest(call=call):
                self.assertIn("vec_dot", self.check(call, 'semantic')["help"])

    def compare(self, source, expected):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'score.sb'
            path.write_text(source)
            exe = Path(temp) / 'score'
            build = run('./subc', path, '--native', '-o', exe)
            self.assertEqual(build.returncode, 0, build)
            for command in [('./subi', path), (exe,)]:
                result = run(*command)
                self.assertEqual(result.returncode, 0, result)
                self.assertEqual(result.stdout.splitlines(), expected)

    def test_lanes_and_remainders(self):
        lines, expected = [], []
        for n in range(14):
            a = [float(i - 4) for i in range(n)]
            b = [float(2 * i + 1) for i in range(n + 2)]
            for x, y in [(a, b), (b, a), (list(map(int, a)), b), (a, list(map(int, b)))]:
                lines.append(f"println(vec_dot({x}, {y}))")
                expected.append(str(int(sum(i*j for i, j in zip(x, y)))))
        self.compare("\n".join(lines), expected)

    def test_reused_arrays(self):
        self.compare("""let a = [1, 2, 3, 4]
println(vec_dot(a, a))
push(a, 5)
println(vec_dot(a, a))
println(vec_dot([], []))
""", ["30", "55", "0"])

    def test_reject_nonnumeric_variable(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'invalid.sb'
            path.write_text('let words = ["hello"]\nprintln(vec_dot(words, [1]))')
            for command in [('./subi', path), ('./subc', path, '--native', '-o', Path(temp) / 'invalid')]:
                result = run(*command)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("vec_dot", result.stderr)

    def test_routing(self):
        self.compare((ROOT / "examples/agent_routing.sb").read_text(), ["search"])


if __name__ == "__main__":
    unittest.main()
