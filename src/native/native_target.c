/* ========================================
   SUB Language - Multi-Architecture & Cross-OS Native Target Dispatcher
   Routes native compilation to ELF, Windows PE, and macOS Mach-O
   machine-code backends with zero GCC/MinGW/MSVC/NDK dependency.
   ======================================== */

#include "native.h"
#include "desktop.h"
#include <stdio.h>
#include <string.h>

int x64_native_compile(ASTNode *program, const char *out_path, char *err, size_t err_size);
int x64_native_compile_windows(ASTNode *program, const char *out_path, char *err, size_t err_size);
int x64_native_compile_android(ASTNode *program, const char *out_path, char *err, size_t err_size);

const char *native_host_target(void) {
#if defined(_WIN32)
#  if defined(__x86_64__) || defined(_M_X64)
    return "x86_64-windows";
#  elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64-windows";
#  elif defined(__i386__) || defined(_M_IX86)
    return "x86-windows";
#  else
    return NULL;
#  endif
#elif defined(__APPLE__) && defined(__aarch64__)
    return "arm64-macos";
#elif defined(__APPLE__) && defined(__x86_64__)
    return "x86_64-macos";
#elif defined(__ANDROID__)
#  if defined(__aarch64__)
    return "aarch64-android";
#  elif defined(__arm__)
    return "arm32-android";
#  elif defined(__x86_64__)
    return "x86_64-android";
#  elif defined(__i386__)
    return "x86-android";
#  elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64-android";
#  else
    return NULL;
#  endif
#elif defined(__linux__)
#  if defined(__x86_64__) || defined(_M_X64)
    return "x86_64-linux";
#  elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64-linux";
#  elif defined(__arm__) || defined(_M_ARM)
    return "arm32-linux";
#  elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64-linux";
#  elif defined(__riscv) && (__riscv_xlen == 32)
    return "riscv32-linux";
#  elif defined(__i386__) || defined(_M_IX86)
    return "x86-linux";
#  else
    return NULL;
#  endif
#else
    /* Cross-compilation via --target <arch>-<os> works on every host OS;
       there is no direct host emitter here. */
    return NULL;
#endif
}

int native_compile_target(ASTNode *p, const char *out, char *err, size_t n, const char *tname) {
    const char *t = (tname && *tname) ? tname : native_host_target();
    if (!t) {
        if (err && n)
            snprintf(err, n,
                     "native backend is not available for this host "
                     "(use --target <arch>-linux|<arch>-windows|<arch>-macos|<arch>-android to cross-compile, or --via-c for host builds)");
        return 1;
    }

    /* Default desktop targets follow the host CPU on the matching OS. */
    if (!strcmp(t, "macos") || !strcmp(t, "windows")) {
        const char *host = native_host_target();
        if (host && strstr(host, t)) t = host;
        else t = !strcmp(t, "macos") ? "arm64-macos" : "x86_64-windows";
    }
    if (!strcmp(t, "arm64-macos") || !strcmp(t, "aarch64-macos"))
        return a64_desktop_compile(p, out, err, n, DESK_MACOS);
    if (!strcmp(t, "x86_64-macos"))
        return x64_macos_compile(p, out, err, n);
    if (!strcmp(t, "arm64-windows") || !strcmp(t, "aarch64-windows"))
        return a64_desktop_compile(p, out, err, n, DESK_WINDOWS);
    if (!strcmp(t, "x86-windows"))
        return x86_windows_compile(p, out, err, n);
    if (!strcmp(t, "x86_64-windows") || !strcmp(t, "amd64-windows") ||
        !strcmp(t, "x64-windows")    || !strcmp(t, "win64") ||
        !strcmp(t, "windows")        || !strcmp(t, "x86_64-win64"))
        return x64_native_compile_windows(p, out, err, n);

    /* Android static ELF (16 KB aligned, non-executable PT_GNU_STACK) */
    if (!strcmp(t, "aarch64-android") || !strcmp(t, "arm64-android") ||
        !strcmp(t, "arm64-v8a")       || !strcmp(t, "android-arm64") ||
        !strcmp(t, "android"))
        return a64_native_compile_android(p, out, err, n);

    if (!strcmp(t, "arm32-android") || !strcmp(t, "arm-android") ||
        !strcmp(t, "armv7-android") || !strcmp(t, "armeabi-v7a") ||
        !strcmp(t, "android-arm32"))
        return arm32_native_compile_android(p, out, err, n);

    if (!strcmp(t, "x86_64-android") || !strcmp(t, "amd64-android") ||
        !strcmp(t, "x64-android")    || !strcmp(t, "android-x86_64"))
        return x64_native_compile_android(p, out, err, n);

    if (!strcmp(t, "x86-android") || !strcmp(t, "i386-android") ||
        !strcmp(t, "android-x86"))
        return x86_native_compile_android(p, out, err, n);

    if (!strcmp(t, "riscv64-android") || !strcmp(t, "rv64-android") ||
        !strcmp(t, "android-riscv64"))
        return rv64_native_compile_android(p, out, err, n);

    /* Linux static ELF */
    if (!strcmp(t, "x86_64-linux") || !strcmp(t, "amd64-linux") || !strcmp(t, "x64-linux"))
        return x64_native_compile(p, out, err, n);

    if (!strcmp(t, "aarch64-linux") || !strcmp(t, "arm64-linux"))
        return a64_native_compile(p, out, err, n);

    if (!strcmp(t, "arm32-linux") || !strcmp(t, "arm-linux") ||
        !strcmp(t, "armv7-linux") || !strcmp(t, "armv7l-linux"))
        return arm32_native_compile(p, out, err, n);

    if (!strcmp(t, "riscv64-linux") || !strcmp(t, "riscv-linux") || !strcmp(t, "rv64-linux"))
        return rv64_native_compile(p, out, err, n);

    if (!strcmp(t, "riscv32-linux") || !strcmp(t, "rv32-linux"))
        return rv32_native_compile(p, out, err, n);

    if (!strcmp(t, "x86-linux") || !strcmp(t, "i386-linux") ||
        !strcmp(t, "x86_32-linux") || !strcmp(t, "ia32-linux"))
        return x86_native_compile(p, out, err, n);

    if (err && n)
        snprintf(err, n,
                 "unknown native target '%s' (supported: x86_64-linux, aarch64-linux, "
                 "arm32-linux, riscv64-linux, riscv32-linux, x86-linux, "
                 "{x86,x86_64,arm64}-windows, {x86_64,arm64}-macos, aarch64-android, arm32-android, x86_64-android, x86-android, riscv64-android)", t);
    return 1;
}

int native_compile(ASTNode *p, const char *out, char *err, size_t n) {
    return native_compile_target(p, out, err, n, NULL);
}
