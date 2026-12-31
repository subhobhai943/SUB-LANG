/* Generate tiny native programs that exercise the real emitted allocator at
   its heap boundary without allocating/touching gigabytes of physical RAM. */
#include "x64_internal.h"
#include "nir.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* A live array at the arena boundary. A second allocation forces relocation. */
static void probe_growth(NirModule *m, NirFunc *f, int gap, int mixed, int count) {
    int array = nir_new_local(f), fail = nir_new_label(f);
    nir_imm(f, V0, 4);
    nir_arg(f, 0, V0);
    nir_call(f, V0, m->rt_id[NRT_ARR_NEW], 1);
    nir_st_loc(f, array, V0);
    for (int i = 0; i < count; i++) {
        if (i == 4 && gap) {
            nir_imm(f, V0, 8);
            nir_arg(f, 0, V0);
            nir_call(f, V0, m->rt_id[NRT_ALLOC], 1);
            nir_imm(f, V1, 99);
            nir_st64(f, V0, 0, V1);
        }
        nir_ld_loc(f, V0, array);
        nir_imm(f, V1, 10 + i);
        nir_arg(f, 0, V0);
        nir_arg(f, 1, V1);
        nir_imm(f, V2, mixed && i % 2 ? NIR_TAG_BOOL : NIR_TAG_INT);
        nir_arg(f, 2, V2);
        nir_call(f, V0, m->rt_id[NRT_ARR_PUSH], 3);
    }
    /* Success cases exactly fill the arena. Check the original header,
       all elements and any intervening allocation. */
    nir_bss(f, V0, NIR_BSS_HEAP_PTR);
    nir_ld64(f, V1, V0, 0);
    nir_bss(f, V2, NIR_BSS_SIZE);
    nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    nir_ld_loc(f, V0, array);
    if (gap) {
        nir_ld64(f, V1, V0, NIR_ARR_HDR_SIZE + 32);
        nir_imm(f, V2, 99);
        nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    }
    nir_ld64(f, V1, V0, NIR_ARR_COUNT);
    nir_imm(f, V2, count);
    nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    nir_ld32u(f, V1, V0, NIR_ARR_TAG);
    if (mixed) {
        nir_bss(f, V2, 0);
        nir_bin(f, NIR_ADD, V1, V1, V2);
        for (int i = 0; i < count; i++) {
            nir_ld8u(f, V2, V1, i);
            nir_imm(f, V3, i % 2 ? NIR_TAG_BOOL : NIR_TAG_INT);
            nir_bin(f, NIR_NE, V4, V2, V3); nir_jnz(f, V4, fail);
        }
    } else {
        nir_imm(f, V2, NIR_TAG_INT);
        nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    }
    nir_ld32u(f, V1, V0, NIR_ARR_CAP);
    nir_imm(f, V2, count == 5 ? 8 : 16);
    nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    nir_ld64(f, V0, V0, NIR_ARR_DATA);
    for (int i = 0; i < count; i++) {
        nir_ld64(f, V1, V0, i * 8);
        nir_imm(f, V2, 10 + i);
        nir_bin(f, NIR_NE, V3, V1, V2); nir_jnz(f, V3, fail);
    }
    nir_imm(f, V0, 0);
    nir_ret(f, V0);
    nir_label(f, fail);
    nir_rodata(f, V0, nir_intern_str(m, "unexpected array state\n"));
    nir_arg(f, 0, V0);
    nir_call(f, V0, m->rt_id[NRT_DIE], 1);
}

/* A 56-byte array leaves eight bytes for the string and its terminator.
   The numeric case has one additional word for transient conversions. */
static void probe_join(NirModule *m, NirFunc *f, int length) {
    int array = nir_new_local(f), fail = nir_new_label(f);
    int numbers = length == 3;
    nir_imm(f, V0, 4);
    nir_arg(f, 0, V0);
    nir_call(f, V0, m->rt_id[NRT_ARR_NEW], 1);
    nir_st_loc(f, array, V0);
    for (int i = 0; i < 2; i++) {
        nir_ld_loc(f, V0, array);
        if (numbers) nir_imm(f, V1, i + 1);
        else nir_rodata(f, V1, nir_intern_str(m, i ? "def" : "abc"));
        nir_arg(f, 0, V0);
        nir_arg(f, 1, V1);
        nir_imm(f, V2, numbers ? NIR_TAG_INT : NIR_TAG_STRING);
        nir_arg(f, 2, V2);
        nir_call(f, V0, m->rt_id[NRT_ARR_PUSH], 3);
    }
    nir_ld_loc(f, V0, array);
    nir_rodata(f, V1, nir_intern_str(m, length == 8 ? "--" : "-"));
    nir_arg(f, 0, V0);
    nir_arg(f, 1, V1);
    nir_call(f, V0, m->rt_id[NRT_JOIN], 2);
    nir_rodata(f, V1, nir_intern_str(m, numbers ? "1-2" : "abc-def"));
    nir_arg(f, 0, V0);
    nir_arg(f, 1, V1);
    nir_call(f, V0, m->rt_id[NRT_STRCMP], 2);
    nir_jnz(f, V0, fail);
    nir_bss(f, V0, NIR_BSS_HEAP_PTR);
    nir_ld64(f, V1, V0, 0);
    nir_bss(f, V2, NIR_BSS_SIZE - (numbers ? 8 : 0));
    nir_bin(f, NIR_NE, V3, V1, V2);
    nir_jnz(f, V3, fail);
    if (numbers) {
        nir_ld64(f, V0, V1, 0);
        nir_jnz(f, V0, fail);
    }
    nir_imm(f, V0, 0);
    nir_ret(f, V0);
    nir_label(f, fail);
    nir_imm(f, V0, 1);
    nir_ret(f, V0);
}

/* Branch over an error exit when the preceding comparison matched. */
static void expect_equal(NCtx *c) {
    size_t ok = e_jcc(&c->text, CC_E);
    e_mov_r_imm64(&c->text, RAX, 60);
    e_mov_r_imm64(&c->text, RDI, 1);
    e_syscall(&c->text);
    e_patch_rel32(&c->text, ok, c->text.len);
}

static void probe_x64_growth(NCtx *c, int count, int gap, int dynamic) {
    Buf *b = &c->text;
    e_mov_r_imm64(b, RDI, 4);
    e_mov_r_imm64(b, RSI, dynamic ? AK_DYNAMIC : AK_INT);
    nc_call_rt(c, RT_ARR_NEW);
    e_mov_r_r(b, R12, RAX);
    for (int i = 0; i < count; i++) {
        if (i == 4 && gap) {
            e_mov_r_imm64(b, RDI, 8);
            nc_call_rt(c, RT_ALLOC);
            e_mov_r_r(b, R13, RAX);
            e_mov_r_imm64(b, RDX, 99);
            e_mov_mem_r(b, R13, 0, RDX);
        }
        e_mov_r_r(b, RDI, R12);
        e_mov_r_imm64(b, RSI, 10 + i);
        e_mov_r_imm64(b, RDX, dynamic && (i & 1) ? VK_FLOAT : VK_INT);
        nc_call_rt(c, RT_ARR_PUSH);
    }

    nc_load_bss(c, R11, 0);
    e_mov_r_mem(b, RAX, R11, 0);
    nc_load_bss(c, RDX, X64_BSS_SIZE);
    e_cmp_r_r(b, RAX, RDX);
    expect_equal(c);
    if (gap) {
        e_mov_r_mem(b, RAX, R13, 0);
        e_cmp_r_imm(b, RAX, 99);
        expect_equal(c);
    }
    e_mov_r_mem(b, RAX, R12, ARR_COUNT);
    e_cmp_r_imm(b, RAX, count);
    expect_equal(c);
    e_mov_r_mem(b, RAX, R12, ARR_CAP);
    e_cmp_r_imm(b, RAX, count == 5 ? 8 : 16);
    expect_equal(c);
    e_mov_r_mem(b, R10, R12, ARR_DATA);
    if (dynamic) e_mov_r_mem(b, R11, R12, ARR_KINDS);
    for (int i = 0; i < count; i++) {
        e_mov_r_mem(b, RAX, R10, i * 8);
        e_cmp_r_imm(b, RAX, 10 + i);
        expect_equal(c);
        if (dynamic) {
            e_movzx_r_mem8(b, RAX, R11, i);
            e_cmp_r_imm(b, RAX, (i & 1) ? VK_FLOAT : VK_INT);
            expect_equal(c);
        }
    }
}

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
        if (argc == 6 && !strcmp(argv[5], "capacity")) {
            e_mov_r_imm64(&c.text, RDI, size);
            e_mov_r_imm64(&c.text, RSI, AK_INT);
            nc_call_rt(&c, RT_ARR_NEW);
        } else if (argc == 6 && (!strcmp(argv[5], "format_array") ||
                                 !strcmp(argv[5], "format_object"))) {
            /* Both formatters must reject an oversized descriptor table
               before loading any fields or elements. */
            int object = !strcmp(argv[5], "format_object");
            nc_load_bss(&c, RDI, 0x10000);
            e_mov_r_imm64(&c.text, RAX, size);
            e_mov_mem_r(&c.text, RDI, object ? OBJ_COUNT : ARR_COUNT, RAX);
            nc_call_rt(&c, object ? RT_OBJ_STR : RT_ARR_STR);
        } else if (argc == 6 && !strcmp(argv[5], "doubling")) {
            /* Rejection must happen before accessing the data buffer. */
            nc_load_bss(&c, RDI, 0x10000);
            e_mov_r_imm64(&c.text, RAX, size);
            e_mov_mem_r(&c.text, RDI, ARR_COUNT, RAX);
            e_mov_mem_r(&c.text, RDI, ARR_CAP, RAX);
            nc_call_rt(&c, RT_ARR_PUSH);
        } else if (argc == 6) {
            if (size != 5 && size != 9) return 2;
            probe_x64_growth(&c, (int)size, !strcmp(argv[5], "gap"),
                              !strcmp(argv[5], "dynamic"));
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
    if (argc == 6 && !strcmp(argv[5], "join")) {
        if (size != 3 && size != 7 && size != 8) return 2;
        probe_join(&m, f, (int)size);
    } else if (argc == 6 && (!strcmp(argv[5], "array") || !strcmp(argv[5], "gap") ||
                             !strcmp(argv[5], "dynamic"))) {
        if (size != 5 && size != 9) return 2;
        probe_growth(&m, f, !strcmp(argv[5], "gap"), !strcmp(argv[5], "dynamic"), (int)size);
    } else {
        nir_imm(f, V0, (int64_t)size);
        nir_arg(f, 0, V0);
        nir_call(f, V0, m.rt_id[argc == 6 ? NRT_ARR_NEW : NRT_ALLOC], 1);
    }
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
