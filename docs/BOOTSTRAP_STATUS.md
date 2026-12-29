# Bootstrap Status

## Mission

The experimental SUB compiler can rebuild itself on Linux x86-64. A normal
build of the seed tools requires a host C toolchain. After that, the three
bootstrap stages run with an empty `PATH` and emit ELF executables directly.

## Reproduce the build

Run `make bootstrap` from the repository root with Python 3 installed.
The harness writes the verified compilers to `target/bootstrap/`.

1. The permanent C seed compiles `selfhost/subc.sb` to `subc1` with `--native`.
2. `subc1` compiles the same sources to `subc2`.
3. A temporary directory containing only `subc2` and the SUB sources is used
   to build `subc3`. The harness checks the byte equality of stages 2 and 3
   and a ten-second limit on the three builds, excluding seed setup and tests.
4. Stages 2 and 3 compile the test programs. The harness compares their
   binaries to each other and to the same compiler running under `subi`.
   It checks output and exit status against programs built by the C seed.

Run `bash tools/bootstrap_gate.sh` for readiness checks. CI runs these checks and skips the three-stage build. The standalone
frontend checks use `python3 tests/bootstrap/run_frontend.py` with `tokens`,
`ast`, or `check`. The C reference program uses the seed frontend directly.
The corpus includes the compiler's own sources, conformance programs,
bootstrap probes, examples, the standard library, and subpkg sources when
that submodule is checked out.

## Gate checklist

- [x] G0: build + `run_tests.py` + `native_backend.py` + `conformance.py` all green
- [x] G1a: each D1-D7 defect has a regression test passing on `subi`, `subc --native`, `subc --via-c`
- [x] G1: `tests/bootstrap/probes/*.sb` give identical output under `subi` and `subc --native`, run with empty PATH
- [x] G2: lexer token dump identical to C for corpus
- [x] G3: parser AST dump identical on corpus
- [x] G4: semantic diagnostics match on the tested corpus and 16 invalid programs
- [ ] G5: byte-identical ELF for accepted conformance/examples programs (or documented exception)
- [x] G6: `make bootstrap` produces stage1->2->3, `cmp subc2 subc3` passes, bootstrap tests pass with subc2, build <10s (manual only)

## Current coverage

The backend suite covers 14 conformance programs and four focused programs,
plus rejection checks. It exercises recursive calls, loops, shadowing, signed
integer operations, strings, arrays, objects, and shared mutation. Gate G5
remains open. The frontend corpus is larger than the executable subset.

## History

- 2026-11-21: Bootstrap scaffolding created. Baseline verified on Linux x86-64: `make -j4` clean, `run_tests.py` PASS, `native_backend.py` 25/25 PASS, `conformance.py native native-c` 50/50 PASS. Starting P1 (D1-D7).
- 2026-11-28: G0, G1a, and G1 completed and verified on Linux x86-64 (`make EXTRA_CFLAGS=-Werror all` clean, `run_tests.py` PASS, `native_backend.py` 26/26 PASS, `conformance.py` 178/178 across native/native-c/c/cpp/python/javascript/rust with 4 expected object skips, `run_regressions.py` 11/11 PASS across subi/native/via-c, `run_probes.py` 4/4 PASS with empty PATH). Compiler is bootstrap-ready for G2+.

## Remaining work

- Expand executable parity to the rest of the conformance and example suites.
  Floating-point arithmetic, classes, and many library calls remain unsupported.
- Extend semantic diagnostics beyond the current corpus. The bootstrap frontend
  has a smaller set of type checks and import rules than the seed.
- The Linux backend retains heap allocations until exit. Its file operations
  target regular files. Use it for bootstrap experiments with trusted inputs.
