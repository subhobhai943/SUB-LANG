"""Verify bounded scratch storage independently of program output."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile

import test_native_all_arches as emu


def workload(calls):
    """The same reference checks run on ELF, PE and desktop hosts."""
    fixture = Path(__file__).with_name('native_lifetime.sb').read_text()
    assert fixture.count('let iterations = 20') == 1
    program = fixture.replace('let iterations = 20', f'let iterations = {calls}')
    loops = Path(__file__).with_name('native_loop_lifetime.sb').read_text()
    assert loops.count('let rounds = 20') == 1
    program += '\n' + loops.replace('let rounds = 20', f'let rounds = {calls}')
    total = calls * (calls + 9) // 2
    # Three prefix characters plus one or more decimal digits per label.
    size = 4 * calls + sum(max(0, calls - 10**i) for i in range(1, len(str(calls))))
    # Each cell adds 12, and each row adds 7 plus len("row:" + str(r)).
    wide = 12 * calls + 12
    tall = 20 * calls + size
    # record_sum adds i+1, the length of "v"+str(i), and a nested field of 2.
    records = calls * (calls - 1) // 2 + calls + size
    classes = records - 2 * calls
    expected = (f'5\n{total}\n{total}\n{size}\n{wide}\n{tall}\n'
                f'43\n{records}\n5\n7\nok7\n{classes}\n{5 * calls}\n3\n'
                'saved:42\n[41, 7]\n[1, 2, 3, 4, 8]\n').encode()
    # scan counts odd positions. count_first adds four at even positions
    # before the terminal break. finder returns the final zero-based index.
    expected += (f'{(calls + 1) // 2}\n{4 * ((calls - 1) // 2)}\n'
                 f'{calls - 1}\n{6 * calls}\n0\n0\n0\n').encode()
    return program, expected


def array_workload(last=2**21):
    """Read through an alias across array growth and chunk boundaries."""
    program = f"""let nums = [0, 1, 2, 3]
let alias = nums
for i in range(4, {last + 1}) {{
    push(nums, i)
}}
println(len(alias))
println(nums[3])
println(alias[{last}])
"""
    return program, f'{last + 1}\n3\n{last}\n'.encode()


def chunk_workload():
    """Two live temporary chunks must be released for each call to wide."""
    lines = ['fn wide(seed) {', '    let s0 = str(seed)']
    # 2**25 bytes plus earlier strings outgrows the first 64 MiB chunk.
    # 2**26 plus the terminator needs its own larger reservation.
    for i in range(1, 27):
        lines.append(f'    let s{i} = s{i-1} + s{i-1}')
    lines += ['    return len(s26)', '}', 'let saved = [41, 7]',
              'println(wide(1))', 'println(wide(2))', 'println(saved)']
    return '\n'.join(lines) + '\n', b'67108864\n67108864\n[41, 7]\n'


def measure(directory, target, calls):
    source = directory / 'stress.sb'
    binary = str(directory / 'stress')
    program, expected = workload(calls)
    source.write_text(program)
    subprocess.run([emu.SUBC, str(source), '--target', target, '-o', binary],
                   env={'PATH': '/nonexistent'}, check=True, timeout=20,
                   stdout=subprocess.DEVNULL)
    if target == 'x86_64-linux':
        # Measure the child alone, excluding compilation and previous runs.
        import resource
        import signal
        output = directory / 'result'
        pid = os.fork()
        if pid == 0:
            try:
                signal.alarm(20)
                resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))
                with output.open('wb') as stream:
                    os.dup2(stream.fileno(), 1)
                os.execv(binary, [binary])
            finally:
                os._exit(127)
        _, status, usage = os.wait4(pid, 0)
        assert status == 0 and output.read_bytes() == expected, (target, status)
        return usage.ru_maxrss
    mem, entry = emu.load_and_validate_elf(binary, target)
    result = emu.run_loaded(binary, target, mem, entry)
    assert result == (0, expected, b''), (target, result)
    # NIR_BSS_BASE + NIR_BSS_HEAP_PTR in src/native/nir.h.
    cursor = mem.r64(0x00800000)
    assert cursor >= 0x00810000, (target, cursor)
    # A rewind at function return alone could hide growth inside a loop.
    # Also compare the highest arena page written by any iteration.
    high = max(page for page in mem.pages if 0x00810000 <= page < 0x04800000)
    return cursor, high


def main():
    if platform.system() != 'Linux' or platform.machine().lower() not in ('x86_64', 'amd64'):
        print('SKIP: native lifetime stress requires x86-64 Linux')
        return
    with tempfile.TemporaryDirectory() as tmp:
        for target in emu.ARCHES:
            host = target == 'x86_64-linux'
            start = measure(Path(tmp), target, 1)
            end = measure(Path(tmp), target, 1_000_000 if host else 64)
            if host:
                # Allow normal process noise. Unbounded growth adds >100 MiB.
                assert end <= start + 8192, (target, start, end)
                print(f'{target}: peak RSS {start} -> {end} KiB')
            else:
                assert start == end, (target, start, end)
                print(f'{target}: stable heap cursor {end[0]:#x}, highest page {end[1]:#x}')


if __name__ == '__main__':
    main()
