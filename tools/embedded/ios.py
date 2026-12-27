"""Build a static SubProgram.xcframework for iOS and both simulator CPUs."""
import argparse
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def run(*args):
    subprocess.run(args, check=True)


def build(source, output, compiler):
    if output.exists():
        raise SystemExit(f"Output already exists: {output}")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as directory:
        tmp = Path(directory)
        libraries = []
        for target in ("arm64-ios", "arm64-ios-simulator", "x86_64-ios-simulator"):
            obj = tmp / (target + ".o")
            lib = tmp / (target + ".a")
            run(compiler, source, "--target", target, "-o", obj)
            if sys.platform == "darwin":
                run("xcrun", "libtool", "-static", "-o", lib, obj)
            else:
                run("llvm-ar", "--format=darwin", "rcs", lib, obj)
            libraries.append(lib)

        device, arm, intel = libraries
        sim = tmp / "simulator.a"
        bundle = tmp / "SubProgram.xcframework"
        if sys.platform == "darwin":
            run("xcrun", "lipo", "-create", arm, intel, "-output", sim)
            # Use identical library names so Swift sees one module on both platforms.
            args = []
            for library in (device, sim):
                dest = tmp / library.stem / "libSubProgram.a"
                dest.parent.mkdir()
                library.rename(dest)
                args += ["-library", dest, "-headers", HERE / "include"]
            run("xcodebuild", "-create-xcframework", *args, "-output", bundle)
        else:
            run("llvm-lipo", "-create", arm, intel, "-output", sim)
            slices = []
            for library, cpus in [(device, ["arm64"]), (sim, ["arm64", "x86_64"])]:
                name = "ios-" + "_".join(cpus)
                info = {"SupportedPlatform": "ios", "SupportedArchitectures": cpus,
                        "LibraryPath": "libSubProgram.a", "HeadersPath": "Headers"}
                if library == sim:
                    name += "-simulator"
                    info["SupportedPlatformVariant"] = "simulator"
                info["LibraryIdentifier"] = name
                slices.append(info)
                shutil.copytree(HERE / "include", bundle / name / "Headers")
                library.rename(bundle / name / "libSubProgram.a")
            (bundle / "Info.plist").write_bytes(plistlib.dumps({
                "AvailableLibraries": slices, "CFBundlePackageType": "XFWK",
                "XCFrameworkFormatVersion": "1.0"}))
        bundle.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--subc", default=str(HERE.parents[1] / "subc"))
    parser.add_argument("-o", type=Path, default=Path("SubProgram.xcframework"))
    options = parser.parse_args()
    build(options.source.resolve(), options.o.resolve(), options.subc)
