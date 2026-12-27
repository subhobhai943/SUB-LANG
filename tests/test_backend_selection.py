"""Check that direct builds never delegate to a host compiler."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SUBC = ROOT / ("subc.exe" if os.name == "nt" else "subc")


class BackendSelection(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)
        self.source = self.directory / "input.sb"
        self.source.write_text('println("hello")\n')
        self.output = self.directory / "program"
        self.env = dict(os.environ, PATH=str(self.directory), CC="missing-host-compiler")

    def compile(self, *flags):
        return subprocess.run([SUBC, self.source, *flags, "-o", self.output],
                              cwd=self.directory, env=self.env, capture_output=True,
                              encoding="utf-8", timeout=20)

    def test_invalid_backend_combinations(self):
        for flags in [("--native", "--via-c"), ("--via-c", "--native"),
                      ("--target", "arm32-linux", "--via-c"),
                      ("--via-c", "--target", "riscv64-android")]:
            with self.subTest(flags=flags):
                result = self.compile(*flags)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--via-c", result.stderr)
                self.assertNotIn(self.env["CC"], result.stderr)
                self.assertFalse(self.output.exists())

    def test_unknown_target_is_an_error(self):
        result = self.compile("--target", "unknown-os")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown native target", result.stderr)
        self.assertNotIn(self.env["CC"], result.stderr)

    def test_explicit_c_honors_cc(self):
        result = self.compile("--via-c")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(self.env["CC"], result.stderr)

    @unittest.skipUnless(platform.system() == "Linux" and
                         platform.machine() in ("x86_64", "amd64"), "x64 native host")
    def test_no_implicit_retry(self):
        result = self.compile()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(subprocess.check_output([self.output]), b"hello\n")
        self.output.unlink()
        self.source.write_text("println(tls_available())\n")
        result = self.compile("-v")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("dynamic linking", result.stderr)
        self.assertIn("--via-c", result.stderr)
        self.assertNotIn(self.env["CC"], result.stderr)
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
