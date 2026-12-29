/* ========================================
   SUB Language - Native Backend Entry Point
   Supports direct machine-code generation (zero GCC/MinGW/MSVC/NDK/ld) for:
     Linux ELF:   x86_64-linux, aarch64-linux, arm32-linux, riscv64-linux,
                  riscv32-linux, x86-linux
     Windows PE:  x86_64-windows, arm64-windows, x86-windows
     macOS Mach-O: arm64-macos, x86_64-macos
     Android ELF: aarch64-android (arm64-v8a), arm32-android (armeabi-v7a),
                  x86_64-android, x86-android, riscv64-android
   ======================================== */

#ifndef SUB_NATIVE_H
#define SUB_NATIVE_H

#include "sub_compiler.h"
#include <stddef.h>

/* Compile `program` straight to an executable at `out_path`, with no
   assembler, linker, or C compiler involved. Returns 0 on success; on failure
   returns non-zero and writes the reason into `err`. */
int native_compile(ASTNode *program, const char *out_path,
                   char *err, size_t err_size);
int native_compile_target(ASTNode *program, const char *out_path,
                          char *err, size_t err_size, const char *target);

/* Returns the default native target string for the current host CPU, or NULL. */
const char *native_host_target(void);

#endif /* SUB_NATIVE_H */
