# Main Compiler Executables

This directory contains the main compiler driver programs.

## Files

- sub.c - `sub`, the transpiler (any target from `src/codegen/`)
- sub_native.c - `subc`, the native compiler (direct ELF, PE and WebAssembly output, LLVM object generation and optional host C builds)
- subi.c - `subi`, the interpreter (drives `src/core/interpreter.c` directly)
