# GC-free native execution: design direction

SUB's native language direction is deterministic memory management without a
tracing/cycle garbage collector, competitive native execution speed, and
compile-time memory safety across supported CPU/OS targets. These are goals,
not guarantees of the current implementation.

## Current implementation

| Execution path | Current allocation model | Remaining limitation |
| --- | --- | --- |
| Direct x86-64 Linux/Android | Fixed bump arena (2 GiB heap) | Reclamation requires a proven local lifetime |
| Direct NIR Linux/Android targets | Fixed bump arena (64 MiB BSS including metadata) | Reclamation requires a proven local lifetime |
| Direct x86-64 Windows | VirtualAlloc-backed bump chunks | Only chunks created inside a proven scope are released |
| Interpreter/VM | Reference counting plus cycle collection | Must migrate to the new ownership model before removing the collector |
| C/transpiled execution | Backend-specific runtimes | Must be reviewed separately; direct-native guarantees do not imply parity |

The native compiler emits executable machine code directly. That does not by
itself establish assembly-level performance or memory safety. Bump allocation
avoids collector pauses but can exhaust memory in long-running programs even
when their live data set is small. Simply disabling collection in the current
interpreter would retain unreachable cyclic graphs.

Direct targets currently include Linux on x86-64, AArch64, ARM32, RISC-V 64/32,
and x86-32, Windows x86-64, and Android on x86-64, AArch64, ARM32, and x86-32.
Experimental console targets on macOS (ARM64 and x86-64) and Windows
(ARM64 and x86-32) use a 64 MiB zero-filled region for metadata and bump
allocation. BSD host compilation currently uses the C fallback. Every additional
CPU/OS pair needs its ABI, executable format, syscall/platform runtime and
execution tests; “all architectures and OSes” is a portability direction,
not a present support claim.

## Implemented safety step

- x86-64 Linux/Android allocations reject oversized requests before alignment,
  check the reserved arena end before advancing the heap pointer, and terminate
  with status 70 on exhaustion. The array in-place growth path checks the same
  boundary before publishing a larger capacity.
- Out-of-memory reporting on this path does not allocate or construct an
  exception: an active catch handler cannot cause recursive allocation failure.
- Shared NIR allocation rejects requests that would wrap during alignment and
  permits an allocation that exactly consumes the remaining arena.
- NIR and direct x86-64 arrays check capacity before computing byte sizes.
  When a single data buffer ends at the arena's current allocation pointer,
  a push that doubles capacity reserves only the extra slots if they fit.
  The array header stays at the same address. Direct x86-64 arrays with a
  separate element-kind buffer relocate both buffers when growing.
  For example, growing a NIR array from 4 to 8 to 16 slots uses 152 bytes including
  the header, down from 248 bytes. If another allocation intervenes, the
  runtime allocates and copies the buffer. The old buffer remains in the arena.
- `python3 tests/test_native_allocator.py` generates programs using the real
  runtime emitters and checks boundaries on six Linux CPU targets. Five run
  under the existing ISA emulators. This is allocator validation, not a proof
  of whole-program memory safety or physical-device coverage.

These guards do not yet check every size multiplication at its call site or
prove references valid.

## Windows x86-64 heap

Each region saves the current reservation base and its allocation cursor.
Allocations use 16-byte alignment and check the remaining space before
advancing the cursor. A new reservation holds a link to the preceding
reservation and its cursor and end. On scope exit the runtime releases
newer reservations in reverse order with
[`VirtualFree`](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualfree),
then clears and rewinds the remaining temporary storage. The initial block
and allocations that might still be referenced retain their original lifetimes.
A failed reservation or release exits with status 70.

For in-place growth the Windows runtime checks the end of the active
reservation. A larger array moves to a new reservation when necessary.
The test with 2,097,153 integers grows to a 32 MiB data buffer within
the first reservation. Growing to 4,194,305 integers needs a 64 MiB buffer,
so the runtime moves it and keeps aliases pointing to the same array header.

The PE test runner measures reservation counts and simulates failed allocations
and releases. The Windows x64 host suite also runs compiled programs that
stay inside one block and programs that cross multiple 64 MiB blocks.

## Byte strings

The direct native runtimes represent each single byte as a constant,
NUL-terminated string in a shared 512-byte table. A character from
`char_at`, string indexing, iteration or `split(text, "")` can outlive the
input without a heap allocation. Indexing still checks bounds and accepts
negative offsets from the end. String iteration checks the input length
once, and splitting on an empty separator scans the input in linear time.
These operations count bytes. A UTF-8 code point can span several bytes.

## Formatting arrays and objects

Printing a collection and joining an array used to copy the accumulated
prefix for each entry. The NIR runtime now writes each piece at the end
of the result. It checks the arena bound for every byte, including the
terminator. Only a temporary conversion may allocate above this cursor.
After copying it down, the formatter realigns the heap and clears any
released words. The input collection and earlier results remain live.

NIR arrays keep a common element type in their 24-byte header. The
64 MiB arena bounds the capacity, so a 32-bit capacity leaves room for
the type. When a second type is stored, the runtime creates a byte per
slot for the tags and keeps the table's offset relative to the arena.
This works with relocated arenas and preserves the eight-byte stride
used by numeric operations. Growing, slicing and removing entries keep
the tags with the values. Nested formatting and `str` read these tags
even when the caller has no information about the inner array.

The x86-64 runtime can span multiple heap blocks on Windows. It records
each formatted piece and its length, then copies the pieces into one
contiguous result. It checks the descriptor count and the combined byte
length before allocating. Both approaches avoid retaining old prefixes.

## Reusing temporary storage in functions and loops

The direct x86-64 and standalone NIR emitters share a
conservative escape analysis in `src/native/native_lifetime.h`. For an eligible
function they save the allocation cursor on entry, then restore it and clear
the released range on a numeric return, a bare `return` or a fallthrough.
A local numeric array and its local aliases share
one lifetime. This preserves reference semantics and needs no runtime GC.
The fixed arenas reuse their pages within the process.

The analysis accepts straight-line code, early returns and
`if`/`elif`/`else` branches. Each branch starts with the same bindings.
Paths that rejoin must preserve the type and owner of every incoming binding.
Branch-local names go out of scope at the join. The synchronous builtins
`print`, `show` and `println` can consume local objects and temporary formatting
strings. A program that redefines one of the recognized builtins opts out.

Functions and loops can read strings and numeric arrays from the caller
or an outer scope. Those references retain their original lifetime, even
when copied to a local variable or stored inside a temporary record.
Only scalar numbers may be updated across the boundary.

The compiler can check a loop independently at the top level or inside a
function that returns a reference or calls unknown code elsewhere.
An explicit return inside such a loop prevents independent reuse.
For example, a function can keep a result array alive, sum numbers from
temporary arrays inside a loop, then update and return its result array.

Eligible `for` loops save the arena position after evaluating the
`range` bounds, string or numeric array. Each iteration restores it at
the step, including on `continue`.
`while` and `do` loops save the position before the first test or body and
clear temporary storage at body entry and on exit. This also clears allocations
made by the condition. A `break` reaches the loop cleanup and an early
`return` reaches the enclosing function cleanup. Scalar-only loops need
no extra instructions.

An inner loop can read an outer array, including through
an alias, and the outer loop can still read the array and its strings after
the inner loop exits. Only numeric updates can carry new values across
iterations. The loop may create local numeric arrays, push through local
aliases, convert numbers with `str`, concatenate strings and read lengths.

The analysis records the fields of each object literal and each class instance
with literal defaults. Aliases refer to the same construction site. Reading a
known field by name or literal key preserves the field's original lifetime,
even through a nested object. A local field may receive a replacement number
or string of the same kind. Numeric array elements can be updated in place.

Growing an outer array could leave its buffer pointing into reclaimed space.
A push through any alias of that array prevents reclaiming the loop's storage.
The same rule applies to writes through an outer object, including an alias
stored in a field of a newly created object.

Returning an array, object or string, writing through a caller-owned reference or
using an unknown call prevents whole-function reclamation.
The analysis also declines shadowing, dynamic object keys, changes of field
type, more than 64 simultaneous local bindings, more than 64 allocating loops
in one plan or more than 128 tracked fields. These limits affect optimization
only. An exception that bypasses a return cannot trigger
early reuse. Its storage remains allocated.

Run `python3 tests/test_native_lifetime.py` on x86-64 Linux to compare peak
resident memory at one and a million calls and loop iterations. The test
compares allocation cursors and the highest heap page touched at one and
64 iterations in five ISA emulators. It also checks returned strings, arrays
and caller-owned buffers after repeated scratch allocations. Nested-loop
checks exercise both many rows with one cell and one row with many cells.

## Ownership implementation sequence

1. **Specify semantics before changing existing aliasing.** Define owned values,
   moves, explicit clones, shared immutable borrows and exclusive mutable borrows.
   Document which existing array/object assignments change behavior. Strong
   ownership cycles must be rejected or expressed with explicit non-owning
   handles whose validity is checked; they must not require cycle collection.
2. **Add a control-flow representation shared by backends.** Track initialized,
   moved and borrowed places, including projections into fields and indices.
   Merge states at branches and iterate to a fixed point through loops. Reject
   use-after-move, escaping local borrows, conflicting aliases and incomplete
   initialization before generating code.
3. **Lower deterministic destruction.** Emit drops on normal scope exits,
   returns, breaks, continues and exception paths. Track partially initialized
   values; transfer ownership on return; never reset an arena while a surviving
   value refers into it. Make FFI resources and foreign ownership explicit.
4. **Replace runtime collection after equivalent semantics exist.** Use stack
   allocation where possible and owned heap allocation where necessary. Keep
   arenas explicit and lifetime-bound. Do not hide reference counting, a leak,
   or an unbounded process-lifetime arena behind a “zero-cost ownership” claim.
5. **Enforce the same rules on every backend.** Ownership and lifetime validation
   must precede target lowering. Unsupported operations must fail compilation.
   FFI/raw memory belong behind a clearly specified unsafe boundary; safe code
   must not acquire unchecked pointers through ordinary builtins.
6. **Validate concurrent code before enabling it.** Ownership alone does not
   establish data-race freedom. Specify which values may cross thread boundaries
   and require synchronization for shared mutable access.

## Performance and release gates

Measure compiler throughput and generated-program performance separately.
Compare representative workloads with optimized C/Rust and targeted assembly
on the same hardware, settings and inputs; record execution time, peak RSS,
allocation count, code size and compile time. Remove bounds checks only when a
compiler analysis proves them redundant. Prefer static layout, inlining,
monomorphization and escape analysis where measurements support them.

A safe-native release needs negative ownership tests, deterministic drop tests,
allocator overflow/OOM tests, bounds tests, FFI lifetime tests and backend
conformance. Run both emulator checks and real OS/hardware checks. Only then
publish specific safety and performance claims for the tested target matrix.

## Vector scoring boundary

The direct x86-64 `vec_dot` emitter evaluates both operands before loading
their data pointers. It verifies non-null headers and storage, expected
numeric kinds and counts within capacity. Both inputs remain read-only
throughout the loop. The common prefix length bounds the four-element
loads and the scalar remainder. There are no calls or allocations in the
reduction, so code in the second argument cannot invalidate an already
borrowed data pointer by growing the first array.

The five other direct CPU targets check the header and storage pointers,
nonnegative counts and available capacity. Their array slots are untagged,
so these targets depend on compile-time element inference. The packed
x86-32 and AArch64 loads run only when four complete pairs remain. ARM32
and RISC-V use four scalar accumulators. Native `gpu_vec_dot` uses these
same CPU paths.

The interpreter keeps the evaluated arrays alive and checks numeric tags
as it reads pairs. The ordinary `vec_dot` reduction uses no
temporary input buffers. The interpreter's explicit `gpu_vec_dot` copies
its inputs into checked double buffers and then into OpenCL storage.
Each work item checks its index against the common length. At most 256
groups write one result each. A blocking read completes before host
reduction, and device buffers are released on both success and failure.
The OpenCL queue and kernel are reused under an atomic flag. If busy,
a caller uses the CPU instead of modifying another dispatch's arguments.

These checks rely on the runtime
providing valid array headers, allocation sizes and tags. They do not
prove alias or lifetime safety elsewhere, validate arbitrary FFI pointers
or support concurrent mutation. SUB still lacks a general borrow checker.
