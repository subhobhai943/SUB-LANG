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
            # An intervening allocation forces a copy on the first growth.
            # Include the old buffer and the aligned gap in its required space.
            x64 = target == 'x86_64-linux'
            header, alignment = (48, 16) if x64 else (24, 8)
            for mode, extra in (('array', 0), ('gap', 32 + alignment)):
                for pushes, capacity in ((5, 8), (9, 16)):
                    needed = header + capacity * 8 + extra
                    check(target, pushes, needed, 0, mode)
                    check(target, pushes, needed - alignment, 70, mode)
            # Multiplying this capacity by eight would wrap to 32 bytes.
            check(target, 2**61 + 4, 128, 70, 'capacity')
            if x64:
                check(target, 2**60 + 2, 128, 70, 'doubling')
                check(target, 2**60, 128, 70, 'format_array')
                check(target, 2**59, 128, 70, 'format_object')
                # Dynamic arrays relocate both the data and the kind bytes.
                for pushes, needed in ((5, 176), (9, 320)):
                    check(target, pushes, needed, 0, 'dynamic')
                    check(target, pushes, needed - 16, 70, 'dynamic')
            else:
                # The first mixed element adds an aligned tag table. Each
                # growth relocates both the value slots and the tag bytes.
                for pushes, needed in ((5, 136), (9, 280)):
                    check(target, pushes, needed, 0, 'dynamic')
                    check(target, pushes, needed - 8, 70, 'dynamic')
                # Join lengths exclude the NUL. Check exact fit, a missing
                # terminator byte and cleanup of transient integer strings.
                check(target, 7, 64, 0, 'join')
                check(target, 8, 64, 70, 'join')
                check(target, 3, 72, 0, 'join')
        print(f'{count} native allocator checks passed across six CPU architectures')


if __name__ == '__main__':
    main()
