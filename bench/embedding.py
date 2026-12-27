"""Compare whole-process user CPU time on x86-64 Linux with GCC."""
from pathlib import Path
import resource
from statistics import median
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as temp:
    native = Path(temp) / "sub-score"
    reference = Path(temp) / "gcc-score"
    subprocess.run(["./subc", "bench/embedding_dot.sb", "--native", "-o", native],
                   cwd=root, check=True)
    subprocess.run(["gcc", "-O3", "-march=x86-64", "bench/embedding_reference.c",
                    "-o", reference], cwd=root, check=True)
    order = [native, reference]
    samples = {exe: [] for exe in order}
    for trial in range(8):
        for exe in order:
            start = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime
            result = subprocess.check_output([exe])
            elapsed = resource.getrusage(resource.RUSAGE_CHILDREN).ru_utime - start
            if float(result) != 38400000:
                raise ValueError(f"Unexpected checksum for {exe}: {result}")
            if trial:
                samples[exe].append(elapsed * 1000)
        order.reverse()
    for exe, times in samples.items():
        print(f"{exe.name} median {median(times):.2f} ms user CPU, samples {times}")
