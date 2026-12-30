#!/usr/bin/env python3
"""Exercise emitted allocator boundaries on every supported Linux CPU target."""
from pathlib import Path
import os
import platform
import shlex
import subprocess
import tempfile
import test_native_all_arches as emu

ROOT = Path(__file__).resolve().parents[1]


def main():
    if platform.system() != 'Linux' or platform.machine().lower() not in ('x86_64', 'amd64'):
        print('SKIP: allocator probe harness currently requires x86-64 Linux')
        return
    sources = ['tests/native_allocator_probe.c'] + [f'src/native/{name}' for name in (
        'x64_runtime.c', 'x64_win_runtime.c', 'x64_emit.c', 'elf64.c',
        'native_asm_kernels.S', 'nir_runtime.c', 'nir_opt.c', 'elf_writer.c',
        'desktop.c', '../core/sub_fast_fallback.c', 'backend_a64.c', 'backend_arm32.c', 'backend_rv64.c', 'backend_rv32.c', 'backend_x86.c')]
    with tempfile.TemporaryDirectory() as td:
        probe = str(Path(td) / 'probe')
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + [
            '-std=gnu11', '-O1', '-ffunction-sections', '-fdata-sections',
            '-Wl,--gc-sections', '-Isrc/include', '-Isrc/core', '-Isrc/native',
            *sources, '-lm', '-o', probe], cwd=ROOT, check=True, timeout=120)
        binary = str(Path(td) / 'program')
        count = 0

        def check(target, request, remaining, status, *mode):
            nonlocal count
            subprocess.run([probe, target, binary, str(request), str(remaining), *mode],
                           check=True, capture_output=True, timeout=15)
            rc, out, err = emu.execute_binary(binary, target)
            case = (target, mode, request, remaining)
            assert rc == status, (case, rc, err)
            assert out == b'', (case, out)
            assert err == (b'RuntimeError: out of memory\n' if status else b''), (case, err)
            count += 1

        for target in ('x86_64-linux', 'aarch64-linux', 'arm32-linux',
                       'riscv64-linux', 'riscv32-linux', 'x86-linux'):
            # (request, remaining capacity, expected status). Requests do not
            # touch the allocated bytes, so even the boundary tests stay small.
            for request, remaining, status in (
                (0, 32, 0), (1, 32, 0), (16, 32, 0), (32, 32, 0),
                (33, 32, 70), (1, 0, 70), (2**64 - 1, 32, 70),
                (2**64 - 7, 32, 70), (2**63, 32, 70), (2**32, 32, 70),
            ):
                check(target, request, remaining, status)
            if target == 'x86_64-linux':
                # The x64 probe starts with a full array already allocated.
                check(target, 0, 32, 0, 'array')
                check(target, 0, 16, 70, 'array')
                continue
            # NIR starts with a 24-byte header + 32-byte data. A neighbor
            # adds 8 bytes and forces a fresh buffer on the first growth.
            for mode, extra in (('array', 0), ('gap', 40)):
                for pushes, capacity in ((5, 8), (9, 16)):
                    needed = 24 + capacity * 8 + extra
                    check(target, pushes, needed, 0, mode)
                    check(target, pushes, needed - 8, 70, mode)
            # Multiplying this capacity by eight would wrap to 32 bytes.
            check(target, 2**61 + 4, 128, 70, 'capacity')
        print(f'{count} native allocator checks passed across six CPU architectures')


if __name__ == '__main__':
    main()
