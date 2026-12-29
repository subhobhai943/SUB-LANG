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
        count = 0
        for target in ('x86_64-linux', 'aarch64-linux', 'arm32-linux',
                       'riscv64-linux', 'riscv32-linux', 'x86-linux'):
            # (request, remaining capacity, expected status). Requests do not
            # touch the allocated bytes, so even the boundary tests stay small.
            for request, remaining, status in (
                (0, 32, 0), (1, 32, 0), (16, 32, 0), (32, 32, 0),
                (33, 32, 70), (1, 0, 70), (2**64 - 1, 32, 70),
                (2**64 - 7, 32, 70), (2**63, 32, 70), (2**32, 32, 70),
            ):
                binary = str(Path(td) / 'program')
                subprocess.run([probe, target, binary, str(request), str(remaining)],
                               check=True, capture_output=True, timeout=15)
                rc, out, err = emu.execute_binary(binary, target)
                assert rc == status, (target, request, remaining, rc, err)
                assert out == b'', (target, out)
                assert err == (b'RuntimeError: out of memory\n' if status else b''), (target, err)
                count += 1
        for remaining, status in ((32, 0), (16, 70)):
            binary = str(Path(td) / 'array_growth')
            subprocess.run([probe, 'x86_64-linux', binary, '0', str(remaining), 'array'],
                           check=True, capture_output=True, timeout=15)
            rc, out, err = emu.execute_binary(binary, 'x86_64-linux')
            assert rc == status, ('array growth', remaining, rc, err)
            assert out == b''
            assert err == (b'RuntimeError: out of memory\n' if status else b'')
            count += 1
        print(f'{count} native allocator checks passed across six CPU architectures')


if __name__ == '__main__':
    main()
