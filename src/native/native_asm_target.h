/* Shared by C and preprocessed assembly. Select only instructions enabled
   for the compiler host, independent of SUB's output target. */
#ifndef SUB_NATIVE_ASM_TARGET_H
#define SUB_NATIVE_ASM_TARGET_H

#if !defined(SUB_DISABLE_ASM) && (defined(__GNUC__) || defined(__clang__))
#  if defined(__x86_64__) && !defined(__ILP32__) && defined(__SSE2__)
#    define SUB_ASM_SOURCE "asm/native_asm_x86_64.S"
#    define SUB_ASM_NAME "x86_64-sse2"
#  elif defined(__aarch64__) && defined(__ARM_NEON) && !defined(__ILP32__)
#    define SUB_ASM_SOURCE "asm/native_asm_aarch64.S"
#    define SUB_ASM_NAME "aarch64-neon"
#  elif defined(__riscv) && __riscv_xlen == 64 && !defined(__ILP32__) && \
        (defined(__riscv_mul) || defined(__riscv_m) || defined(__riscv_zmmul))
#    define SUB_ASM_SOURCE "asm/native_asm_riscv64.S"
#    define SUB_ASM_NAME "riscv64-asm"
#  elif defined(__arm__) && !defined(__thumb__) && __ARM_ARCH >= 7 && !defined(__ARMEB__)
#    define SUB_ASM_SOURCE "asm/native_asm_arm32.S"
#    define SUB_ASM_NAME "arm32-asm"
#  elif defined(__i386__)
#    define SUB_ASM_SOURCE "asm/native_asm_x86.S"
#    define SUB_ASM_NAME "x86-asm"
#  endif
#endif

#ifndef SUB_ASM_SOURCE
#  define SUB_ASM_NAME "portable-c"
#endif
#endif
