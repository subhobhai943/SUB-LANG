"""Diagnostics shared by the compiler, checker, VM, and AST interpreter."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXT = ".exe" if os.name == "nt" else ""


class ErrorReporting(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)
        self.source = self.work / "sample.sb"

    def tool(self, name, *args, stdin=None):
        return subprocess.run([ROOT / (name + EXT), *args], cwd=self.work, input=stdin,
                              text=True, encoding="utf-8", capture_output=True, timeout=30)

    def error(self, tool, source, *expected):
        self.source.write_text(source, encoding="utf-8")
        options = ["-o", "sample.exe"] if tool == "subc" else []
        result = self.tool(tool, self.source, *options)
        self.assertNotEqual(result.returncode, 0, result)
        for part in expected:
            self.assertIn(part, result.stderr, result.stderr)
        self.assertFalse((self.work / "sample.exe").exists())
        return result

    def test_parser_and_lexer(self):
        for tool in ("subc", "subi"):
            with self.subTest(tool=tool):
                self.error(tool, "let x = (2 + (3 * 4)\n", "add ')'", "line 1, column 9")
                self.error(tool, "let x =\n", "expression after '='")
                result = self.error(tool, 'print("executed")\nlet n = 0b102\n',
                                    "sample.sb:2:13", "0b1010")
                self.assertNotIn("executed", result.stdout)

    def test_call_name_and_json(self):
        source = '  pritn("hello")\n'
        for tool in ("subc", "subi"):
            self.error(tool, source, "sample.sb:1:3", "^~~~~", "did you mean 'print'?")
        result = self.tool("sub", "--check", "--json", "--stdin", stdin=source)
        diag = json.loads(result.stdout)["diagnostics"][0]
        self.assertEqual((diag["line"], diag["column"], diag["length"]), (1, 3, 5))
        self.assertIn("did you mean 'print'?", diag["help"])

    def test_types_and_arity(self):
        self.error("subc", 'let age: int = "ten"\n', "sample.sb:1:16",
                   "Cannot initialize int", "^~~~~", "example 0")
        fn = "fn add(a: int, b: int) { return a + b }\n"
        self.error("subc", fn + "print(add(1))\n", "expects 2 arguments, got 1",
                   "add 1 missing argument")
        self.error("subc", fn + 'print(add(1, "two"))\n', "sample.sb:2:14",
                   "expects int, got string", "example 0")

    def test_nested_runtime_error(self):
        src = ("fn divide(n) {\n    return 12 / n\n}\n"
               "fn outer() {\n    return divide(0)\n}\nprint(outer())\n")
        result = self.error("subi", src, "RuntimeError: division by zero",
                            "sample.sb:2:15", "nonzero", "called from divide()",
                            "sample.sb:5:12", "called from outer()", "sample.sb:7:7")
        self.assertEqual(result.returncode, 70)

    def test_runtime_bounds_and_throw(self):
        self.error("subi", "let a = [1, 2]\nprint(a[4])\n",
                   "sample.sb:2:8", "out of bounds", "indices start at 0")
        self.error("subi", 'throw "oops"\n', "Uncaught exception: oops",
                   "sample.sb:1:1", "try and catch")

    def test_imported_module(self):
        helper = self.work / "helper.sb"
        helper.write_text("fn broken(n) {\n    return 7 / n\n}\n")
        source = 'import "helper"\nprint(broken(0))\n'
        self.error("subi", source, "helper.sb:2:14", "return 7 / n", "sample.sb:2:7")
        helper.write_text("fn broken(n) {\n    return missing\n}\n")
        self.error("subc", source, "helper.sb:2:12", "return missing")

    def test_repl_recovers(self):
        result = self.tool("subi", stdin='print(9 / 0)\nprint("recovered")\n:quit\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("<repl>:1:9", result.stderr)
        self.assertIn("nonzero", result.stderr)
        self.assertIn("recovered", result.stdout)

    def test_long_line(self):
        self.error("subc", " " * 300 + "print(missing_name)\n",
                   "sample.sb:1:307", "print(missing_name)", "^~~~~~~~~~~~")


if __name__ == "__main__":
    unittest.main()
