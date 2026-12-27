"""Build ARM64 or x86 console PE files using LLVM tools, without a Windows SDK."""
from argparse import ArgumentParser
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory


def build(source, target, output, compiler):
    arm = target == "arm64-windows"
    triple = ("aarch64" if arm else "i686") + "-pc-windows-msvc"
    imports = {"GetStdHandle": 4, "ExitProcess": 4, "ReadFile": 20,
               "WriteFile": 20, "GetLastError": 0}
    with TemporaryDirectory() as folder:
        root = Path(folder)
        obj, host = root / "program.obj", root / "host.obj"
        defs, lib = root / "kernel32.def", root / "kernel32.lib"
        run([compiler, source, "--target", target, "-o", obj], check=True)
        ir = Path(__file__).with_suffix(".ll").read_text()
        if arm:
            ir = ir.replace("x86_stdcallcc ", "")
        run(["llc", "-mtriple=" + triple, "-filetype=obj", "-o", host, "-"],
            input=ir.replace("SIZE_T", "i64" if arm else "i32"), text=True, check=True)
        defs.write_text("LIBRARY kernel32.dll\nEXPORTS\n" + "".join(
            f"{name}\n" if arm else f"{name}@{size}\n" for name, size in imports.items()))
        run(["llvm-dlltool", "-k", "-m", "arm64" if arm else "i386",
             "-d", defs, "-l", lib], check=True)
        run(["lld-link", "/entry:start", "/subsystem:console", "/nodefaultlib",
             "/out:" + str(output), obj, host, lib], check=True)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("source")
    parser.add_argument("--target", choices=("arm64-windows", "x86-windows"), required=True)
    parser.add_argument("-o", "--output", required=True)
    parser.add_argument("--compiler", default="./subc")
    build(**vars(parser.parse_args()))
