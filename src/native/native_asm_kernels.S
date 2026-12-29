/* =========================================================================
   SUB Language - Multi-Architecture Assembly Kernel Dispatch Unit
   -------------------------------------------------------------------------
   Compiled directly by the target assembler (via `$(CC) -c`) into
   `src/native/native_asm_kernels.o`. Selects the hand-written `.S` file
   matching the target host CPU ISA automatically so native and cross
   builds require zero architecture-specific Makefile overrides.
   ========================================================================= */

#include "native_asm_target.h"

#ifdef SUB_ASM_SOURCE
#  include SUB_ASM_SOURCE
#else
/* native_asm.c provides the portable kernels. */
#  if defined(__ELF__) && defined(__linux__)
.section .note.GNU-stack,"",%progbits
#  endif
#endif
