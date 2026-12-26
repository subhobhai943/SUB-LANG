# Development review — 2026-12-26

This is an initial repository-wide architecture and test review, followed by
focused frontend fixes. It is not an exhaustive line-by-line audit or a claim
that every backend implements every language feature.

## Architecture and coverage

- `src/core`: shared lexer, parser, semantic analysis, module loading, tree-walk
  interpreter and bytecode VM; also platform/runtime integrations.
- `src/codegen`: shared type inference and target-specific transpilers.
- `src/native`: direct executable generation, NIR lowering/optimization,
  architecture backends and runtime code.
- `src/runtime`: dependency-free Rust acceleration with a portable C fallback.
- `stdlib` and `subpkg`: language libraries and the package manager.
- `.vscode-extension`, `web`, `tools`, `installer`, and `.github/workflows`:
  editor support, website, development commands, distribution and CI.

The shared frontend is a useful development priority because validation and
syntax fixes reach all three tools without duplicating changes per backend.

## Fixed in this pass

1. Semantic validation accepted `break`, `continue`, and `return` outside valid
   contexts. It now tracks loop/switch nesting, diagnoses invalid statements,
   and resets jump targets at function boundaries. Valid switch breaks and
   continues from a switch inside a loop remain accepted.
2. `for` parsing accepted `range()` with no bounds and silently discarded a
   third argument. It now requires the documented one or two arguments.
3. Converting a range call to its loop AST leaked the argument-pointer array.
   Argument ownership is now transferred while the original array is freed;
   allocation failure paths also release the nodes they own.
4. An assembly test appeared to cover positive/negative range steps, but only
   compared two implementations that both ignored the step. It now computes
   strides explicitly using supported loops and checks independent expected
   output before comparing the assembly result.

## Language development

Function declarations and calls now support newline-separated layout and an
optional trailing comma, including nested calls and empty lists. Commas remain
required between entries; semicolons and doubled commas remain errors. This
changes list layout, not expression continuation rules. The syntax and
control-flow rules are documented in `LANGUAGE_SPEC.md`.

`tests/test_frontend_validation.py` checks known results and rejected inputs;
`tests/conformance/29_multiline_calls.sb` checks backend agreement. The frontend
suite runs through `make test`, the conformance CI job, and sanitizer CI.

## Verification

- Normal build and warning-as-error syntax checks for both changed C files.
- Main regression suite: passed.
- Rust runtime: 22 tests passed.
- Website/editor: 16 tests passed.
- Existing diagnostics/syntax suite: 29 checks passed.
- New frontend validation: five test methods with valid/invalid subcases passed.
- Isolated C-fallback build with AddressSanitizer and UndefinedBehaviorSanitizer:
  the frontend suite passed (leak detection disabled, matching existing CI).
- Conformance across native, native-C, C, C++, Python, JavaScript, Ruby, Rust,
  Go and assembly: 274 passed, 16 unsupported-construct skips, zero failures.
- New multiline fixture on Java, Kotlin and TypeScript: three checks passed.
- Native toolchain-independent suite: all 29 fixtures passed with empty `PATH`.
- Six-architecture native suite: 114 checks passed.
- Specialized assembly/CSS/TypeScript/platform suite: 15 checks passed.
- Package-readiness suite: 16 checks passed.
- GPU checks and native package-readiness suite (including cross-architecture
  emulator execution): passed.

The interpreter is the conformance oracle, so agreement alone cannot establish
correctness. The new tests use independent expected output where appropriate.
Swift execution, platform installers, live external services, and a complete
Java/Kotlin conformance run were not verified in this pass.

## Next development priorities

1. Add more known-answer tests for language semantics alongside differential
   tests; the ignored-range-step case demonstrates why both are necessary.
2. If stepped ranges are added, specify zero-step errors, negative steps,
   bound evaluation order and overflow behavior first, then implement them
   across the interpreter, VM, native and transpiled backends together.
3. Reconcile older architecture and roadmap documentation with current code:
   for example, the roadmap's type-annotation section predates the implemented
   parameter/return annotations, and the native README describes only x86-64.
4. Continue roadmap features as separate, testable changes; methods/inheritance,
   generics, async and C-style `for` remain larger development projects.
