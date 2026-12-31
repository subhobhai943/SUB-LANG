"""Direct desktop compilation, including cross builds with no toolchain on PATH."""
import hashlib
import os
import platform
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SUBC = ROOT / ("subc.exe" if os.name == "nt" else "subc")
PE = {"x86-windows": 0x14C, "arm64-windows": 0xAA64, "x86_64-windows": 0x8664}
MACH = {"arm64-macos": 0x100000C, "x86_64-macos": 0x1000007}
HOST_PE = {
    "x86": 0x14C, "i386": 0x14C, "i486": 0x14C, "i586": 0x14C, "i686": 0x14C,
    "amd64": 0x8664, "x86_64": 0x8664,
    "arm64": 0xAA64, "aarch64": 0xAA64,
}


def _host_pe_machine(machine):
    return HOST_PE.get(machine.lower())


class DesktopNative(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.source = self.work / "sample.sb"
        self.source.write_text('print("Hello")\nprint(6 * 7)\n')
        self.env = dict(os.environ, CC="missing-cc", SUB_LLVM="missing-llvm",
                        SUB_CLANG="missing-clang", PATH=str(self.work))

    def build(self, target):
        out = self.work / (target + (".exe" if target in PE else ""))
        result = subprocess.run([SUBC, self.source, "--target", target, "-o", out],
                                env=self.env, capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b"native backend", result.stdout)
        return out

    def check_mach(self, data, cpu):
        magic, arch, _, kind, count, size, flags, _ = struct.unpack_from("<8I", data)
        self.assertEqual((magic, arch, kind), (0xFEEDFACF, cpu, 2))
        self.assertTrue(flags & 0x200000)
        off = 32
        cmds = {}
        for _ in range(count):
            cmd, length = struct.unpack_from("<II", data, off)
            cmds[cmd] = off
            off += length
        self.assertEqual(off, 32 + size)
        entry, = struct.unpack_from("<Q", data, cmds[0x80000028] + 8)
        sig, length = struct.unpack_from("<II", data, cmds[29] + 8)
        self.assertTrue(off <= entry < sig)
        self.assertEqual(sig + length, len(data))
        self.assertEqual(struct.unpack_from(">5I", data, sig), (0xFADE0CC0, length, 1, 0, 20))
        cd = sig + 20
        magic, size, _, _, hashes, _, _, slots, limit = struct.unpack_from(">9I", data, cd)
        self.assertEqual((magic, size, limit), (0xFADE0C02, length - 20, sig))
        self.assertEqual(slots, (limit + 4095) // 4096)
        expected = b"".join(hashlib.sha256(data[i:min(limit, i + 4096)]).digest()
                            for i in range(0, limit, 4096))
        self.assertEqual(data[cd + hashes:], expected)

    def test_windows_run_target_matches_host_architecture(self):
        self.assertEqual(_host_pe_machine("AMD64"), 0x8664)
        self.assertEqual(_host_pe_machine("i686"), 0x14C)
        self.assertEqual(_host_pe_machine("ARM64"), 0xAA64)
        self.assertIsNone(_host_pe_machine("unknown"))

    def test_executables(self):
        machine = platform.machine().lower()
        arm = machine in ("arm64", "aarch64")
        for target, cpu in {**MACH, **PE}.items():
            with self.subTest(target=target):
                out = self.build(target)
                data = out.read_bytes()
                if target in PE:
                    pe, = struct.unpack_from("<I", data, 60)
                    self.assertEqual(data[:2], b"MZ")
                    self.assertEqual(struct.unpack_from("<4sH", data, pe), (b"PE\0\0", cpu))
                    if cpu != 0x8664:
                        for name in (b"msvcrt.dll", b"_read", b"_write", b"_exit"):
                            self.assertIn(name + b"\0", data)
                    run = os.name == "nt" and cpu == _host_pe_machine(machine)
                else:
                    self.check_mach(data, cpu)
                    run = platform.system() == "Darwin" and arm == target.startswith("arm64")
                    if platform.system() == "Darwin":
                        subprocess.run(["codesign", "--verify", out], check=True, timeout=20)
                if run:
                    result = subprocess.run([out], capture_output=True, timeout=15)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout.splitlines(), [b"Hello", b"42"])

    @unittest.skipUnless(platform.system() in ("Darwin", "Windows"), "desktop host required")
    def test_default_host(self):
        out = self.work / ("host.exe" if os.name == "nt" else "host")
        result = subprocess.run([SUBC, self.source, "-o", out], env=self.env,
                                capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b"native backend", result.stdout)
        self.assertEqual(subprocess.check_output([out], timeout=15).splitlines(),
                         [b"Hello", b"42"])

    @unittest.skipUnless(os.name == "nt" and _host_pe_machine(platform.machine()) == 0x8664,
                         "Windows x64 host required")
    def test_windows_temporary_heap(self):
        from test_native_lifetime import array_workload, chunk_workload, object_workload, workload

        for name, (program, expected) in (("local", workload(250_000)),
                                          ("large object", object_workload()),
                                          ("array growth", array_workload(2**22)),
                                          ("multiple chunks", chunk_workload())):
            with self.subTest(name=name):
                self.source.write_text(program)
                exe = self.build("x86_64-windows")
                proc = subprocess.run([exe], capture_output=True, timeout=60)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                self.assertEqual(proc.stdout.splitlines(), expected.splitlines())

    def test_unsupported_operation_does_not_fall_back(self):
        self.source.write_text('print(read_file("missing"))\n')
        for target in [*MACH, "x86-windows", "arm64-windows"]:
            with self.subTest(target=target):
                out = self.work / "unsupported"
                result = subprocess.run([SUBC, self.source, "--target", target, "-o", out],
                                        env=self.env, capture_output=True, timeout=30)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(b"unsupported", result.stderr)
                self.assertFalse(out.exists())


if __name__ == "__main__":
    unittest.main()
