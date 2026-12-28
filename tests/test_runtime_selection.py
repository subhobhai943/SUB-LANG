"""Check GNU Make's Rust runtime selection without requiring cross toolchains."""
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROBE = """runtime-selection:
	@echo $(if $(filter yes,$(RUST_ENABLED)),rust,c) $(INTERP_TARGET) $(filter -D%,$(CFLAGS))
"""


class RuntimeSelection(unittest.TestCase):
    def test_compiler_and_rust_targets(self):
        cases = [
            ("x86_64-pc-linux-gnu", "x86_64-unknown-linux-gnu", "rust subi -DLINUX"),
            ("i686-linux-gnu", "i686-unknown-linux-gnu", "rust subi -DLINUX"),
            ("aarch64-linux-gnu", "aarch64-unknown-linux-gnu", "rust subi -DLINUX"),
            ("arm-linux-gnueabihf", "armv7-unknown-linux-gnueabihf", "rust subi -DLINUX"),
            ("riscv64-linux-gnu", "riscv64gc-unknown-linux-gnu", "rust subi -DLINUX"),
            ("riscv32-linux-musl", "riscv32gc-unknown-linux-musl", "rust subi -DLINUX"),
            ("arm64-apple-darwin24.0.0", "aarch64-apple-darwin", "rust subi -DMACOS"),
            ("x86_64-unknown-freebsd14.2", "x86_64-unknown-freebsd", "rust subi -DFREEBSD -DBSD"),
            ("x86_64-unknown-freebsd14.2", "x86_64-unknown-netbsd", "c subi -DFREEBSD -DBSD"),
            ("i686-w64-mingw32", "i686-pc-windows-gnu", "rust subi.exe -DWINDOWS -D__USE_MINGW_ANSI_STDIO=1"),
            ("x86_64-w64-mingw32", "x86_64-pc-windows-msvc", "c subi.exe -DWINDOWS -D__USE_MINGW_ANSI_STDIO=1"),
            ("x86_64-pc-windows-msvc", "x86_64-pc-windows-msvc", "c subi.exe -DWINDOWS"),
            ("x86_64-linux-musl", "x86_64-unknown-linux-gnu", "c subi -DLINUX"),
            ("arm-linux-gnueabi", "armv7-unknown-linux-gnueabihf", "c subi -DLINUX"),
            ("aarch64-linux-android", "aarch64-unknown-linux-gnu", "c subi -DLINUX"),
            ("riscv64-linux-gnu", "riscv32gc-unknown-linux-gnu", "c subi -DLINUX"),
        ]
        for cc, rust, expected in cases:
            with self.subTest(cc=cc, rust=rust):
                result = subprocess.run(
                    ["make", "--no-print-directory", "-s", "-f", "Makefile", "-f", "-",
                     "runtime-selection", "OS=", "UNAME_S=Linux", "USE_RUST=auto",
                     "HAS_CARGO=cargo", "RUST_TARGET=", f"CC_TARGET={cc}", f"RUSTC_HOST={rust}"],
                    cwd=ROOT, input=PROBE, check=True, capture_output=True, text=True, timeout=10,
                )
                self.assertEqual(result.stdout.strip(), expected)


if __name__ == "__main__":
    unittest.main()
