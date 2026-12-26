/* Generate tiny native programs that exercise the real emitted allocator at
   its heap boundary without allocating/touching gigabytes of physical RAM. */
#include "x64_internal.h"
#include "nir.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int main(int argc, char **argv) {
    if (argc != 5 && argc != 6) return 2;
    const char *target = argv[1], *out = argv[2];
    uint64_t size = strtoull(argv[3], NULL, 0);
    unsigned remaining = (unsigned)strtoul(argv[4], NULL, 0);
    if (remaining > 1024) return 2;
    if (!strcmp(target, "x86_64-linux")) {
        NCtx c = {0};
        buf_init(&c.text); buf_init(&c.rodata);
        nc_load_bss(&c, R11, 0);
        nc_load_bss(&c, RAX, X64_BSS_SIZE - remaining);
        e_mov_mem_r(&c.text, R11, 0, RAX);
        /* Simulate an active catch: OOM must not recursively allocate. */
        nc_load_bss(&c, R11, X64_BSS_EX_TOP);
        e_mov_r_imm64(&c.text, RAX, 1);
        e_mov_mem_r(&c.text, R11, 0, RAX);
        if (argc == 6) {
            /* A full four-element array whose data ends at the bump pointer.
               Pushing a fifth element takes the in-place growth fast path. */
            nc_load_bss(&c, RDI, 0x10000);
            e_mov_r_imm64(&c.text, RAX, 4);
            e_mov_mem_r(&c.text, RDI, ARR_COUNT, RAX);
            e_mov_mem_r(&c.text, RDI, ARR_CAP, RAX);
            e_mov_r_imm64(&c.text, RAX, AK_INT);
            e_mov_mem_r(&c.text, RDI, ARR_KIND, RAX);
            nc_load_bss(&c, RAX, X64_BSS_SIZE - remaining - 32);
            e_mov_mem_r(&c.text, RDI, ARR_DATA, RAX);
            e_mov_r_imm64(&c.text, RSI, 42);
            e_mov_r_imm64(&c.text, RDX, VK_INT);
            nc_call_rt(&c, RT_ARR_PUSH);
        } else {
            e_mov_r_imm64(&c.text, RDI, size);
            nc_call_rt(&c, RT_ALLOC);
        }
        e_mov_r_imm64(&c.text, RAX, 60);
        e_mov_r_imm64(&c.text, RDI, 0);
        e_syscall(&c.text);
        nc_emit_runtime(&c);
        size_t ro = c.text.len;
        buf_bytes(&c.text, c.rodata.data, c.rodata.len);
        nc_resolve(&c, ro);
        return c.failed ? 1 : elf64_write(out, &c.text, 0);
    }
    NirModule m;
    nir_module_init(&m);
    nir_emit_runtime(&m);
    m.entry_func = nir_add_func(&m, "allocator_probe", 0);
    NirFunc *f = &m.funcs[m.entry_func];
    nir_bss(f, V1, NIR_BSS_HEAP_PTR);
    nir_bss(f, V0, NIR_BSS_SIZE - remaining);
    nir_st64(f, V1, 0, V0);
    nir_imm(f, V0, (int64_t)size);
    nir_arg(f, 0, V0);
    nir_call(f, V0, m.rt_id[NRT_ALLOC], 1);
    nir_imm(f, V0, 0);
    nir_ret(f, V0);
    nir_optimize(&m);
    char err[256] = {0};
    int rc;
    if (!strcmp(target, "aarch64-linux")) rc = nir_emit_aarch64(&m, out, err, sizeof(err));
    else if (!strcmp(target, "arm32-linux")) rc = nir_emit_arm32(&m, out, err, sizeof(err));
    else if (!strcmp(target, "riscv64-linux")) rc = nir_emit_riscv64(&m, out, err, sizeof(err));
    else if (!strcmp(target, "riscv32-linux")) rc = nir_emit_riscv32(&m, out, err, sizeof(err));
    else if (!strcmp(target, "x86-linux")) rc = nir_emit_x86(&m, out, err, sizeof(err));
    else rc = 2;
    if (rc) fprintf(stderr, "%s\n", err);
    nir_module_free(&m);
    return rc;
}
