# Embedding SUB in a browser or iOS app

`subc` can compile a SUB program into a callable module. The embedded
targets reuse SUB's native intermediate representation and lower the
reachable functions to freestanding C. Clang compiles this code from
standard input. No generated C source or SUB interpreter ships in the app.

Build `subc` with `make subc`. Install Clang with support for the requested
architecture and, for WebAssembly, `wasm-ld`. On Ubuntu the packages are
`clang` and `lld`. Set `SUB_CLANG` to the compiler executable if needed.
The existing direct native targets retain their toolchain-free emitters.
Omit `--native` and `--via-c` for embedded targets.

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

Build the static framework on macOS with Xcode or on Linux with Clang,
`llvm-ar` and `llvm-lipo`. The output directory must be new.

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
scoring. Both dot-product names use the CPU. No GPU driver, filesystem,
network, shell or process services are linked. Reachable unsupported OS
calls fail compilation. The host environment is empty. The iOS module
runs inside the host process, so only compile trusted programs for iOS.
These targets do not establish language-wide memory safety.

Run `node tests/embedded.mjs` after building `subc` and `subi` to check
WebAssembly against the interpreter. The manually triggered embedded CI workflow also builds
an XCFramework and links the Swift wrapper for iPhone and simulator.
