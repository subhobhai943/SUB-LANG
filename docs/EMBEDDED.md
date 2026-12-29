# WebAssembly and native objects

Build the compiler once with `make CC=clang USE_RUST=0`. All targets here
share the SUB native IR and a four-function host interface.

- WebAssembly is encoded directly in `subc`. There is no Clang, LLVM, WASI
  or linker dependency when compiling a SUB program to Wasm.
- Native objects use the LLVM shared library in the compiler process.
  Use LLVM 17 or later with the requested CPU backend. Testing used LLVM 19.
  Set `SUB_LLVM` to the absolute library path if auto-discovery fails.
  No LLVM headers are needed. Link each object into a host for its target.
- Use `--native` to prohibit any external compiler invocation. Without
  this flag, iOS alone retains a compatibility path through `SUB_CLANG`
  or `clang` when no LLVM library is found and `SUB_LLVM` is unset.
  `--via-c` is only for host builds and cannot accompany `--target`.

## WebAssembly

Run from the repository root.

```sh
./subc examples/embedded_router.sb --target wasm32 -o router.wasm
cp tools/embedded/sub.mjs .
```

Serve the two files together. This example works in a browser ES module.

```js
import { loadSub } from './sub.mjs';
const response = await fetch('./router.wasm');
if (!response.ok) throw new Error(response.statusText);
const run = await loadSub(await response.arrayBuffer());
console.log(run('calculate total')); // { status: 0, output: "calculator\n" }
console.log(run('find document'));   // { status: 0, output: "search\n" }
```

In Node, replace the fetch with `readFileSync('./router.wasm')` from
`node:fs` and pass its return value to `loadSub`. The module exports memory
and four functions and has no imports. It uses WebAssembly bulk memory.
It does not need WASI. Instantiate a separate module per concurrent caller.
For workloads that might take a long time, run the module in a worker
that the host can terminate.

## iOS 15 and later

Build the static framework on macOS with Xcode or on Linux with shared LLVM,
`llvm-ar` and `llvm-lipo`. If LLVM is unavailable, the iOS compatibility
path can use Clang. The output directory must be new.

```sh
python3 tools/embedded/ios.py examples/embedded_router.sb
```

Add `SubProgram.xcframework` to your app target's linked libraries and
choose **Do Not Embed**. Add `tools/embedded/SubRunner.swift` to the
target. The wrapper serializes access to the program's memory.

```swift
let result = SubRunner.run("find document")
print(result.status, result.output)
```

For individual Mach-O objects, use `./subc source.sb --target arm64-ios -o program.o`.
The device aliases are `ios` and `aarch64-ios`. Simulator targets are
`arm64-ios-simulator` (alias `ios-simulator`) and `x86_64-ios-simulator`.
The positional command `subc source.sb ios` continues to generate Swift.
Link one compiled SUB program per app because each exports the same names.
Build and sign the host app in Xcode.

## Object targets

The macOS and Windows targets in this table produce direct executables by
default. Specify `-o name.o` or `-o name.obj` to request a relocatable object
through shared LLVM. The direct executable path needs no LLVM installation.

| Format | Targets |
|---|---|
| Mach-O | `arm64-macos`, `x86_64-macos` and the iOS targets above |
| COFF | `arm64-windows` (alias `aarch64-windows`), `x86-windows` |
| BSD ELF | `x86_64-` and `aarch64-` followed by `freebsd`, `netbsd` or `openbsd`, plus `x86_64-dragonfly` |
| Linux ELF | Append `-linux-object` to `mips`, `mipsel`, `mips64`, `mips64el`, `powerpc`, `powerpc64`, `powerpc64le`, `sparc64`, `s390x`, `loongarch64`, `aarch64` or `x86_64` |

Use `tools/embedded/console.c` on a matching host. The host reads a single
UTF-8 request through EOF. It returns 74 for an I/O failure. For example,
on Apple Silicon with command-line tools and shared LLVM installed, run

```sh
./subc examples/embedded_router.sb --native --target arm64-macos -o router.o
clang tools/embedded/console.c router.o -lm -o router
printf 'find document' | ./router
```

The host link can require system libraries, compiler runtime functions or a
target SDK. The object files alone cannot be launched. In particular,
generating the right object header does not verify a target's complete ABI.

For 32-bit x86 or ARM64 Windows, the console packaging helper uses `llc`,
`llvm-dlltool` and `lld-link` on PATH. It links against kernel32 with no
Windows SDK. Input comes from redirected stdin and ends at EOF. The helper
only handles programs without external service or FFI symbols.

```sh
python3 tools/embedded/windows.py examples/embedded_router.sb --target arm64-windows -o router.exe
```

## Cross-linking a Linux executable

The optional `tools/embedded/linux.zig` console host uses Linux system calls.
Zig 0.14.1 supplies the startup code, compiler runtime and linker. It takes
a compiled SUB object as input. Keep the object basename distinct from the
executable basename because Zig also writes its own intermediate object.

```sh
./subc examples/embedded_router.sb --native --target mips-linux-object -o program.o
zig build-exe tools/embedded/linux.zig program.o -O ReleaseSmall -target mips-linux-musl -femit-bin=router
printf 'calculate total' | qemu-mips ./router
```

Router tests under QEMU user mode covered `mips`, `mipsel`, `mips64`,
`mips64el`, `powerpc`, `powerpc64`, `powerpc64le`, `aarch64`, `s390x`,
`loongarch64` and `sparc64`. Use the matching CPU in both target names.
Big-endian PowerPC64 uses ELFv2 for the musl host. LoongArch64 uses the
double-precision floating-point ABI. Link service programs on a host with
the matching runtime libraries instead of using the freestanding host.

## Optional host services

Native objects can call the SUB TLS and database libraries. Build the
runtime objects for the same architecture as the program. On x86-64 Linux
with the repository built, use

```sh
./subc examples/object_services.sb --target x86_64-linux-object --native -o services.o
clang -Isrc/native -Isrc/include tools/embedded/console.c tools/embedded/services.c \
  services.o src/core/sub_tls.o src/core/sub_db.o -lm -ldl -o services
./services </dev/null
```

- TLS supports availability, version, last error, listen, port, accept,
  connect, read, write and close. Certificate verification defaults to on.
  The host needs compatible OpenSSL libraries.
- Database calls support availability and version for SQLite, the last
  error, driver, open, SQLite open, PostgreSQL connect, transactions, close,
  and two-argument `db_exec` and `db_query`. SQLite requires the shared
  library. Parameter arrays and arbitrary dynamic result typing are still
  incomplete. Use fixed SQL in these calls. Never interpolate user input.
  A failed query or result allocation returns status 70 from the module.
- Close connections before returning. The native libraries own the
  handles and do not reset them between calls.
- Link-time FFI accepts declarations such as `ffi { fn mix(a: int, b: float): float }`.
  Link the implementation with the host. Integers use signed 64-bit values
  and floats use doubles. String parameters borrow a read-only NUL-terminated
  buffer until the call returns. Return a numeric scalar. Library paths,
  raw pointer declarations, runtime lookup and string returns are unsupported.
  The host is responsible for matching the declared ABI.

## Input, output and limits

The C interface is in `tools/embedded/include/SubProgram.h`. Copy up to
65,536 UTF-8 bytes without NUL into the buffer returned by `sub_input()`.
Call `sub_run(length)`. The program receives one string in `args()[0]`,
or an empty argument list for zero length. Read `sub_output_len()` bytes
from `sub_output()` before the next call. Output combines stdout and stderr.
Each invocation resets globals, output and the previously used arena.

The return value is zero on success, the requested exit code on `exit`,
64 for invalid input, or 70 on a runtime limit or memory access error.
Output is bounded at 65,536 bytes. The runtime reserves a 64 MiB arena,
allows 128 active function frames including runtime calls, and limits
each frame to 1,024 local slots. These limits do not bound execution time.

Programs can use arithmetic, strings, functions, loops, arrays and CPU vector
scoring. Both dot-product names use the CPU. General filesystem, shell and
process calls are unavailable. Native networking requires explicitly linked
host services. Wasm has no host imports. Native objects run in the host
process, so use only trusted code and linked libraries. These checks do not
establish language-wide memory safety.

Run `node tests/embedded.mjs` to compare WebAssembly to the interpreter.
Run `python3 tests/test_objects.py` with shared LLVM and a full build
to check object formats. On x86-64 Linux it also exercises the host
bindings with a local TLS server, in-memory SQLite database and linked
foreign function. The manually triggered embedded workflow checks the
Swift wrapper and framework link on macOS.
