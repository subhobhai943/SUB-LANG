"""Integration checks for shared LLVM 17+ and the optional host bindings."""
import os
from pathlib import Path
import platform
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[1]
SUBC = ROOT / ("subc.exe" if os.name == "nt" else "subc")
ROUTER = ROOT / "examples/embedded_router.sb"
HOST = ROOT / "tools/embedded"
LINUX = sys.platform.startswith("linux") and platform.machine() in ("x86_64", "amd64")


class Objects(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.obj = self.folder / "program.o"

    def compile(self, source, target="x86_64-linux-object", success=True):
        env = dict(os.environ, PATH=str(self.folder), CC="missing", SUB_CLANG="missing")
        result = subprocess.run([SUBC, source, "--native", "--target", target, "-o", self.obj],
                                cwd=ROOT, capture_output=True, text=True, env=env, timeout=60)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        return result.stderr

    def test_targets(self):
        targets = {
            "arm64-macos": 0x100000c, "x86_64-macos": 0x1000007,
            "arm64-ios": 0x100000c, "arm64-ios-simulator": 0x100000c,
            "x86_64-ios-simulator": 0x1000007,
        }
        for target, cpu in targets.items():
            self.compile(ROUTER, target)
            blob = self.obj.read_bytes()
            self.assertEqual(blob[:4], b"\xcf\xfa\xed\xfe")
            self.assertEqual(int.from_bytes(blob[4:8], "little"), cpu)
            self.assertIn(b"_sub_run", blob)
        for target, cpu in [("arm64-windows", 0xaa64), ("x86-windows", 0x14c)]:
            self.compile(ROUTER, target)
            self.assertEqual(int.from_bytes(self.obj.read_bytes()[:2], "little"), cpu)
        elfs = {cpu + "-linux-object": machine for machine, cpus in [
            (8, ["mips", "mipsel", "mips64", "mips64el"]), (20, ["powerpc"]),
            (21, ["powerpc64", "powerpc64le"]), (43, ["sparc64"]), (258, ["loongarch64"]),
            (22, ["s390x"]), (62, ["x86_64"]), (183, ["aarch64"])] for cpu in cpus}
        for system in ("freebsd", "netbsd", "openbsd", "dragonfly"):
            elfs["x86_64-" + system] = 62
            if system != "dragonfly":
                elfs["aarch64-" + system] = 183
        for target, cpu in elfs.items():
            with self.subTest(target=target):
                self.compile(ROUTER, target)
                blob = self.obj.read_bytes()
                self.assertEqual(blob[:4], b"\x7fELF")
                self.assertEqual(int.from_bytes(blob[18:20], "little" if blob[5] == 1 else "big"), cpu)

    @unittest.skipUnless(LINUX, "x86-64 Linux host")
    def test_against_interpreter(self):
        cases = sorted((ROOT / "tests/conformance").glob("*.sb"))
        cases += [ROOT / "tests/agent_vectors.sb", ROOT / "examples/agent_routing.sb",
                  ROOT / "tests/native_formatting.sb", ROOT / "tests/native_array_ops.sb"]
        binary = self.folder / "console"
        for source in cases:
            with self.subTest(program=source.name):
                self.compile(source)
                subprocess.run([os.getenv("CC") or "clang", HOST / "console.c", self.obj, "-lm",
                                "-o", binary], check=True)
                ref = subprocess.run([ROOT / "subi", source], cwd=ROOT, capture_output=True, timeout=30)
                actual = subprocess.run([binary], input=b"", capture_output=True, timeout=30)
                self.assertEqual(actual.returncode, ref.returncode)
                if ref.returncode:
                    self.assertTrue(actual.stdout.startswith(ref.stdout + b"RuntimeError:"))
                else:
                    self.assertEqual(actual.stdout, ref.stdout)

    @unittest.skipUnless(all(shutil.which(x) for x in ("llc", "lld-link", "llvm-dlltool")),
                         "Windows packaging requires LLVM tools")
    def test_console_pe(self):
        for target, machine in [("x86-windows", 0x14c), ("arm64-windows", 0xaa64)]:
            binary = self.folder / (target + ".exe")
            subprocess.run([sys.executable, HOST / "windows.py", ROUTER, "--target", target,
                            "-o", binary, "--compiler", SUBC], check=True, stdout=subprocess.PIPE)
            data = binary.read_bytes()
            pe = int.from_bytes(data[60:64], "little")
            self.assertEqual(data[pe:pe+4], b"PE\0\0")
            self.assertEqual(int.from_bytes(data[pe+4:pe+6], "little"), machine)
            self.assertIn(b"kernel32.dll", data.lower())
            self.assertIn(b"ReadFile\0", data)

    def test_reject_unsupported(self):
        for code, reason in [('ffi "lib.so" { fn f(a: int): int }', 'link-time'),
                             ('println(db_query(1,"SELECT ?",[2]))', 'arguments'),
                             ('println(read_file("test"))', 'OS service')]:
            src = self.folder / "reject.sb"
            src.write_text(code)
            self.assertIn(reason, self.compile(src, success=False))
            self.assertFalse(self.obj.exists())

    def link(self, code):
        src = self.folder / "service.sb"
        src.write_text(code)
        self.compile(src)
        helper = self.folder / "helper.c"
        helper.write_text("double mix(long long a, double b){ return a + b; }")
        binary = self.folder / "service"
        subprocess.run([os.getenv("CC") or "clang", "-Isrc/include", "-Isrc/native", helper,
                        HOST / "services.c", HOST / "console.c", self.obj, "src/core/sub_db.o",
                        "src/core/sub_tls.o", "-ldl", "-lm", "-o", binary], cwd=ROOT, check=True)
        return binary

    @unittest.skipUnless(LINUX, "x86-64 Linux host")
    def test_ffi_and_database(self):
        binary = self.link('''
ffi {
    fn mix(a: int, b: float): float
}
println(mix(5, 2.5))
let db = sqlite_open()
println(db_driver(db))
println(db_begin(db))
let created = db_exec(db, "CREATE TABLE items (id INTEGER)")
println(created.ok)
let inserted = db_exec(db, "INSERT INTO items VALUES (42)")
println(inserted.rows_affected)
let rows = db_query(db, "SELECT id FROM items")
println(rows[0].id)
println(rows)
println(db_rollback(db))
println(db_close(db))
''')
        self.assertEqual(subprocess.check_output([binary], input=b"", timeout=10),
                         b"7.5\nsqlite\ntrue\ntrue\n1\n42\n[{id: 42}]\ntrue\ntrue\n")

    @unittest.skipUnless(LINUX, "x86-64 Linux host")
    def test_tls(self):
        cert, key = self.folder / "cert.pem", self.folder / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost",
                        "-keyout", key, "-out", cert], check=True, stderr=subprocess.PIPE)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        with socket.socket() as server:
            server.bind(("127.0.0.1", 0))
            server.settimeout(10)
            server.listen()
            binary = self.link(f'''
let conn = tls_connect("localhost", {server.getsockname()[1]}, true, "{cert}")
println(tls_write(conn, "ping"))
println(tls_read(conn, 32))
tls_close(conn)
''')
            def reply():
                sock, _ = server.accept()
                sock.settimeout(5)
                with context.wrap_socket(sock, server_side=True) as client:
                    if client.recv(4) == b"ping":
                        client.sendall(b"pong")

            thread = threading.Thread(target=reply, daemon=True)
            thread.start()
            try:
                self.assertEqual(subprocess.check_output([binary], input=b"", timeout=12), b"4\npong\n")
            finally:
                thread.join(11)


if __name__ == "__main__":
    unittest.main()
