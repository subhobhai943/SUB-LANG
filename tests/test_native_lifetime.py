"""Verify bounded scratch storage independently of program output."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile

import test_native_all_arches as emu


def scaled_source(filename, counter, calls):
    fixture = Path(__file__).with_name(filename).read_text()
    declaration = f'let {counter} = 20'
    assert fixture.count(declaration) == 1
    return fixture.replace(declaration, f'let {counter} = {calls}')


def workloads(calls):
    """The same reference checks run on ELF, PE and desktop hosts."""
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
    loop_output = (f'{(calls + 1) // 2}\n{4 * ((calls - 1) // 2)}\n'
                   f'{calls - 1}\n{6 * calls}\n0\n0\n0\n'
                   f'{5 * calls + (calls + 1) // 2}\n7\n{2 * calls}\n'
                   f'mark:2\nvalue:2\nB\n{3 * calls}\n').encode()
    return {
        'functions': (scaled_source('native_lifetime.sb', 'iterations', calls), expected),
        'loops': (scaled_source('native_loop_lifetime.sb', 'rounds', calls), loop_output),
        'printing': (scaled_source('native_print_lifetime.sb', 'reports', calls),
                     b'first\n6\nid0\n0\nid-1 6\n\n'),
        'borrowed': (scaled_source('native_borrow_lifetime.sb', 'visits', calls),
                     f'9\n{22 * calls}\n[1, 2, 3, 4]\nok\n[2, 3, 4, 5, 6, 7, 8, 9, 10]\n'.encode()),
    }


def workload(calls):
    """Exercise all cases within a single Windows heap reservation."""
    sources, outputs = zip(*workloads(calls).values())
    return '\n'.join(sources), b''.join(outputs)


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


def object_workload(count=1800):
    """Repeated prefix copies would exceed the first 64 MiB reservation."""
    program = f"""let fields = {{}}
for item in range({count}) {{
    fields["field" + str(item)] = item
}}
println(fields)
"""
    output = ', '.join(f'field{i}: {i}' for i in range(count))
    return program, ('{' + output + '}\n').encode()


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


def measure(directory, target, program, expected):
    source = directory / 'stress.sb'
    binary = str(directory / 'stress')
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
            # Separate processes keep each ISA workload under the existing
            # instruction limit and reveal which region grew on failure.
            small = workloads(1)
            large = workloads(1_000_000 if host else 64)
            for name in small:
                start = measure(Path(tmp), target, *small[name])
                end = measure(Path(tmp), target, *large[name])
                if host:
                    # Allow normal process noise. Unbounded growth adds >100 MiB.
                    assert end <= start + 8192, (target, name, start, end)
                    print(f'{target} {name}: peak RSS {start} -> {end} KiB')
                else:
                    assert start == end, (target, name, start, end)
                    print(f'{target} {name}: stable heap cursor {end[0]:#x}, highest page {end[1]:#x}')


if __name__ == '__main__':
    main()
