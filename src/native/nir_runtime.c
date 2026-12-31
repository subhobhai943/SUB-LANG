/* ========================================
   SUB Language - Freestanding NIR Runtime Library
   Emits the complete SUB standard runtime once in NIR so every CPU backend
   (AArch64, ARM32, RISC-V 64, RISC-V 32, x86-32) gets full runtime parity
   with zero libc and zero external toolchain.
   ======================================== */

#define _GNU_SOURCE
#include "nir.h"
#include "native_strings.h"
#include "windows_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ------------------------------------------------------------------------
   NirModule / NirFunc management + O(1) interned rodata string pool
   ------------------------------------------------------------------------ */

static uint32_t fnv1a_bytes(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

void nir_module_init(NirModule *m) {
    memset(m, 0, sizeof(*m));
    buf_init(&m->rodata);
    m->entry_func = -1;
}

void nir_module_free(NirModule *m) {
    for (int i = 0; i < m->nfuncs; i++) {
        free(m->funcs[i].name);
        free(m->funcs[i].code);
    }
    free(m->funcs);
    buf_free(&m->rodata);
    free(m->str_ht_off);
    free(m->str_ht_len);
    memset(m, 0, sizeof(*m));
}

int nir_add_func(NirModule *m, const char *name, int nparams) {
    if (m->nfuncs == m->cfuncs) {
        int nc = m->cfuncs ? m->cfuncs * 2 : 64;
        m->funcs = realloc(m->funcs, (size_t)nc * sizeof(NirFunc));
        m->cfuncs = nc;
    }
    int id = m->nfuncs++;
    NirFunc *f = &m->funcs[id];
    memset(f, 0, sizeof(*f));
    f->name = strdup(name ? name : "");
    f->nparams = nparams;
    f->nlocals = nparams;
    return id;
}

int nir_new_label(NirFunc *f) { return f->nlabels++; }
int nir_new_local(NirFunc *f) { return f->nlocals++; }

void nir_emit(NirFunc *f, NirInst ins) {
    if (f->len == f->cap) {
        size_t nc = f->cap ? f->cap * 2 : 64;
        f->code = realloc(f->code, nc * sizeof(NirInst));
        f->cap = nc;
    }
    f->code[f->len++] = ins;
}

static void str_ht_grow(NirModule *m) {
    int ncap = m->str_ht_cap ? m->str_ht_cap * 2 : 128;
    int *no = malloc((size_t)ncap * sizeof(int));
    int *nl = malloc((size_t)ncap * sizeof(int));
    for (int i = 0; i < ncap; i++) no[i] = -1;
    uint32_t mask = (uint32_t)(ncap - 1);
    for (int i = 0; i < m->str_ht_cap; i++) {
        if (m->str_ht_off[i] < 0) continue;
        int off = m->str_ht_off[i], len = m->str_ht_len[i];
        uint32_t h = fnv1a_bytes(m->rodata.data + off, (size_t)len) & mask;
        while (no[h] >= 0) h = (h + 1) & mask;
        no[h] = off; nl[h] = len;
    }
    free(m->str_ht_off); free(m->str_ht_len);
    m->str_ht_off = no; m->str_ht_len = nl; m->str_ht_cap = ncap;
}

int nir_intern_bytes(NirModule *m, const void *data, size_t len) {
    if (m->str_ht_cnt * 2 >= m->str_ht_cap) str_ht_grow(m);
    uint32_t mask = (uint32_t)(m->str_ht_cap - 1);
    uint32_t h = fnv1a_bytes((const uint8_t *)data, len) & mask;
    while (m->str_ht_off[h] >= 0) {
        if ((size_t)m->str_ht_len[h] == len &&
            memcmp(m->rodata.data + m->str_ht_off[h], data, len) == 0)
            return m->str_ht_off[h];
        h = (h + 1) & mask;
    }
    while (m->rodata.len & 7u) buf_u8(&m->rodata, 0);
    int off = (int)m->rodata.len;
    buf_bytes(&m->rodata, data, len);
    buf_u8(&m->rodata, 0);
    m->str_ht_off[h] = off;
    m->str_ht_len[h] = (int)len;
    m->str_ht_cnt++;
    return off;
}

int nir_intern_str(NirModule *m, const char *s) {
    if (!s) s = "";
    return nir_intern_bytes(m, s, strlen(s));
}

/* Helper to convert double literal to int64_t bit pattern */
static int64_t dbl_bits(double d) {
    int64_t b = 0;
    memcpy(&b, &d, 8);
    return b;
}

/* Helper: call runtime function with 0..4 args in V-regs */
static void rt_call1(NirFunc *f, NirModule *m, NirRtId id, uint8_t dst, uint8_t a0) {
    nir_arg(f, 0, a0);
    nir_call(f, dst, m->rt_id[id], 1);
}
static void rt_call2(NirFunc *f, NirModule *m, NirRtId id, uint8_t dst, uint8_t a0, uint8_t a1) {
    nir_arg(f, 0, a0); nir_arg(f, 1, a1);
    nir_call(f, dst, m->rt_id[id], 2);
}
static void rt_call3(NirFunc *f, NirModule *m, NirRtId id, uint8_t dst, uint8_t a0, uint8_t a1, uint8_t a2) {
    nir_arg(f, 0, a0); nir_arg(f, 1, a1); nir_arg(f, 2, a2);
    nir_call(f, dst, m->rt_id[id], 3);
}

/* ------------------------------------------------------------------------
   Runtime Routines
   ------------------------------------------------------------------------ */

/* NRT_ALLOC(size) -> ptr (8-byte aligned bump allocation from BSS heap) */
static void build_alloc(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_ALLOC]];
    int L_have = nir_new_label(f), L_ok = nir_new_label(f), L_oom = nir_new_label(f);
    nir_bss(f, V1, NIR_BSS_HEAP_PTR);
    nir_ld64(f, V0, V1, 0);
    nir_jnz(f, V0, L_have);
    nir_bss(f, V0, NIR_BSS_HEAP_OFF);
    nir_label(f, L_have);
    nir_ld_loc(f, V2, 0);               /* size */
    /* Reject negative/oversized requests before alignment can wrap. */
    nir_imm(f, V3, NIR_BSS_SIZE - NIR_BSS_HEAP_OFF);
    nir_bin(f, NIR_ULT, V5, V3, V2);
    nir_jnz(f, V5, L_oom);
    nir_imm(f, V3, 7);
    nir_bin(f, NIR_ADD, V2, V2, V3);
    nir_imm(f, V3, ~7LL);
    nir_bin(f, NIR_AND, V2, V2, V3);    /* aligned size */
    nir_bin(f, NIR_ADD, V3, V0, V2);    /* new_ptr */
    /* bounds check against NIR_BSS_SIZE */
    nir_bss(f, V4, (int)NIR_BSS_SIZE);
    nir_bin(f, NIR_ULT, V5, V4, V3);
    nir_jz(f, V5, L_ok); /* exactly consuming the remaining arena is valid */
    nir_label(f, L_oom);
    nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: out of memory\n"));
    rt_call1(f, m, NRT_DIE, V0, V0);
    nir_label(f, L_ok);
    nir_st64(f, V1, 0, V3);
    nir_ret(f, V0);
}

/* NRT_MEMCPY(dst, src, len) -> dst */
static void build_memcpy(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_MEMCPY]];
    int L_word = nir_new_label(f), L_byte = nir_new_label(f), L_end = nir_new_label(f);
    nir_ld_loc(f, V0, 0); /* dst */
    nir_ld_loc(f, V1, 1); /* src */
    nir_ld_loc(f, V2, 2); /* len */
    nir_imm(f, V3, 0);    /* i */
    /* Fast 8-byte word copy when both pointers are 8-byte aligned */
    nir_bin(f, NIR_OR, V4, V0, V1);
    nir_imm(f, V5, 7);
    nir_bin(f, NIR_AND, V4, V4, V5);
    nir_jnz(f, V4, L_byte);
    nir_imm(f, V7, 8);
    nir_bin(f, NIR_SUB, V6, V2, V7); /* len - 8 */
    nir_label(f, L_word);
    nir_bin(f, NIR_LE, V4, V3, V6);
    nir_jz(f, V4, L_byte);
    nir_bin(f, NIR_ADD, V5, V1, V3);
    nir_ld64(f, V4, V5, 0);
    nir_bin(f, NIR_ADD, V5, V0, V3);
    nir_st64(f, V5, 0, V4);
    nir_bin(f, NIR_ADD, V3, V3, V7);
    nir_jmp(f, L_word);
    /* Byte tail / unaligned fallback */
    nir_label(f, L_byte);
    nir_imm(f, V6, 1);
    int L_btop = nir_new_label(f);
    nir_label(f, L_btop);
    nir_bin(f, NIR_LT, V4, V3, V2);
    nir_jz(f, V4, L_end);
    nir_bin(f, NIR_ADD, V5, V1, V3);
    nir_ld8u(f, V4, V5, 0);
    nir_bin(f, NIR_ADD, V5, V0, V3);
    nir_st8(f, V5, 0, V4);
    nir_bin(f, NIR_ADD, V3, V3, V6);
    nir_jmp(f, L_btop);
    nir_label(f, L_end);
    nir_ret(f, V0);
}

/* NRT_WRITE_FD(fd, buf, len) -> written */
static void build_write_fd(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_WRITE_FD]];
    nir_ld_loc(f, V0, 0);
    nir_ld_loc(f, V1, 1);
    nir_ld_loc(f, V2, 2);
    nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
    nir_sys(f, V0, NIR_SYS_WRITE, 3);
    nir_ret(f, V0);
}

/* NRT_STRLEN(s) -> len */
static void build_strlen(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_STRLEN]];
    int L_top = nir_new_label(f), L_end = nir_new_label(f);
    nir_ld_loc(f, V1, 0); /* s */
    nir_imm(f, V0, 0);    /* len */
    nir_jz(f, V1, L_end);
    nir_imm(f, V4, 1);
    nir_label(f, L_top);
    nir_bin(f, NIR_ADD, V2, V1, V0);
    nir_ld8u(f, V3, V2, 0);
    nir_jz(f, V3, L_end);
    nir_bin(f, NIR_ADD, V0, V0, V4);
    nir_jmp(f, L_top);
    nir_label(f, L_end);
    nir_ret(f, V0);
}

/* NRT_PUTS(s) */
static void build_puts(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_PUTS]];
    nir_ld_loc(f, V1, 0);
    rt_call1(f, m, NRT_STRLEN, V2, V1);
    nir_imm(f, V0, 1);
    nir_ld_loc(f, V1, 0);
    rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
    nir_ret(f, V0);
}

/* NRT_PUTSN(s) -> puts(s) + "\n" */
static void build_putsn(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_PUTSN]];
    nir_ld_loc(f, V0, 0);
    rt_call1(f, m, NRT_PUTS, V0, V0);
    nir_imm(f, V0, 1);
    nir_rodata(f, V1, nir_intern_str(m, "\n"));
    nir_imm(f, V2, 1);
    rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
    nir_ret(f, V0);
}

/* Read exactly one line without consuming bytes from the next input().
   Keep the buffer, length and capacity in locals across calls and syscalls. */
static void build_input(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_INPUT]];
    int buf = nir_new_local(f), len = nir_new_local(f), cap = nir_new_local(f);
    int loop = nir_new_label(f), read_byte = nir_new_label(f);
    int done = nir_new_label(f), terminate = nir_new_label(f);

    nir_imm(f, V0, 256);
    nir_st_loc(f, cap, V0);
    rt_call1(f, m, NRT_ALLOC, V0, V0);
    nir_st_loc(f, buf, V0);
    nir_imm(f, V0, 0);
    nir_st_loc(f, len, V0);

    nir_label(f, loop);
    nir_ld_loc(f, V0, len);
    nir_imm(f, V1, 1);
    nir_bin(f, NIR_ADD, V2, V0, V1);
    nir_ld_loc(f, V3, cap);
    nir_bin(f, NIR_LT, V4, V2, V3);
    nir_jnz(f, V4, read_byte);
    nir_bin(f, NIR_SHL, V3, V3, V1);
    nir_st_loc(f, cap, V3);
    rt_call1(f, m, NRT_ALLOC, V2, V3);
    nir_ld_loc(f, V1, buf);
    nir_ld_loc(f, V0, len);
    rt_call3(f, m, NRT_MEMCPY, V2, V2, V1, V0);
    nir_st_loc(f, buf, V2);

    nir_label(f, read_byte);
    nir_ld_loc(f, V1, buf);
    nir_ld_loc(f, V2, len);
    nir_bin(f, NIR_ADD, V1, V1, V2);
    nir_imm(f, V0, 0);
    nir_imm(f, V2, 1);
    nir_arg(f, 0, V0);
    nir_arg(f, 1, V1);
    nir_arg(f, 2, V2);
    nir_sys(f, V0, NIR_SYS_READ, 3);
    nir_imm(f, V1, 1);
    nir_bin(f, NIR_NE, V2, V0, V1);
    nir_jnz(f, V2, done);
    nir_ld_loc(f, V0, buf);
    nir_ld_loc(f, V1, len);
    nir_bin(f, NIR_ADD, V2, V0, V1);
    nir_ld8u(f, V3, V2, 0);
    nir_imm(f, V4, '\n');
    nir_bin(f, NIR_EQ, V2, V3, V4);
    nir_jnz(f, V2, done);
    nir_imm(f, V2, 1);
    nir_bin(f, NIR_ADD, V1, V1, V2);
    nir_st_loc(f, len, V1);
    nir_jmp(f, loop);

    nir_label(f, done);
    nir_ld_loc(f, V0, buf);
    nir_ld_loc(f, V1, len);
    nir_bin(f, NIR_ADD, V2, V0, V1);
    nir_jz(f, V1, terminate);
    nir_imm(f, V4, 1);
    nir_bin(f, NIR_SUB, V3, V2, V4);
    nir_ld8u(f, V4, V3, 0);
    nir_imm(f, V5, '\r');
    nir_bin(f, NIR_NE, V1, V4, V5);
    nir_jnz(f, V1, terminate);
    nir_mov(f, V2, V3);
    nir_label(f, terminate);
    nir_imm(f, V1, 0);
    nir_st8(f, V2, 0, V1);
    nir_ret(f, V0);
}

/* NRT_DIE(msg) -> write(2, msg, strlen(msg)); exit_group(70) */
static void build_die(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_DIE]];
    nir_ld_loc(f, V1, 0);
    rt_call1(f, m, NRT_STRLEN, V2, V1);
    nir_imm(f, V0, 2);
    nir_ld_loc(f, V1, 0);
    rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
    nir_imm(f, V0, 70);
    nir_arg(f, 0, V0);
    nir_sys(f, V0, NIR_SYS_EXIT_GROUP, 1);
    nir_ret(f, V0);
}

/* NRT_I2S(val) -> heap string */
static void build_i2s(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_I2S]];
    int s_val = 0;
    int s_neg = nir_new_local(f);
    int s_pos = nir_new_local(f);
    int s_len = nir_new_local(f);
    int s_buf = nir_new_local(f);
    int L_pos = nir_new_label(f), L_loop = nir_new_label(f), L_done = nir_new_label(f), L_nosign = nir_new_label(f);

    nir_imm(f, V0, 0); nir_st_loc(f, s_neg, V0);
    nir_ld_loc(f, V0, s_val);
    nir_imm(f, V1, 0);
    nir_bin(f, NIR_GE, V2, V0, V1);
    nir_jnz(f, V2, L_pos);
    nir_imm(f, V1, 1); nir_st_loc(f, s_neg, V1);
    nir_un(f, NIR_NEG, V0, V0); /* unsigned magnitude works even for INT64_MIN! */
    nir_st_loc(f, s_val, V0);
    nir_label(f, L_pos);

    /* write backwards into BSS scratch + 64 */
    nir_bss(f, V1, NIR_BSS_SCRATCH + 63);
    nir_imm(f, V2, 0);
    nir_st8(f, V1, 0, V2); /* NUL */
    nir_st_loc(f, s_pos, V1);

    nir_label(f, L_loop);
    nir_ld_loc(f, V0, s_val);
    nir_imm(f, V2, 10);
    nir_bin(f, NIR_UMOD, V3, V0, V2);
    nir_bin(f, NIR_UDIV, V0, V0, V2);
    nir_st_loc(f, s_val, V0);
    nir_imm(f, V4, '0');
    nir_bin(f, NIR_ADD, V3, V3, V4);
    nir_ld_loc(f, V1, s_pos);
    nir_imm(f, V4, 1);
    nir_bin(f, NIR_SUB, V1, V1, V4);
    nir_st8(f, V1, 0, V3);
    nir_st_loc(f, s_pos, V1);
    nir_jnz(f, V0, L_loop);

    nir_ld_loc(f, V0, s_neg);
    nir_jz(f, V0, L_nosign);
    nir_ld_loc(f, V1, s_pos);
    nir_imm(f, V4, 1);
    nir_bin(f, NIR_SUB, V1, V1, V4);
    nir_imm(f, V3, '-');
    nir_st8(f, V1, 0, V3);
    nir_st_loc(f, s_pos, V1);
    nir_label(f, L_nosign);

    nir_bss(f, V2, NIR_BSS_SCRATCH + 64);
    nir_ld_loc(f, V1, s_pos);
    nir_bin(f, NIR_SUB, V3, V2, V1); /* len including NUL */
    nir_st_loc(f, s_len, V3);
    rt_call1(f, m, NRT_ALLOC, V0, V3);
    nir_st_loc(f, s_buf, V0);
    nir_ld_loc(f, V1, s_pos);
    nir_ld_loc(f, V2, s_len);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    nir_label(f, L_done);
    nir_ld_loc(f, V0, s_buf);
    nir_ret(f, V0);
}

/* NRT_F2S(f64_bits) -> heap string (matches %.6g-style clean formatting) */
static void build_f2s(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_F2S]];
    int s_x = 0;
    int s_neg = nir_new_local(f);
    int s_ip = nir_new_local(f);
    int s_fp = nir_new_local(f);
    int s_intstr = nir_new_local(f);
    int s_out = nir_new_local(f);
    int s_idx = nir_new_local(f);
    int L_not_nan = nir_new_label(f), L_not_inf = nir_new_label(f);
    int L_pos = nir_new_label(f), L_frac = nir_new_label(f), L_zero = nir_new_label(f);
    int L_floop = nir_new_label(f), L_trim = nir_new_label(f), L_tdone = nir_new_label(f);
    int L_no_neg = nir_new_label(f);

    /* NaN check: x != x */
    nir_ld_loc(f, V0, s_x);
    nir_bin(f, NIR_FEQ, V1, V0, V0);
    nir_jnz(f, V1, L_not_nan);
    nir_rodata(f, V0, nir_intern_str(m, "nan"));
    nir_ret(f, V0);
    nir_label(f, L_not_nan);

    /* Sign bit check */
    nir_imm(f, V1, 0); nir_st_loc(f, s_neg, V1);
    nir_ld_loc(f, V0, s_x);
    nir_imm(f, V2, 63);
    nir_bin(f, NIR_SHR, V1, V0, V2);
    nir_jz(f, V1, L_pos);
    nir_imm(f, V1, 1); nir_st_loc(f, s_neg, V1);
    nir_un(f, NIR_FNEG, V0, V0);
    nir_st_loc(f, s_x, V0);
    nir_label(f, L_pos);

    /* Infinity check: bits == 0x7FF0000000000000 */
    nir_ld_loc(f, V0, s_x);
    nir_imm(f, V1, 0x7FF0000000000000LL);
    nir_bin(f, NIR_NE, V2, V0, V1);
    nir_jnz(f, V2, L_not_inf);
    nir_ld_loc(f, V1, s_neg);
    nir_jz(f, V1, L_zero);
    nir_rodata(f, V0, nir_intern_str(m, "-inf"));
    nir_ret(f, V0);
    nir_label(f, L_zero);
    nir_rodata(f, V0, nir_intern_str(m, "inf"));
    nir_ret(f, V0);
    nir_label(f, L_not_inf);

    /* Choose fractional precision to match %.6g (6 significant digits) */
    int s_ndig = nir_new_local(f), s_scale = nir_new_local(f), s_fscale = nir_new_local(f);
    int L_sc1 = nir_new_label(f), L_sc2 = nir_new_label(f), L_sc3 = nir_new_label(f);
    int L_sc4 = nir_new_label(f), L_sc5 = nir_new_label(f), L_sc6 = nir_new_label(f);
    nir_imm(f, V1, 6); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 1000000); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(1000000.0)); nir_st_loc(f, s_fscale, V1);

    nir_ld_loc(f, V0, s_x);
    nir_imm(f, V1, dbl_bits(1.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc6);
    nir_imm(f, V1, 5); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 100000); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(100000.0)); nir_st_loc(f, s_fscale, V1);

    nir_imm(f, V1, dbl_bits(10.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc1);
    nir_imm(f, V1, 4); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 10000); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(10000.0)); nir_st_loc(f, s_fscale, V1);
    nir_label(f, L_sc1);

    nir_imm(f, V1, dbl_bits(100.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc2);
    nir_imm(f, V1, 3); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 1000); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(1000.0)); nir_st_loc(f, s_fscale, V1);
    nir_label(f, L_sc2);

    nir_imm(f, V1, dbl_bits(1000.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc3);
    nir_imm(f, V1, 2); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 100); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(100.0)); nir_st_loc(f, s_fscale, V1);
    nir_label(f, L_sc3);

    nir_imm(f, V1, dbl_bits(10000.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc4);
    nir_imm(f, V1, 1); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 10); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(10.0)); nir_st_loc(f, s_fscale, V1);
    nir_label(f, L_sc4);

    nir_imm(f, V1, dbl_bits(100000.0)); nir_bin(f, NIR_FLT, V2, V0, V1); nir_jnz(f, V2, L_sc5);
    nir_imm(f, V1, 0); nir_st_loc(f, s_ndig, V1);
    nir_imm(f, V1, 1); nir_st_loc(f, s_scale, V1);
    nir_imm(f, V1, dbl_bits(1.0)); nir_st_loc(f, s_fscale, V1);
    nir_label(f, L_sc5);
    nir_label(f, L_sc6);

    /* Split integer + rounded fractional part:
       scaled = (int64)(x * fscale + 0.5), ip = scaled / scale, fp = scaled % scale */
    nir_ld_loc(f, V0, s_x);
    nir_ld_loc(f, V1, s_fscale);
    nir_bin(f, NIR_FMUL, V0, V0, V1);
    nir_imm(f, V1, dbl_bits(0.5));
    nir_bin(f, NIR_FADD, V0, V0, V1);
    nir_un(f, NIR_F2I, V0, V0);
    nir_ld_loc(f, V1, s_scale);
    nir_bin(f, NIR_UDIV, V2, V0, V1);
    nir_bin(f, NIR_UMOD, V3, V0, V1);
    nir_st_loc(f, s_ip, V2);
    nir_st_loc(f, s_fp, V3);

    rt_call1(f, m, NRT_I2S, V0, V2);
    nir_st_loc(f, s_intstr, V0);

    /* Prepend '-' if negative and (ip != 0 || fp != 0) */
    nir_ld_loc(f, V1, s_neg);
    nir_jz(f, V1, L_no_neg);
    nir_ld_loc(f, V2, s_ip);
    nir_ld_loc(f, V3, s_fp);
    nir_bin(f, NIR_OR, V2, V2, V3);
    nir_jz(f, V2, L_no_neg);
    nir_rodata(f, V0, nir_intern_str(m, "-"));
    nir_ld_loc(f, V1, s_intstr);
    rt_call2(f, m, NRT_CONCAT, V0, V0, V1);
    nir_st_loc(f, s_intstr, V0);
    nir_label(f, L_no_neg);

    nir_ld_loc(f, V0, s_fp);
    nir_jnz(f, V0, L_frac);
    nir_ld_loc(f, V0, s_intstr);
    nir_ret(f, V0);

    nir_label(f, L_frac);
    /* Format s_ndig fractional digits into heap buf of 16 bytes: ".ddd...\0" */
    nir_imm(f, V0, 16);
    rt_call1(f, m, NRT_ALLOC, V0, V0);
    nir_st_loc(f, s_out, V0);
    nir_imm(f, V1, '.');
    nir_st8(f, V0, 0, V1);
    nir_ld_loc(f, V1, s_ndig);
    nir_imm(f, V2, 1);
    nir_bin(f, NIR_ADD, V2, V1, V2);
    nir_bin(f, NIR_ADD, V2, V0, V2);
    nir_imm(f, V3, 0);
    nir_st8(f, V2, 0, V3);
    nir_st_loc(f, s_idx, V1);

    nir_label(f, L_floop);
    nir_ld_loc(f, V0, s_idx);
    nir_jz(f, V0, L_trim);
    nir_ld_loc(f, V1, s_fp);
    nir_imm(f, V2, 10);
    nir_bin(f, NIR_UMOD, V3, V1, V2);
    nir_bin(f, NIR_UDIV, V1, V1, V2);
    nir_st_loc(f, s_fp, V1);
    nir_imm(f, V4, '0');
    nir_bin(f, NIR_ADD, V3, V3, V4);
    nir_ld_loc(f, V5, s_out);
    nir_bin(f, NIR_ADD, V5, V5, V0);
    nir_st8(f, V5, 0, V3);
    nir_imm(f, V4, 1);
    nir_bin(f, NIR_SUB, V0, V0, V4);
    nir_st_loc(f, s_idx, V0);
    nir_jmp(f, L_floop);

    /* Strip trailing zeros */
    nir_label(f, L_trim);
    nir_ld_loc(f, V0, s_ndig);
    nir_st_loc(f, s_idx, V0);
    int L_tloop = nir_new_label(f);
    nir_label(f, L_tloop);
    nir_ld_loc(f, V0, s_idx);
    nir_imm(f, V1, 1);
    nir_bin(f, NIR_LE, V2, V0, V1);
    nir_jnz(f, V2, L_tdone);
    nir_ld_loc(f, V3, s_out);
    nir_bin(f, NIR_ADD, V3, V3, V0);
    nir_ld8u(f, V4, V3, 0);
    nir_imm(f, V5, '0');
    nir_bin(f, NIR_NE, V2, V4, V5);
    nir_jnz(f, V2, L_tdone);
    nir_imm(f, V5, 0);
    nir_st8(f, V3, 0, V5);
    nir_bin(f, NIR_SUB, V0, V0, V1);
    nir_st_loc(f, s_idx, V0);
    nir_jmp(f, L_tloop);

    nir_label(f, L_tdone);
    nir_ld_loc(f, V0, s_intstr);
    nir_ld_loc(f, V1, s_out);
    rt_call2(f, m, NRT_CONCAT, V0, V0, V1);
    nir_ret(f, V0);
}

/* NRT_B2S(b) -> "true" | "false" */
static void build_b2s(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_B2S]];
    int L_t = nir_new_label(f);
    nir_ld_loc(f, V0, 0);
    nir_jnz(f, V0, L_t);
    nir_rodata(f, V0, nir_intern_str(m, "false"));
    nir_ret(f, V0);
    nir_label(f, L_t);
    nir_rodata(f, V0, nir_intern_str(m, "true"));
    nir_ret(f, V0);
}

/* NRT_VAL_STR(val, tag) -> string */
static void build_val_str(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_VAL_STR]];
    int L_int = nir_new_label(f), L_flt = nir_new_label(f), L_str = nir_new_label(f);
    int L_bool = nir_new_label(f), L_arr = nir_new_label(f), L_obj = nir_new_label(f);
    int L_null = nir_new_label(f);
    nir_ld_loc(f, V0, 0); /* val */
    nir_ld_loc(f, V1, 1); /* tag */
    nir_imm(f, V2, NIR_TAG_INT);    nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_int);
    nir_imm(f, V2, NIR_TAG_FLOAT);  nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_flt);
    nir_imm(f, V2, NIR_TAG_STRING); nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_str);
    nir_imm(f, V2, NIR_TAG_BOOL);   nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_bool);
    nir_imm(f, V2, NIR_TAG_ARRAY);  nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_arr);
    nir_imm(f, V2, NIR_TAG_OBJECT); nir_bin(f, NIR_EQ, V3, V1, V2); nir_jnz(f, V3, L_obj);
    nir_label(f, L_null);
    nir_rodata(f, V0, nir_intern_str(m, "null")); nir_ret(f, V0);
    nir_label(f, L_int);  rt_call1(f, m, NRT_I2S, V0, V0); nir_ret(f, V0);
    nir_label(f, L_flt);  rt_call1(f, m, NRT_F2S, V0, V0); nir_ret(f, V0);
    nir_label(f, L_str);  nir_ret(f, V0);
    nir_label(f, L_bool); rt_call1(f, m, NRT_B2S, V0, V0); nir_ret(f, V0);
    nir_label(f, L_arr);  rt_call1(f, m, NRT_ARR_STR, V0, V0); nir_ret(f, V0);
    nir_label(f, L_obj);  rt_call1(f, m, NRT_OBJ_STR, V0, V0); nir_ret(f, V0);
}

/* NRT_CONCAT(a, b) -> new string */
static void build_concat(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_CONCAT]];
    int s_la = nir_new_local(f), s_lb = nir_new_local(f), s_buf = nir_new_local(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_la, V0);
    nir_ld_loc(f, V0, 1); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_lb, V0);
    nir_ld_loc(f, V1, s_la);
    nir_bin(f, NIR_ADD, V2, V1, V0);
    nir_imm(f, V3, 1);
    nir_bin(f, NIR_ADD, V2, V2, V3);
    rt_call1(f, m, NRT_ALLOC, V0, V2);
    nir_st_loc(f, s_buf, V0);
    nir_ld_loc(f, V1, 0); nir_ld_loc(f, V2, s_la);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_buf); nir_ld_loc(f, V1, s_la);
    nir_bin(f, NIR_ADD, V0, V0, V1);
    nir_ld_loc(f, V1, 1); nir_ld_loc(f, V2, s_lb);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_buf);
    nir_ld_loc(f, V1, s_la); nir_ld_loc(f, V2, s_lb);
    nir_bin(f, NIR_ADD, V1, V1, V2);
    nir_bin(f, NIR_ADD, V1, V0, V1);
    nir_imm(f, V3, 0);
    nir_st8(f, V1, 0, V3);
    nir_ret(f, V0);
}

/* NRT_STRCMP(a, b) -> <0, 0, >0 */
static void build_strcmp(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_STRCMP]];
    int L_top = nir_new_label(f), L_diff = nir_new_label(f), L_null = nir_new_label(f);
    nir_ld_loc(f, V0, 0); /* a */
    nir_ld_loc(f, V1, 1); /* b */
    nir_bin(f, NIR_EQ, V2, V0, V1);
    nir_jnz(f, V2, L_null);
    nir_imm(f, V6, 1);
    nir_label(f, L_top);
    nir_ld8u(f, V2, V0, 0);
    nir_ld8u(f, V3, V1, 0);
    nir_bin(f, NIR_NE, V4, V2, V3);
    nir_jnz(f, V4, L_diff);
    nir_jz(f, V2, L_null);
    nir_bin(f, NIR_ADD, V0, V0, V6);
    nir_bin(f, NIR_ADD, V1, V1, V6);
    nir_jmp(f, L_top);
    nir_label(f, L_diff);
    nir_bin(f, NIR_SUB, V0, V2, V3);
    nir_ret(f, V0);
    nir_label(f, L_null);
    nir_imm(f, V0, 0);
    nir_ret(f, V0);
}

/* NRT_STRCASE(s, upper_flag) -> new string */
static void build_strcase(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_STRCASE]];
    int s_len = nir_new_local(f), s_buf = nir_new_local(f);
    int L_top = nir_new_label(f), L_end = nir_new_label(f), L_low = nir_new_label(f), L_store = nir_new_label(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_len, V0);
    nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1);
    rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_buf, V0);
    nir_imm(f, V3, 0); /* i */
    nir_label(f, L_top);
    nir_ld_loc(f, V2, s_len);
    nir_bin(f, NIR_LT, V4, V3, V2);
    nir_jz(f, V4, L_end);
    nir_ld_loc(f, V0, 0);
    nir_bin(f, NIR_ADD, V0, V0, V3);
    nir_ld8u(f, V4, V0, 0);
    nir_ld_loc(f, V1, 1); /* upper? */
    nir_jz(f, V1, L_low);
    /* upper: 'a'..'z' -> -32 */
    nir_imm(f, V5, 'a'); nir_bin(f, NIR_LT, V6, V4, V5); nir_jnz(f, V6, L_store);
    nir_imm(f, V5, 'z'); nir_bin(f, NIR_GT, V6, V4, V5); nir_jnz(f, V6, L_store);
    nir_imm(f, V5, 32);  nir_bin(f, NIR_SUB, V4, V4, V5); nir_jmp(f, L_store);
    nir_label(f, L_low);
    nir_imm(f, V5, 'A'); nir_bin(f, NIR_LT, V6, V4, V5); nir_jnz(f, V6, L_store);
    nir_imm(f, V5, 'Z'); nir_bin(f, NIR_GT, V6, V4, V5); nir_jnz(f, V6, L_store);
    nir_imm(f, V5, 32);  nir_bin(f, NIR_ADD, V4, V4, V5);
    nir_label(f, L_store);
    nir_ld_loc(f, V0, s_buf);
    nir_bin(f, NIR_ADD, V0, V0, V3);
    nir_st8(f, V0, 0, V4);
    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V3, V3, V5);
    nir_jmp(f, L_top);
    nir_label(f, L_end);
    nir_ld_loc(f, V0, s_buf); nir_ld_loc(f, V2, s_len);
    nir_bin(f, NIR_ADD, V1, V0, V2);
    nir_imm(f, V4, 0); nir_st8(f, V1, 0, V4);
    nir_ret(f, V0);
}

/* NRT_TRIM(s) -> new string */
static void build_trim(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_TRIM]];
    int s_lo = nir_new_local(f), s_hi = nir_new_local(f), s_buf = nir_new_local(f);
    int L1 = nir_new_label(f), L1e = nir_new_label(f), L2 = nir_new_label(f), L2e = nir_new_label(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0);
    nir_st_loc(f, s_hi, V0);
    nir_imm(f, V0, 0); nir_st_loc(f, s_lo, V0);

    nir_label(f, L1);
    nir_ld_loc(f, V0, s_lo); nir_ld_loc(f, V1, s_hi);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L1e);
    nir_ld_loc(f, V3, 0); nir_bin(f, NIR_ADD, V3, V3, V0); nir_ld8u(f, V4, V3, 0);
    /* ws: <= ' ' (space, tab, nl, cr) && > 0 */
    nir_imm(f, V5, ' '); nir_bin(f, NIR_GT, V2, V4, V5); nir_jnz(f, V2, L1e);
    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V0, V0, V5); nir_st_loc(f, s_lo, V0);
    nir_jmp(f, L1);
    nir_label(f, L1e);

    nir_label(f, L2);
    nir_ld_loc(f, V0, s_lo); nir_ld_loc(f, V1, s_hi);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L2e);
    nir_imm(f, V5, 1); nir_bin(f, NIR_SUB, V6, V1, V5);
    nir_ld_loc(f, V3, 0); nir_bin(f, NIR_ADD, V3, V3, V6); nir_ld8u(f, V4, V3, 0);
    nir_imm(f, V5, ' '); nir_bin(f, NIR_GT, V2, V4, V5); nir_jnz(f, V2, L2e);
    nir_st_loc(f, s_hi, V6);
    nir_jmp(f, L2);
    nir_label(f, L2e);

    nir_ld_loc(f, V0, s_hi); nir_ld_loc(f, V1, s_lo);
    nir_bin(f, NIR_SUB, V2, V0, V1); /* len */
    nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V3, V2, V3);
    rt_call1(f, m, NRT_ALLOC, V0, V3); nir_st_loc(f, s_buf, V0);
    nir_ld_loc(f, V1, 0); nir_ld_loc(f, V3, s_lo); nir_bin(f, NIR_ADD, V1, V1, V3);
    nir_ld_loc(f, V2, s_hi); nir_bin(f, NIR_SUB, V2, V2, V3);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_buf);
    nir_ld_loc(f, V2, s_hi); nir_ld_loc(f, V3, s_lo); nir_bin(f, NIR_SUB, V2, V2, V3);
    nir_bin(f, NIR_ADD, V1, V0, V2); nir_imm(f, V4, 0); nir_st8(f, V1, 0, V4);
    nir_ret(f, V0);
}

/* NRT_FIND(haystack, needle) -> index or -1 */
static void build_find(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_FIND]];
    int s_hl = nir_new_local(f), s_nl = nir_new_local(f), s_i = nir_new_local(f);
    int L_nz = nir_new_label(f), L_outer = nir_new_label(f), L_inner = nir_new_label(f);
    int L_next = nir_new_label(f), L_nf = nir_new_label(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_hl, V0);
    nir_ld_loc(f, V0, 1); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_nl, V0);
    nir_jnz(f, V0, L_nz);
    nir_imm(f, V0, 0); nir_ret(f, V0);
    nir_label(f, L_nz);
    nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);

    nir_label(f, L_outer);
    nir_ld_loc(f, V0, s_i); nir_ld_loc(f, V1, s_nl); nir_bin(f, NIR_ADD, V2, V0, V1);
    nir_ld_loc(f, V3, s_hl); nir_bin(f, NIR_LE, V4, V2, V3); nir_jz(f, V4, L_nf);
    nir_imm(f, V2, 0); /* j */
    nir_label(f, L_inner);
    nir_bin(f, NIR_LT, V4, V2, V1); nir_jz(f, V4, L_outer + 9999); /* patched below */
    /* avoid magic label offset: create explicit L_found */
    f->len--;
    int L_found = nir_new_label(f);
    nir_jz(f, V4, L_found);
    nir_ld_loc(f, V3, 0); nir_bin(f, NIR_ADD, V5, V0, V2); nir_bin(f, NIR_ADD, V3, V3, V5); nir_ld8u(f, V4, V3, 0);
    nir_ld_loc(f, V3, 1); nir_bin(f, NIR_ADD, V3, V3, V2); nir_ld8u(f, V5, V3, 0);
    nir_bin(f, NIR_NE, V6, V4, V5); nir_jnz(f, V6, L_next);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V2, V2, V6);
    nir_jmp(f, L_inner);
    nir_label(f, L_found);
    nir_ret(f, V0);
    nir_label(f, L_next);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V0, V0, V6); nir_st_loc(f, s_i, V0);
    nir_jmp(f, L_outer);
    nir_label(f, L_nf);
    nir_imm(f, V0, -1); nir_ret(f, V0);
}

/* NRT_CONTAINS(haystack, needle) -> 0|1 */
static void build_contains(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_CONTAINS]];
    nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
    rt_call2(f, m, NRT_FIND, V0, V0, V1);
    nir_imm(f, V1, 0);
    nir_bin(f, NIR_GE, V0, V0, V1);
    nir_ret(f, V0);
}

/* NRT_SUBSTR(s, start, len) -> new string */
static void build_substr(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_SUBSTR]];
    int s_sl = nir_new_local(f), s_buf = nir_new_local(f);
    int L1 = nir_new_label(f), L2 = nir_new_label(f), L3 = nir_new_label(f), L4 = nir_new_label(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_sl, V0);
    nir_ld_loc(f, V1, 1); /* start */
    nir_imm(f, V2, 0);
    nir_bin(f, NIR_GE, V3, V1, V2); nir_jnz(f, V3, L1);
    nir_imm(f, V1, 0); nir_st_loc(f, 1, V1);
    nir_label(f, L1);
    nir_bin(f, NIR_LE, V3, V1, V0); nir_jnz(f, V3, L2);
    nir_st_loc(f, 1, V0);
    nir_label(f, L2);
    nir_ld_loc(f, V2, 2); /* len */
    nir_imm(f, V3, 0); nir_bin(f, NIR_GE, V4, V2, V3); nir_jnz(f, V4, L3);
    nir_imm(f, V2, 0); nir_st_loc(f, 2, V2);
    nir_label(f, L3);
    nir_ld_loc(f, V1, 1); nir_ld_loc(f, V0, s_sl);
    nir_bin(f, NIR_SUB, V3, V0, V1); /* avail */
    nir_bin(f, NIR_LE, V4, V2, V3); nir_jnz(f, V4, L4);
    nir_mov(f, V2, V3); nir_st_loc(f, 2, V2);
    nir_label(f, L4);
    nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V3, V2, V3);
    rt_call1(f, m, NRT_ALLOC, V0, V3); nir_st_loc(f, s_buf, V0);
    nir_ld_loc(f, V1, 0); nir_ld_loc(f, V3, 1); nir_bin(f, NIR_ADD, V1, V1, V3);
    nir_ld_loc(f, V2, 2);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_buf); nir_ld_loc(f, V2, 2);
    nir_bin(f, NIR_ADD, V1, V0, V2); nir_imm(f, V3, 0); nir_st8(f, V1, 0, V3);
    nir_ret(f, V0);
}

void nir_byte_string(NirModule *m, NirFunc *f, uint8_t dst, uint8_t byte) {
    NativeByteStrings table;
    native_byte_strings(table);
    nir_bin(f, NIR_ADD, byte, byte, byte);
    nir_rodata(f, dst, nir_intern_bytes(m, table, sizeof(table)));
    nir_bin(f, NIR_ADD, dst, dst, byte);
}

/* NRT_CHARAT(s, idx) -> 1-byte string. Negative indices count from the end. */
static void build_charat(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_CHARAT]];
    int L_pos = nir_new_label(f), L_oob = nir_new_label(f);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0);
    nir_ld_loc(f, V1, 1);
    nir_imm(f, V2, 0);
    nir_bin(f, NIR_GE, V3, V1, V2); nir_jnz(f, V3, L_pos);
    nir_bin(f, NIR_ADD, V1, V1, V0);
    nir_st_loc(f, 1, V1);
    nir_label(f, L_pos);
    nir_bin(f, NIR_LT, V3, V1, V2); nir_jnz(f, V3, L_oob);
    nir_bin(f, NIR_GE, V3, V1, V0); nir_jnz(f, V3, L_oob);
    nir_ld_loc(f, V2, 0);
    nir_bin(f, NIR_ADD, V2, V2, V1); nir_ld8u(f, V3, V2, 0);
    nir_byte_string(m, f, V0, V3);
    nir_ret(f, V0);
    nir_label(f, L_oob);
    nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: char_at index out of range\n"));
    rt_call1(f, m, NRT_DIE, V0, V0);
    nir_ret(f, V0);
}

/* NRT_REPLACE(s, old, new) -> new string */
static void build_replace(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_REPLACE]];
    int s_cur = nir_new_local(f), s_res = nir_new_local(f), s_ol = nir_new_local(f), s_idx = nir_new_local(f);
    int L_loop = nir_new_label(f), L_done = nir_new_label(f);
    nir_ld_loc(f, V0, 1); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_ol, V0);
    nir_jnz(f, V0, L_loop);
    nir_ld_loc(f, V0, 0); nir_ret(f, V0);

    nir_label(f, L_loop);
    nir_ld_loc(f, V0, 0); nir_st_loc(f, s_cur, V0);
    nir_rodata(f, V0, nir_intern_str(m, "")); nir_st_loc(f, s_res, V0);
    int L_next = nir_new_label(f);
    nir_label(f, L_next);
    nir_ld_loc(f, V0, s_cur); nir_ld_loc(f, V1, 1);
    rt_call2(f, m, NRT_FIND, V0, V0, V1);
    nir_st_loc(f, s_idx, V0);
    nir_imm(f, V1, 0);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jnz(f, V2, L_done);
    /* prefix = substr(cur, 0, idx) */
    nir_ld_loc(f, V0, s_cur); nir_imm(f, V1, 0); nir_ld_loc(f, V2, s_idx);
    rt_call3(f, m, NRT_SUBSTR, V0, V0, V1, V2);
    nir_ld_loc(f, V1, s_res);
    rt_call2(f, m, NRT_CONCAT, V0, V1, V0);
    nir_ld_loc(f, V1, 2);
    rt_call2(f, m, NRT_CONCAT, V0, V0, V1);
    nir_st_loc(f, s_res, V0);
    /* cur += idx + ol */
    nir_ld_loc(f, V0, s_cur); nir_ld_loc(f, V1, s_idx); nir_ld_loc(f, V2, s_ol);
    nir_bin(f, NIR_ADD, V1, V1, V2); nir_bin(f, NIR_ADD, V0, V0, V1);
    nir_st_loc(f, s_cur, V0);
    nir_jmp(f, L_next);

    nir_label(f, L_done);
    nir_ld_loc(f, V0, s_res); nir_ld_loc(f, V1, s_cur);
    rt_call2(f, m, NRT_CONCAT, V0, V0, V1);
    nir_ret(f, V0);
}

/* NRT_ORD(s) -> first byte or 0 */
static void build_ord(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_ORD]];
    int L_z = nir_new_label(f);
    nir_ld_loc(f, V0, 0);
    nir_jz(f, V0, L_z);
    nir_ld8u(f, V0, V0, 0);
    nir_ret(f, V0);
    nir_label(f, L_z);
    nir_imm(f, V0, 0); nir_ret(f, V0);
}

/* NRT_CHR(code) -> 1-byte string */
static void build_chr(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_CHR]];
    nir_imm(f, V0, 2);
    rt_call1(f, m, NRT_ALLOC, V0, V0);
    nir_ld_loc(f, V1, 0);
    nir_st8(f, V0, 0, V1);
    nir_imm(f, V1, 0);
    nir_st8(f, V0, 1, V1);
    nir_ret(f, V0);
}

/* Checked math: IDIV, IMOD, IPOW, FDIV, FMOD, FPOW */
static void build_math(NirModule *m) {
    /* IDIV(a, b) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_IDIV]];
        int L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_jnz(f, V1, L_ok);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: division by zero\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        nir_bin(f, NIR_SDIV, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* IMOD(a, b) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_IMOD]];
        int L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_jnz(f, V1, L_ok);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: modulo by zero\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        nir_bin(f, NIR_SMOD, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* IPOW(base, exp) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_IPOW]];
        int L_neg = nir_new_label(f), L_loop = nir_new_label(f), L_even = nir_new_label(f), L_end = nir_new_label(f);
        nir_ld_loc(f, V1, 0); /* base */
        nir_ld_loc(f, V2, 1); /* exp */
        nir_imm(f, V0, 0);
        nir_bin(f, NIR_LT, V3, V2, V0); nir_jnz(f, V3, L_neg);
        nir_imm(f, V0, 1); /* acc */
        nir_imm(f, V5, 1);
        nir_label(f, L_loop);
        nir_jz(f, V2, L_end);
        nir_bin(f, NIR_AND, V3, V2, V5);
        nir_jz(f, V3, L_even);
        nir_bin(f, NIR_MUL, V0, V0, V1);
        nir_label(f, L_even);
        nir_bin(f, NIR_MUL, V1, V1, V1);
        nir_bin(f, NIR_SHR, V2, V2, V5);
        nir_jmp(f, L_loop);
        nir_label(f, L_neg);
        nir_imm(f, V0, 0);
        nir_label(f, L_end);
        nir_ret(f, V0);
    }
    /* FDIV(a, b) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_FDIV]];
        int L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_imm(f, V2, dbl_bits(0.0));
        nir_bin(f, NIR_FNE, V3, V1, V2); nir_jnz(f, V3, L_ok);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: division by zero\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        nir_bin(f, NIR_FDIV, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* FMOD(a, b) = a - trunc(a / b) * b */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_FMOD]];
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        rt_call2(f, m, NRT_FDIV, V2, V0, V1);
        nir_un(f, NIR_F2I, V2, V2);
        nir_un(f, NIR_I2F, V2, V2);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_bin(f, NIR_FMUL, V2, V2, V1);
        nir_bin(f, NIR_FSUB, V0, V0, V2);
        nir_ret(f, V0);
    }
    /* FPOW(base_f64, exp_f64): handles integer exponents cleanly + exp(y*ln(x)) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_FPOW]];
        int s_b = 0, s_e = 1;
        int s_neg = nir_new_local(f);
        int L_int = nir_new_label(f), L_loop = nir_new_label(f), L_even = nir_new_label(f);
        int L_done = nir_new_label(f), L_pos = nir_new_label(f);
        /* Check if exp is an exact integer */
        nir_ld_loc(f, V1, s_e);
        nir_un(f, NIR_F2I, V2, V1);
        nir_imm(f, V3, 0); nir_st_loc(f, s_neg, V3);
        nir_bin(f, NIR_GE, V4, V2, V3); nir_jnz(f, V4, L_pos);
        nir_imm(f, V3, 1); nir_st_loc(f, s_neg, V3);
        nir_un(f, NIR_NEG, V2, V2);
        nir_label(f, L_pos);
        nir_label(f, L_int);
        nir_ld_loc(f, V1, s_b);
        nir_imm(f, V0, dbl_bits(1.0));
        nir_imm(f, V5, 1);
        nir_label(f, L_loop);
        nir_jz(f, V2, L_done);
        nir_bin(f, NIR_AND, V3, V2, V5);
        nir_jz(f, V3, L_even);
        nir_bin(f, NIR_FMUL, V0, V0, V1);
        nir_label(f, L_even);
        nir_bin(f, NIR_FMUL, V1, V1, V1);
        nir_bin(f, NIR_SHR, V2, V2, V5);
        nir_jmp(f, L_loop);
        nir_label(f, L_done);
        nir_ld_loc(f, V3, s_neg);
        int L_ret = nir_new_label(f);
        nir_jz(f, V3, L_ret);
        nir_imm(f, V1, dbl_bits(1.0));
        nir_bin(f, NIR_FDIV, V0, V1, V0);
        nir_label(f, L_ret);
        nir_ret(f, V0);
    }
}

/* NRT_STRTOL(s) -> int64 */
static void build_strtol(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_STRTOL]];
    int L_ws = nir_new_label(f), L_sgn = nir_new_label(f), L_plus = nir_new_label(f);
    int L_dig = nir_new_label(f), L_end = nir_new_label(f), L_ret = nir_new_label(f);
    nir_ld_loc(f, V1, 0); /* p */
    nir_imm(f, V0, 0);    /* acc */
    nir_imm(f, V2, 0);    /* neg */
    nir_jz(f, V1, L_ret);
    nir_imm(f, V6, 1);
    nir_label(f, L_ws);
    nir_ld8u(f, V3, V1, 0);
    nir_imm(f, V4, ' '); nir_bin(f, NIR_EQ, V5, V3, V4); nir_jnz(f, V5, L_ws + 10000);
    f->len--;
    int L_ws_step = nir_new_label(f);
    nir_jnz(f, V5, L_ws_step);
    nir_imm(f, V4, '\t'); nir_bin(f, NIR_EQ, V5, V3, V4); nir_jnz(f, V5, L_ws_step);
    nir_jmp(f, L_sgn);
    nir_label(f, L_ws_step);
    nir_bin(f, NIR_ADD, V1, V1, V6); nir_jmp(f, L_ws);

    nir_label(f, L_sgn);
    nir_imm(f, V4, '-'); nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_plus);
    nir_imm(f, V2, 1); nir_bin(f, NIR_ADD, V1, V1, V6); nir_jmp(f, L_dig);
    nir_label(f, L_plus);
    nir_imm(f, V4, '+'); nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_dig);
    nir_bin(f, NIR_ADD, V1, V1, V6);

    nir_label(f, L_dig);
    nir_ld8u(f, V3, V1, 0);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_LT, V5, V3, V4); nir_jnz(f, V5, L_end);
    nir_imm(f, V4, '9'); nir_bin(f, NIR_GT, V5, V3, V4); nir_jnz(f, V5, L_end);
    nir_imm(f, V4, 10); nir_bin(f, NIR_MUL, V0, V0, V4);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_SUB, V3, V3, V4);
    nir_bin(f, NIR_ADD, V0, V0, V3);
    nir_bin(f, NIR_ADD, V1, V1, V6);
    nir_jmp(f, L_dig);

    nir_label(f, L_end);
    nir_jz(f, V2, L_ret);
    nir_un(f, NIR_NEG, V0, V0);
    nir_label(f, L_ret);
    nir_ret(f, V0);
}

/* NRT_STRTOD(s) -> f64 bits */
static void build_strtod(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_STRTOD]];
    int s_p = nir_new_local(f), s_neg = nir_new_local(f), s_val = nir_new_local(f), s_div = nir_new_local(f);
    int L_ws = nir_new_label(f), L_ws_step = nir_new_label(f), L_sgn = nir_new_label(f), L_plus = nir_new_label(f);
    int L_int = nir_new_label(f), L_dot = nir_new_label(f), L_frac = nir_new_label(f), L_done = nir_new_label(f);
    int L_ret = nir_new_label(f);
    nir_ld_loc(f, V0, 0); nir_st_loc(f, s_p, V0);
    nir_imm(f, V1, 0); nir_st_loc(f, s_neg, V1);
    nir_imm(f, V1, dbl_bits(0.0)); nir_st_loc(f, s_val, V1);
    nir_jz(f, V0, L_ret);

    nir_label(f, L_ws);
    nir_ld_loc(f, V1, s_p); nir_ld8u(f, V3, V1, 0);
    nir_imm(f, V4, ' '); nir_bin(f, NIR_EQ, V5, V3, V4); nir_jnz(f, V5, L_ws_step);
    nir_imm(f, V4, '\t'); nir_bin(f, NIR_EQ, V5, V3, V4); nir_jnz(f, V5, L_ws_step);
    nir_jmp(f, L_sgn);
    nir_label(f, L_ws_step);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V1, V1, V6); nir_st_loc(f, s_p, V1); nir_jmp(f, L_ws);

    nir_label(f, L_sgn);
    nir_imm(f, V4, '-'); nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_plus);
    nir_imm(f, V2, 1); nir_st_loc(f, s_neg, V2);
    nir_bin(f, NIR_ADD, V1, V1, V2); nir_st_loc(f, s_p, V1); nir_jmp(f, L_int);
    nir_label(f, L_plus);
    nir_imm(f, V4, '+'); nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_int);
    nir_imm(f, V2, 1); nir_bin(f, NIR_ADD, V1, V1, V2); nir_st_loc(f, s_p, V1);

    nir_label(f, L_int);
    nir_ld_loc(f, V1, s_p); nir_ld8u(f, V3, V1, 0);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_LT, V5, V3, V4); nir_jnz(f, V5, L_dot);
    nir_imm(f, V4, '9'); nir_bin(f, NIR_GT, V5, V3, V4); nir_jnz(f, V5, L_dot);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_SUB, V3, V3, V4);
    nir_un(f, NIR_I2F, V3, V3);
    nir_ld_loc(f, V0, s_val);
    nir_imm(f, V4, dbl_bits(10.0)); nir_bin(f, NIR_FMUL, V0, V0, V4);
    nir_bin(f, NIR_FADD, V0, V0, V3); nir_st_loc(f, s_val, V0);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V1, V1, V6); nir_st_loc(f, s_p, V1);
    nir_jmp(f, L_int);

    nir_label(f, L_dot);
    nir_imm(f, V4, '.'); nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_done);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V1, V1, V6); nir_st_loc(f, s_p, V1);
    nir_imm(f, V0, dbl_bits(10.0)); nir_st_loc(f, s_div, V0);

    nir_label(f, L_frac);
    nir_ld_loc(f, V1, s_p); nir_ld8u(f, V3, V1, 0);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_LT, V5, V3, V4); nir_jnz(f, V5, L_done);
    nir_imm(f, V4, '9'); nir_bin(f, NIR_GT, V5, V3, V4); nir_jnz(f, V5, L_done);
    nir_imm(f, V4, '0'); nir_bin(f, NIR_SUB, V3, V3, V4);
    nir_un(f, NIR_I2F, V3, V3);
    nir_ld_loc(f, V2, s_div);
    nir_bin(f, NIR_FDIV, V3, V3, V2);
    nir_ld_loc(f, V0, s_val); nir_bin(f, NIR_FADD, V0, V0, V3); nir_st_loc(f, s_val, V0);
    nir_imm(f, V4, dbl_bits(10.0)); nir_bin(f, NIR_FMUL, V2, V2, V4); nir_st_loc(f, s_div, V2);
    nir_imm(f, V6, 1); nir_bin(f, NIR_ADD, V1, V1, V6); nir_st_loc(f, s_p, V1);
    nir_jmp(f, L_frac);

    nir_label(f, L_done);
    nir_ld_loc(f, V0, s_val);
    nir_ld_loc(f, V2, s_neg);
    nir_jz(f, V2, L_ret);
    nir_un(f, NIR_FNEG, V0, V0);
    nir_label(f, L_ret);
    nir_ret(f, V0);
}

/* ------------------------------------------------------------------------
   Arrays
   ------------------------------------------------------------------------ */
/* Check element counts before converting to bytes. NRT_ALLOC checks
   remaining space, but cannot detect a multiplication that already wrapped.
   V0 (array or requested capacity) and V2 (current capacity) survive. */
static void check_array_capacity(NirModule *m, NirFunc *f, int cap, int scale) {
    int ok = nir_new_label(f);
    nir_imm(f, V3, (NIR_BSS_SIZE - NIR_BSS_HEAP_OFF) / 8 / scale);
    nir_bin(f, NIR_ULT, V4, V3, cap);
    nir_jz(f, V4, ok);
    nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: out of memory\n"));
    rt_call1(f, m, NRT_DIE, V0, V0);
    nir_label(f, ok);
}

/* Resolve the tag for array V0 at index V1 into V2. A BSS offset works
   even when the embedding host maps the arena above the 32-bit range. */
static void load_array_tag(NirFunc *f) {
    int done = nir_new_label(f);
    nir_ld32u(f, V2, V0, NIR_ARR_TAG);
    nir_imm(f, V3, NIR_BSS_HEAP_OFF);
    nir_bin(f, NIR_ULT, V3, V2, V3);
    nir_jnz(f, V3, done);
    nir_bss(f, V3, 0);
    nir_bin(f, NIR_ADD, V2, V2, V3);
    nir_bin(f, NIR_ADD, V2, V2, V1);
    nir_ld8u(f, V2, V2, 0);
    nir_label(f, done);
}

/* Allocate a new byte table matching the current capacity. Leave the
   previous tag/offset in V1 and the new table address in V2. */
static void allocate_array_tags(NirFunc *f, NirModule *m) {
    nir_ld32u(f, V2, V0, NIR_ARR_CAP);
    rt_call1(f, m, NRT_ALLOC, V2, V2);
    nir_ld_loc(f, V0, 0);
    nir_ld32u(f, V1, V0, NIR_ARR_TAG);
    nir_bss(f, V3, 0);
    nir_bin(f, NIR_SUB, V4, V2, V3);
    nir_st32(f, V0, NIR_ARR_TAG, V4);
}

/* Only reached for the first non-null element, a change of type, or
   an already mixed array. Uniform arrays keep their eight-byte stride. */
static void build_array_tag_set(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_TAG_SET]];
    int mixed = nir_new_label(f), promote = nir_new_label(f);
    int fill = nir_new_label(f), store = nir_new_label(f);
    nir_ld_loc(f, V0, 0);
    nir_ld32u(f, V1, V0, NIR_ARR_TAG);
    nir_imm(f, V2, NIR_BSS_HEAP_OFF);
    nir_bin(f, NIR_ULT, V2, V1, V2);
    nir_jz(f, V2, mixed);
    nir_ld64(f, V2, V0, NIR_ARR_COUNT);
    nir_jnz(f, V2, promote);
    nir_ld_loc(f, V2, 2);
    nir_st32(f, V0, NIR_ARR_TAG, V2);
    nir_ret(f, V0);

    nir_label(f, promote);
    allocate_array_tags(f, m);
    nir_ld64(f, V3, V0, NIR_ARR_COUNT);
    nir_imm(f, V4, 1);
    nir_label(f, fill);
    nir_bin(f, NIR_SUB, V3, V3, V4);
    nir_bin(f, NIR_ADD, V5, V2, V3);
    nir_st8(f, V5, 0, V1);
    nir_jnz(f, V3, fill);
    nir_jmp(f, store);

    nir_label(f, mixed);
    nir_bss(f, V2, 0);
    nir_bin(f, NIR_ADD, V2, V2, V1);
    nir_label(f, store);
    nir_ld_loc(f, V3, 1);
    nir_bin(f, NIR_ADD, V2, V2, V3);
    nir_ld_loc(f, V3, 2);
    nir_st8(f, V2, 0, V3);
    nir_ret(f, V0);
}

/* V0 is the array, V1 is the checked index. The value and its tag
   occupy consecutive argument slots in both PUSH and SET. */
static void store_array_element(NirFunc *f, NirModule *m, int value_slot) {
    int done = nir_new_label(f);
    nir_ld64(f, V2, V0, NIR_ARR_DATA);
    nir_imm(f, V3, 3); nir_bin(f, NIR_SHL, V4, V1, V3);
    nir_bin(f, NIR_ADD, V2, V2, V4);
    nir_ld_loc(f, V5, value_slot);
    nir_st64(f, V2, 0, V5);
    nir_ld32u(f, V2, V0, NIR_ARR_TAG);
    nir_ld_loc(f, V3, value_slot + 1);
    nir_bin(f, NIR_EQ, V4, V2, V3);
    nir_jnz(f, V4, done);
    rt_call3(f, m, NRT_ARR_TAG_SET, V0, V0, V1, V3);
    nir_label(f, done);
}

static void build_arrays(NirModule *m) {
    build_array_tag_set(m);
    /* ARR_NEW(cap) -> Arr* */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_NEW]];
        int s_hdr = nir_new_local(f), s_cap = nir_new_local(f);
        int L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0);
        nir_imm(f, V1, 4);
        nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_mov(f, V0, V1);
        nir_label(f, L_ok);
        check_array_capacity(m, f, V0, 1);
        nir_st_loc(f, s_cap, V0);
        nir_imm(f, V1, NIR_ARR_HDR_SIZE);
        rt_call1(f, m, NRT_ALLOC, V0, V1);
        nir_st_loc(f, s_hdr, V0);
        nir_ld_loc(f, V1, s_cap);
        nir_imm(f, V2, 3); nir_bin(f, NIR_SHL, V1, V1, V2);
        rt_call1(f, m, NRT_ALLOC, V1, V1);
        nir_ld_loc(f, V0, s_hdr);
        nir_st64(f, V0, NIR_ARR_DATA, V1);
        nir_imm(f, V2, 0); nir_st64(f, V0, NIR_ARR_COUNT, V2);
        nir_st32(f, V0, NIR_ARR_TAG, V2);
        nir_ld_loc(f, V2, s_cap); nir_st32(f, V0, NIR_ARR_CAP, V2);
        nir_ret(f, V0);
    }
    /* ARR_PUSH(arr, val, tag) -> new_count */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_PUSH]];
        int s_ncap = nir_new_local(f), s_ndata = nir_new_local(f);
        int L_fit = nir_new_label(f);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_ARR_COUNT);
        nir_ld32u(f, V2, V0, NIR_ARR_CAP);
        nir_bin(f, NIR_LT, V3, V1, V2); nir_jnz(f, V3, L_fit);
        /* grow: cap = cap ? cap * 2 : 4 */
        check_array_capacity(m, f, V2, 2);
        nir_imm(f, V3, 1); nir_bin(f, NIR_SHL, V2, V2, V3);
        int L_nz = nir_new_label(f);
        nir_jnz(f, V2, L_nz); nir_imm(f, V2, 4); nir_label(f, L_nz);
        nir_st_loc(f, s_ncap, V2);

        /* The last allocation can grow without moving. Only reserve the
           additional slots, using the same checked allocator as relocation.
           No allocating operation may intervene between the check and call. */
        int L_move = nir_new_label(f), L_publish = nir_new_label(f);
        nir_ld32u(f, V1, V0, NIR_ARR_CAP);
        nir_jz(f, V1, L_move);
        nir_imm(f, V3, 3); nir_bin(f, NIR_SHL, V1, V1, V3);
        nir_ld64(f, V3, V0, NIR_ARR_DATA);
        nir_bin(f, NIR_ADD, V3, V3, V1);
        nir_bss(f, V4, NIR_BSS_HEAP_PTR);
        nir_ld64(f, V4, V4, 0);
        nir_bin(f, NIR_NE, V5, V3, V4); nir_jnz(f, V5, L_move);
        rt_call1(f, m, NRT_ALLOC, V0, V1);
        nir_jmp(f, L_publish);

        nir_label(f, L_move);
        nir_imm(f, V3, 3); nir_bin(f, NIR_SHL, V2, V2, V3);
        rt_call1(f, m, NRT_ALLOC, V2, V2);
        nir_st_loc(f, s_ndata, V2);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_ARR_DATA);
        nir_ld64(f, V3, V0, NIR_ARR_COUNT);
        nir_imm(f, V4, 3); nir_bin(f, NIR_SHL, V3, V3, V4);
        rt_call3(f, m, NRT_MEMCPY, V0, V2, V1, V3);
        nir_ld_loc(f, V0, 0);
        nir_ld_loc(f, V2, s_ndata); nir_st64(f, V0, NIR_ARR_DATA, V2);
        nir_label(f, L_publish);
        nir_ld_loc(f, V0, 0);
        nir_ld_loc(f, V2, s_ncap);  nir_st32(f, V0, NIR_ARR_CAP, V2);
        nir_ld32u(f, V1, V0, NIR_ARR_TAG);
        nir_imm(f, V2, NIR_BSS_HEAP_OFF);
        nir_bin(f, NIR_ULT, V3, V1, V2);
        nir_jnz(f, V3, L_fit);
        allocate_array_tags(f, m);
        nir_bss(f, V3, 0);
        nir_bin(f, NIR_ADD, V1, V1, V3);
        nir_ld64(f, V3, V0, NIR_ARR_COUNT);
        rt_call3(f, m, NRT_MEMCPY, V0, V2, V1, V3);

        nir_label(f, L_fit);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_ARR_COUNT);
        store_array_element(f, m, 1);
        nir_ld64(f, V1, V0, NIR_ARR_COUNT);
        nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V1, V1, V3);
        nir_st64(f, V0, NIR_ARR_COUNT, V1);
        nir_ret(f, V1);
    }
    /* ARR_POP(arr) -> val */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_POP]];
        int L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_ARR_COUNT);
        nir_jnz(f, V1, L_ok);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: pop from empty array\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        nir_imm(f, V2, 1); nir_bin(f, NIR_SUB, V1, V1, V2);
        nir_st64(f, V0, NIR_ARR_COUNT, V1);
        nir_ld64(f, V2, V0, NIR_ARR_DATA);
        nir_imm(f, V3, 3); nir_bin(f, NIR_SHL, V4, V1, V3);
        nir_bin(f, NIR_ADD, V2, V2, V4);
        nir_ld64(f, V0, V2, 0);
        nir_ret(f, V0);
    }
    /* ARR_GET(arr, idx) -> val (negative idx counts from end) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_GET]];
        int L_pos = nir_new_label(f), L_oob = nir_new_label(f), L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_ld64(f, V2, V0, NIR_ARR_COUNT);
        nir_imm(f, V3, 0);
        nir_bin(f, NIR_GE, V4, V1, V3); nir_jnz(f, V4, L_pos);
        nir_bin(f, NIR_ADD, V1, V1, V2);
        nir_label(f, L_pos);
        nir_bin(f, NIR_LT, V4, V1, V3); nir_jnz(f, V4, L_oob);
        nir_bin(f, NIR_GE, V4, V1, V2); nir_jz(f, V4, L_ok);
        nir_label(f, L_oob);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: array index out of bounds\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        nir_ld64(f, V2, V0, NIR_ARR_DATA);
        nir_imm(f, V3, 3); nir_bin(f, NIR_SHL, V4, V1, V3);
        nir_bin(f, NIR_ADD, V2, V2, V4);
        nir_ld64(f, V0, V2, 0);
        nir_ret(f, V0);
    }
    /* ARR_SET(arr, idx, val, tag) -> val (negative idx counts from end) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_SET]];
        int L_pos = nir_new_label(f), L_oob = nir_new_label(f), L_ok = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        nir_ld64(f, V2, V0, NIR_ARR_COUNT);
        nir_imm(f, V3, 0);
        nir_bin(f, NIR_GE, V4, V1, V3); nir_jnz(f, V4, L_pos);
        nir_bin(f, NIR_ADD, V1, V1, V2);
        nir_label(f, L_pos);
        nir_bin(f, NIR_LT, V4, V1, V3); nir_jnz(f, V4, L_oob);
        nir_bin(f, NIR_GE, V4, V1, V2); nir_jz(f, V4, L_ok);
        nir_label(f, L_oob);
        nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: array index out of bounds\n"));
        rt_call1(f, m, NRT_DIE, V0, V0);
        nir_label(f, L_ok);
        store_array_element(f, m, 2);
        nir_ld_loc(f, V0, 2);
        nir_ret(f, V0);
    }
    /* ARR_SLICE(arr, lo, hi) -> new Arr* */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_SLICE]];
        int s_res = nir_new_local(f), s_i = nir_new_local(f);
        int L3 = nir_new_label(f);
        int L_loop = nir_new_label(f), L_end = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld64(f, V3, V0, NIR_ARR_COUNT);
        /* Negative bounds count from the end. Clamp each before subtracting. */
        nir_imm(f, V4, 0);
        for (int bound = 1; bound <= 2; bound++) {
            int nonnegative = nir_new_label(f), ready = nir_new_label(f);
            nir_ld_loc(f, V1, bound);
            nir_bin(f, NIR_GE, V5, V1, V4); nir_jnz(f, V5, nonnegative);
            nir_bin(f, NIR_ADD, V1, V1, V3);
            nir_bin(f, NIR_GE, V5, V1, V4); nir_jnz(f, V5, ready);
            nir_mov(f, V1, V4); nir_jmp(f, ready);
            nir_label(f, nonnegative);
            nir_bin(f, NIR_LE, V5, V1, V3); nir_jnz(f, V5, ready);
            nir_mov(f, V1, V3);
            nir_label(f, ready);
            nir_st_loc(f, bound, V1);
        }
        nir_ld_loc(f, V2, 2); nir_ld_loc(f, V1, 1);
        nir_bin(f, NIR_GE, V6, V2, V1); nir_jnz(f, V6, L3);
        nir_mov(f, V2, V1);
        nir_label(f, L3);
        nir_bin(f, NIR_SUB, V4, V2, V1);
        rt_call1(f, m, NRT_ARR_NEW, V0, V4); nir_st_loc(f, s_res, V0);
        nir_ld_loc(f, V1, 1); nir_st_loc(f, s_i, V1);
        nir_label(f, L_loop);
        nir_ld_loc(f, V1, s_i); nir_ld_loc(f, V2, 2);
        nir_bin(f, NIR_LT, V4, V1, V2); nir_jz(f, V4, L_end);
        nir_ld_loc(f, V0, 0);
        load_array_tag(f);
        nir_ld64(f, V3, V0, NIR_ARR_DATA);
        nir_imm(f, V4, 3); nir_bin(f, NIR_SHL, V1, V1, V4);
        nir_bin(f, NIR_ADD, V3, V3, V1);
        nir_ld64(f, V3, V3, 0);
        nir_ld_loc(f, V0, s_res); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V3, V2);
        nir_ld_loc(f, V1, s_i); nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V1, V1, V5); nir_st_loc(f, s_i, V1);
        nir_jmp(f, L_loop);
        nir_label(f, L_end);
        nir_ld_loc(f, V0, s_res); nir_ret(f, V0);
    }
    /* ARR_REMOVE(arr, idx) -> removed val */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_REMOVE]];
        int s_val = nir_new_local(f);
        int L_pos = nir_new_label(f), L_end = nir_new_label(f);
        nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
        rt_call2(f, m, NRT_ARR_GET, V2, V0, V1); nir_st_loc(f, s_val, V2);
        /* GET validated the original index. Recover it from its argument
           slot, then normalize once before shifting the remaining slots. */
        nir_ld_loc(f, V0, 0); nir_ld64(f, V2, V0, NIR_ARR_COUNT);
        nir_ld_loc(f, V1, 1); nir_imm(f, V3, 0);
        nir_bin(f, NIR_GE, V4, V1, V3); nir_jnz(f, V4, L_pos);
        nir_bin(f, NIR_ADD, V1, V1, V2); nir_st_loc(f, 1, V1);
        nir_label(f, L_pos);
        nir_imm(f, V3, 1); nir_bin(f, NIR_SUB, V2, V2, V3);
        nir_st64(f, V0, NIR_ARR_COUNT, V2);
        nir_bin(f, NIR_EQ, V4, V1, V2); nir_jnz(f, V4, L_end);
        /* NRT_MEMCPY copies forward. For both values and optional tags
           the destination starts exactly one slot before the source. */
        for (int tags = 0; tags <= 1; tags++) {
            nir_ld_loc(f, V0, 0); nir_ld_loc(f, V1, 1);
            nir_ld64(f, V2, V0, NIR_ARR_COUNT);
            nir_bin(f, NIR_SUB, V2, V2, V1);
            if (tags) {
                nir_ld32u(f, V0, V0, NIR_ARR_TAG);
                nir_imm(f, V3, NIR_BSS_HEAP_OFF);
                nir_bin(f, NIR_ULT, V4, V0, V3); nir_jnz(f, V4, L_end);
                nir_bss(f, V3, 0);
                nir_bin(f, NIR_ADD, V0, V0, V3);
            } else {
                nir_ld64(f, V0, V0, NIR_ARR_DATA);
                nir_imm(f, V3, 3);
                nir_bin(f, NIR_SHL, V1, V1, V3);
                nir_bin(f, NIR_SHL, V2, V2, V3);
            }
            nir_bin(f, NIR_ADD, V0, V0, V1);
            nir_imm(f, V3, tags ? 1 : 8);
            nir_bin(f, NIR_ADD, V1, V0, V3);
            rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
        }
        nir_label(f, L_end);
        nir_ld_loc(f, V0, s_val); nir_ret(f, V0);
    }
    /* ARR_CLEAR(arr) -> 0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARR_CLEAR]];
        nir_ld_loc(f, V0, 0);
        nir_imm(f, V1, 0);
        nir_st64(f, V0, NIR_ARR_COUNT, V1);
        nir_ret(f, V1);
    }
}

/* Private to the three formatters below. The cursor is the terminator of
   the result at the top of the arena. A piece either precedes the result
   (input strings and literals) or is the last temporary made by VAL_STR.
   In the latter case copying forward moves it down safely, even if source
   and destination overlap. No other live allocation can follow the cursor. */
static void build_format_append(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_FORMAT_APPEND]];
    int copy = nir_new_label(f), finish = nir_new_label(f), oom = nir_new_label(f);
    int clear = nir_new_label(f), done = nir_new_label(f);
    nir_ld_loc(f, V0, 0); /* output cursor */
    nir_ld_loc(f, V1, 1); /* string to append */
    nir_bss(f, V2, NIR_BSS_SIZE);
    nir_imm(f, V3, 1);
    nir_label(f, copy);
    /* Check the terminator too. An exact fit is valid. */
    nir_bin(f, NIR_ULT, V4, V0, V2);
    nir_jz(f, V4, oom);
    nir_ld8u(f, V4, V1, 0);
    nir_st8(f, V0, 0, V4);
    nir_jz(f, V4, finish);
    nir_bin(f, NIR_ADD, V0, V0, V3);
    nir_bin(f, NIR_ADD, V1, V1, V3);
    nir_jmp(f, copy);

    /* Align the first free byte after the terminator. Restore zero-filled
       storage if a numeric or nested conversion occupied more space. */
    nir_label(f, finish);
    nir_bss(f, V1, NIR_BSS_HEAP_PTR);
    nir_ld64(f, V2, V1, 0);
    nir_imm(f, V3, 8);
    nir_bin(f, NIR_ADD, V4, V0, V3);
    nir_imm(f, V5, ~7LL);
    nir_bin(f, NIR_AND, V4, V4, V5);
    nir_st64(f, V1, 0, V4);
    nir_imm(f, V6, 0);
    nir_label(f, clear);
    nir_bin(f, NIR_ULT, V5, V4, V2);
    nir_jz(f, V5, done);
    nir_st64(f, V4, 0, V6);
    nir_bin(f, NIR_ADD, V4, V4, V3);
    nir_jmp(f, clear);
    nir_label(f, done);
    nir_ret(f, V0);

    nir_label(f, oom);
    nir_rodata(f, V0, nir_intern_str(m, "RuntimeError: out of memory\n"));
    rt_call1(f, m, NRT_DIE, V0, V0);
    nir_ret(f, V0);
}

/* V1 holds the next piece. Only a call to VAL_STR may allocate between appends. */
static void format_piece(NirModule *m, NirFunc *f, int cursor) {
    nir_ld_loc(f, V0, cursor);
    rt_call2(f, m, NRT_FORMAT_APPEND, V0, V0, V1);
    nir_st_loc(f, cursor, V0);
}

/* JOIN(array, separator), ARR_STR(array) and OBJ_STR(object)
   produce a single contiguous result without rebuilding previous prefixes. */
static void build_format(NirModule *m, NirRtId id) {
    NirFunc *f = &m->funcs[m->rt_id[id]];
    int join = id == NRT_JOIN, object = id == NRT_OBJ_STR;
    int start = nir_new_local(f), cursor = nir_new_local(f), count = nir_new_local(f);
    int index = nir_new_local(f), entry = object ? nir_new_local(f) : -1;
    int nonempty = nir_new_label(f), loop = nir_new_label(f);
    int value = nir_new_label(f), done = nir_new_label(f);

    nir_ld_loc(f, V0, 0);
    nir_ld64(f, V1, V0, object ? NIR_OBJ_COUNT : NIR_ARR_COUNT);
    nir_st_loc(f, count, V1);
    nir_jnz(f, V1, nonempty);
    nir_rodata(f, V0, nir_intern_str(m, join ? "" : object ? "{}" : "[]"));
    nir_ret(f, V0);

    nir_label(f, nonempty);
    nir_imm(f, V0, 0);
    nir_st_loc(f, index, V0);
    rt_call1(f, m, NRT_ALLOC, V0, V0); /* obtain the aligned arena cursor */
    nir_st_loc(f, start, V0);
    nir_st_loc(f, cursor, V0);
    if (!join) {
        nir_rodata(f, V1, nir_intern_str(m, object ? "{" : "["));
        format_piece(m, f, cursor);
    }

    nir_label(f, loop);
    nir_ld_loc(f, V0, index);
    nir_ld_loc(f, V1, count);
    nir_bin(f, NIR_LT, V2, V0, V1);
    nir_jz(f, V2, done);
    nir_jz(f, V0, value);
    if (join) nir_ld_loc(f, V1, 1);
    else nir_rodata(f, V1, nir_intern_str(m, ", "));
    format_piece(m, f, cursor);

    nir_label(f, value);
    nir_ld_loc(f, V0, 0);
    nir_ld_loc(f, V1, index);
    if (!object) load_array_tag(f);
    nir_ld64(f, V0, V0, object ? NIR_OBJ_DATA : NIR_ARR_DATA);
    nir_imm(f, V3, object ? NIR_OBJ_ENT_SIZE : 8);
    nir_bin(f, NIR_MUL, V1, V1, V3);
    nir_bin(f, NIR_ADD, V0, V0, V1);
    if (object) {
        nir_st_loc(f, entry, V0);
        nir_ld64(f, V1, V0, NIR_OBJ_ENT_KEY);
        format_piece(m, f, cursor);
        nir_rodata(f, V1, nir_intern_str(m, ": "));
        format_piece(m, f, cursor);
        nir_ld_loc(f, V2, entry);
        nir_ld64(f, V0, V2, NIR_OBJ_ENT_VAL);
        nir_ld64(f, V1, V2, NIR_OBJ_ENT_TAG);
    } else {
        nir_ld64(f, V0, V0, 0);
        nir_mov(f, V1, V2);
    }
    rt_call2(f, m, NRT_VAL_STR, V1, V0, V1);
    format_piece(m, f, cursor);
    nir_ld_loc(f, V0, index);
    nir_imm(f, V1, 1);
    nir_bin(f, NIR_ADD, V0, V0, V1);
    nir_st_loc(f, index, V0);
    nir_jmp(f, loop);

    nir_label(f, done);
    if (!join) {
        nir_rodata(f, V1, nir_intern_str(m, object ? "}" : "]"));
        format_piece(m, f, cursor);
    }
    nir_ld_loc(f, V0, start);
    nir_ret(f, V0);
}

/* SPLIT(s, delim) -> Arr* of strings */
static void build_split(NirModule *m) {
    NirFunc *f = &m->funcs[m->rt_id[NRT_SPLIT]];
    int s_arr = nir_new_local(f), s_cur = nir_new_local(f), s_dl = nir_new_local(f), s_idx = nir_new_local(f);
    int L_loop = nir_new_label(f), L_done = nir_new_label(f), L_chars = nir_new_label(f), L_cloop = nir_new_label(f);
    nir_imm(f, V0, 8); rt_call1(f, m, NRT_ARR_NEW, V0, V0); nir_st_loc(f, s_arr, V0);
    nir_ld_loc(f, V0, 1); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_dl, V0);
    nir_jz(f, V0, L_chars);

    nir_ld_loc(f, V0, 0); nir_st_loc(f, s_cur, V0);
    nir_label(f, L_loop);
    nir_ld_loc(f, V0, s_cur); nir_ld_loc(f, V1, 1);
    rt_call2(f, m, NRT_FIND, V0, V0, V1); nir_st_loc(f, s_idx, V0);
    nir_imm(f, V1, 0); nir_bin(f, NIR_LT, V2, V0, V1); nir_jnz(f, V2, L_done);
    nir_ld_loc(f, V0, s_cur); nir_imm(f, V1, 0); nir_ld_loc(f, V2, s_idx);
    rt_call3(f, m, NRT_SUBSTR, V1, V0, V1, V2);
    nir_ld_loc(f, V0, s_arr); nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_cur); nir_ld_loc(f, V1, s_idx); nir_ld_loc(f, V2, s_dl);
    nir_bin(f, NIR_ADD, V1, V1, V2); nir_bin(f, NIR_ADD, V0, V0, V1);
    nir_st_loc(f, s_cur, V0);
    nir_jmp(f, L_loop);

    nir_label(f, L_done);
    nir_ld_loc(f, V0, s_arr); nir_ld_loc(f, V1, s_cur);
    nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);

    /* Empty delim: split into 1-char strings */
    nir_label(f, L_chars);
    nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V0, V0); nir_st_loc(f, s_dl, V0);
    nir_imm(f, V0, 0); nir_st_loc(f, s_idx, V0);
    int L_cend = nir_new_label(f);
    nir_label(f, L_cloop);
    nir_ld_loc(f, V0, s_idx); nir_ld_loc(f, V1, s_dl);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_cend);
    nir_ld_loc(f, V1, 0); nir_bin(f, NIR_ADD, V1, V1, V0);
    nir_ld8u(f, V2, V1, 0);
    nir_byte_string(m, f, V1, V2);
    nir_ld_loc(f, V0, s_arr); nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V1, V2);
    nir_ld_loc(f, V0, s_idx); nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1); nir_st_loc(f, s_idx, V0);
    nir_jmp(f, L_cloop);
    nir_label(f, L_cend);
    nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);
}

/* ------------------------------------------------------------------------
   Objects (key -> (val, tag) entries)
   ------------------------------------------------------------------------ */
/* Preserve the runtime value tag when formatting a dynamic field. */
void nir_build_obj_get(NirModule *m, int id, int format) {
    NirFunc *f = &m->funcs[id];
    int s_i = nir_new_local(f), s_ent = nir_new_local(f);
    int L_loop = nir_new_label(f), L_miss = nir_new_label(f);
    nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
    nir_label(f, L_loop);
    nir_ld_loc(f, V0, 0); nir_jz(f, V0, L_miss);
    nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
    nir_ld_loc(f, V2, s_i);
    nir_bin(f, NIR_LT, V3, V2, V1); nir_jz(f, V3, L_miss);
    nir_ld64(f, V4, V0, NIR_OBJ_DATA);
    nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V2, V5);
    nir_bin(f, NIR_ADD, V4, V4, V5); nir_st_loc(f, s_ent, V4);
    nir_ld64(f, V0, V4, NIR_OBJ_ENT_KEY); nir_ld_loc(f, V1, 1);
    int L_hit = nir_new_label(f), L_next = nir_new_label(f);
    nir_bin(f, NIR_EQ, V2, V0, V1);
    nir_jnz(f, V2, L_hit);
    rt_call2(f, m, NRT_STRCMP, V0, V0, V1);
    nir_jnz(f, V0, L_next);
    nir_label(f, L_hit);
    nir_ld_loc(f, V4, s_ent); nir_ld64(f, V0, V4, NIR_OBJ_ENT_VAL);
    if (format) {
        nir_ld64(f, V1, V4, NIR_OBJ_ENT_TAG);
        rt_call2(f, m, NRT_VAL_STR, V0, V0, V1);
    }
    nir_ret(f, V0);
    nir_label(f, L_next);
    nir_ld_loc(f, V2, s_i); nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3); nir_st_loc(f, s_i, V2);
    nir_jmp(f, L_loop);
    nir_label(f, L_miss);
    if (format) nir_rodata(f, V0, nir_intern_str(m, "null"));
    else nir_imm(f, V0, 0);
    nir_ret(f, V0);
}

static void build_objects(NirModule *m) {
    /* OBJ_NEW() -> Obj* */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_OBJ_NEW]];
        int s_hdr = nir_new_local(f);
        nir_imm(f, V0, NIR_OBJ_HDR_SIZE); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_hdr, V0);
        nir_imm(f, V1, 8 * NIR_OBJ_ENT_SIZE); rt_call1(f, m, NRT_ALLOC, V1, V1);
        nir_ld_loc(f, V0, s_hdr);
        nir_st64(f, V0, NIR_OBJ_DATA, V1);
        nir_imm(f, V2, 0); nir_st64(f, V0, NIR_OBJ_COUNT, V2);
        nir_imm(f, V2, 8); nir_st64(f, V0, NIR_OBJ_CAP, V2);
        nir_ret(f, V0);
    }
    /* OBJ_SET(obj, key, val, tag) -> val */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_OBJ_SET]];
        int s_i = nir_new_local(f), s_ent = nir_new_local(f), s_ncap = nir_new_local(f), s_ndata = nir_new_local(f);
        int L_loop = nir_new_label(f), L_notfound = nir_new_label(f), L_fit = nir_new_label(f);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, 0); nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld_loc(f, V2, s_i);
        nir_bin(f, NIR_LT, V3, V2, V1); nir_jz(f, V3, L_notfound);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V2, V5);
        nir_bin(f, NIR_ADD, V4, V4, V5); nir_st_loc(f, s_ent, V4);
        nir_ld64(f, V0, V4, NIR_OBJ_ENT_KEY); nir_ld_loc(f, V1, 1);
        int L_hit = nir_new_label(f), L_next = nir_new_label(f);
        nir_bin(f, NIR_EQ, V2, V0, V1);
        nir_jnz(f, V2, L_hit);
        rt_call2(f, m, NRT_STRCMP, V0, V0, V1);
        nir_jnz(f, V0, L_next);
        nir_label(f, L_hit);
        nir_ld_loc(f, V4, s_ent);
        nir_ld_loc(f, V0, 2); nir_st64(f, V4, NIR_OBJ_ENT_VAL, V0);
        nir_ld_loc(f, V1, 3); nir_st64(f, V4, NIR_OBJ_ENT_TAG, V1);
        nir_ret(f, V0);
        nir_label(f, L_next);
        nir_ld_loc(f, V2, s_i); nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3); nir_st_loc(f, s_i, V2);
        nir_jmp(f, L_loop);

        nir_label(f, L_notfound);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld64(f, V2, V0, NIR_OBJ_CAP);
        nir_bin(f, NIR_LT, V3, V1, V2); nir_jnz(f, V3, L_fit);
        nir_imm(f, V3, 1); nir_bin(f, NIR_SHL, V2, V2, V3);
        int L_nz = nir_new_label(f); nir_jnz(f, V2, L_nz); nir_imm(f, V2, 8); nir_label(f, L_nz);
        nir_st_loc(f, s_ncap, V2);
        nir_imm(f, V3, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V2, V2, V3);
        rt_call1(f, m, NRT_ALLOC, V2, V2); nir_st_loc(f, s_ndata, V2);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_OBJ_DATA);
        nir_ld64(f, V3, V0, NIR_OBJ_COUNT);
        nir_imm(f, V4, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V3, V3, V4);
        rt_call3(f, m, NRT_MEMCPY, V0, V2, V1, V3);
        nir_ld_loc(f, V0, 0);
        nir_ld_loc(f, V2, s_ndata); nir_st64(f, V0, NIR_OBJ_DATA, V2);
        nir_ld_loc(f, V2, s_ncap);  nir_st64(f, V0, NIR_OBJ_CAP, V2);

        nir_label(f, L_fit);
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V1, V5);
        nir_bin(f, NIR_ADD, V4, V4, V5);
        nir_ld_loc(f, V2, 1); nir_st64(f, V4, NIR_OBJ_ENT_KEY, V2);
        nir_ld_loc(f, V2, 2); nir_st64(f, V4, NIR_OBJ_ENT_VAL, V2);
        nir_ld_loc(f, V3, 3); nir_st64(f, V4, NIR_OBJ_ENT_TAG, V3);
        nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V1, V1, V5);
        nir_st64(f, V0, NIR_OBJ_COUNT, V1);
        nir_ret(f, V2);
    }
    nir_build_obj_get(m, m->rt_id[NRT_OBJ_GET], 0);
    /* OBJ_HAS(obj, key) -> 0|1 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_OBJ_HAS]];
        int s_i = nir_new_local(f);
        int L_loop = nir_new_label(f), L_miss = nir_new_label(f);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, 0); nir_jz(f, V0, L_miss);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld_loc(f, V2, s_i);
        nir_bin(f, NIR_LT, V3, V2, V1); nir_jz(f, V3, L_miss);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V2, V5);
        nir_bin(f, NIR_ADD, V4, V4, V5);
        nir_ld64(f, V0, V4, NIR_OBJ_ENT_KEY); nir_ld_loc(f, V1, 1);
        int L_hit = nir_new_label(f), L_next = nir_new_label(f);
        nir_bin(f, NIR_EQ, V2, V0, V1);
        nir_jnz(f, V2, L_hit);
        rt_call2(f, m, NRT_STRCMP, V0, V0, V1);
        nir_jnz(f, V0, L_next);
        nir_label(f, L_hit);
        nir_imm(f, V0, 1); nir_ret(f, V0);
        nir_label(f, L_next);
        nir_ld_loc(f, V2, s_i); nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3); nir_st_loc(f, s_i, V2);
        nir_jmp(f, L_loop);
        nir_label(f, L_miss);
        nir_imm(f, V0, 0); nir_ret(f, V0);
    }
    /* OBJ_KEYS(obj) -> Arr* of key strings */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_OBJ_KEYS]];
        int s_arr = nir_new_local(f), s_i = nir_new_local(f);
        int L_loop = nir_new_label(f), L_end = nir_new_label(f);
        nir_imm(f, V0, 8); rt_call1(f, m, NRT_ARR_NEW, V0, V0); nir_st_loc(f, s_arr, V0);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, 0); nir_jz(f, V0, L_end);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld_loc(f, V2, s_i);
        nir_bin(f, NIR_LT, V3, V2, V1); nir_jz(f, V3, L_end);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V2, V5);
        nir_bin(f, NIR_ADD, V4, V4, V5);
        nir_ld64(f, V1, V4, NIR_OBJ_ENT_KEY);
        nir_ld_loc(f, V0, s_arr); nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V1, V2);
        nir_ld_loc(f, V2, s_i); nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3); nir_st_loc(f, s_i, V2);
        nir_jmp(f, L_loop);
        nir_label(f, L_end);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);
    }
    /* OBJ_DELETE(obj, key) -> 0|1 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_OBJ_DELETE]];
        int s_i = nir_new_local(f);
        int L_loop = nir_new_label(f), L_miss = nir_new_label(f);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, 0); nir_jz(f, V0, L_miss);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_ld_loc(f, V2, s_i);
        nir_bin(f, NIR_LT, V3, V2, V1); nir_jz(f, V3, L_miss);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE); nir_bin(f, NIR_MUL, V5, V2, V5);
        nir_bin(f, NIR_ADD, V4, V4, V5);
        nir_ld64(f, V0, V4, NIR_OBJ_ENT_KEY); nir_ld_loc(f, V1, 1);
        rt_call2(f, m, NRT_STRCMP, V0, V0, V1);
        int L_next = nir_new_label(f);
        nir_jnz(f, V0, L_next);
        /* swap with last entry & decrement count */
        nir_ld_loc(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_OBJ_COUNT);
        nir_imm(f, V3, 1); nir_bin(f, NIR_SUB, V1, V1, V3);
        nir_st64(f, V0, NIR_OBJ_COUNT, V1);
        nir_ld64(f, V4, V0, NIR_OBJ_DATA);
        nir_ld_loc(f, V2, s_i);
        nir_imm(f, V5, NIR_OBJ_ENT_SIZE);
        nir_bin(f, NIR_MUL, V3, V2, V5); nir_bin(f, NIR_ADD, V3, V4, V3); /* dst */
        nir_bin(f, NIR_MUL, V6, V1, V5); nir_bin(f, NIR_ADD, V6, V4, V6); /* last */
        nir_ld64(f, V0, V6, 0);  nir_st64(f, V3, 0, V0);
        nir_ld64(f, V0, V6, 8);  nir_st64(f, V3, 8, V0);
        nir_ld64(f, V0, V6, 16); nir_st64(f, V3, 16, V0);
        nir_imm(f, V0, 1); nir_ret(f, V0);
        nir_label(f, L_next);
        nir_ld_loc(f, V2, s_i); nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3); nir_st_loc(f, s_i, V2);
        nir_jmp(f, L_loop);
        nir_label(f, L_miss);
        nir_imm(f, V0, 0); nir_ret(f, V0);
    }
}

/* ------------------------------------------------------------------------
   File I/O builtins (portable Linux openat/read/write/close/mkdirat/unlinkat/renameat/fchmodat)
   ------------------------------------------------------------------------ */
static void build_fs(NirModule *m) {
    /* READ_FILE(path) -> string */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_READ_FILE]];
        int s_fd = nir_new_local(f), s_buf = nir_new_local(f), s_len = nir_new_local(f), s_cap = nir_new_local(f);
        int L_ok = nir_new_label(f), L_loop = nir_new_label(f), L_done = nir_new_label(f), L_fit = nir_new_label(f);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_rodata(f, V0, nir_intern_str(m, "")); nir_ret(f, V0);
        nir_label(f, L_ok);
        nir_imm(f, V0, 4096); nir_st_loc(f, s_cap, V0);
        rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_buf, V0);
        nir_imm(f, V0, 0); nir_st_loc(f, s_len, V0);

        nir_label(f, L_loop);
        nir_ld_loc(f, V0, s_len); nir_imm(f, V1, 4096); nir_bin(f, NIR_ADD, V2, V0, V1);
        nir_ld_loc(f, V3, s_cap); nir_bin(f, NIR_LT, V4, V2, V3); nir_jnz(f, V4, L_fit);
        nir_imm(f, V4, 1); nir_bin(f, NIR_SHL, V3, V3, V4); nir_st_loc(f, s_cap, V3);
        rt_call1(f, m, NRT_ALLOC, V2, V3);
        nir_ld_loc(f, V1, s_buf); nir_ld_loc(f, V0, s_len);
        rt_call3(f, m, NRT_MEMCPY, V2, V2, V1, V0);
        nir_st_loc(f, s_buf, V2);
        nir_label(f, L_fit);
        nir_ld_loc(f, V0, s_fd);
        nir_ld_loc(f, V1, s_buf); nir_ld_loc(f, V2, s_len); nir_bin(f, NIR_ADD, V1, V1, V2);
        nir_imm(f, V2, 4095);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_READ, 3);
        nir_imm(f, V1, 0); nir_bin(f, NIR_LE, V2, V0, V1); nir_jnz(f, V2, L_done);
        nir_ld_loc(f, V1, s_len); nir_bin(f, NIR_ADD, V1, V1, V0); nir_st_loc(f, s_len, V1);
        nir_jmp(f, L_loop);

        nir_label(f, L_done);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(f, V0, s_buf); nir_ld_loc(f, V1, s_len);
        nir_bin(f, NIR_ADD, V2, V0, V1); nir_imm(f, V3, 0); nir_st8(f, V2, 0, V3);
        nir_ret(f, V0);
    }
    /* WRITE_FILE(path, content) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_WRITE_FILE]];
        int s_fd = nir_new_local(f);
        int L_ok = nir_new_label(f);
        /* O_WRONLY|O_CREAT|O_TRUNC = 1|64|512 = 577 */
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 577); nir_imm(f, V3, 0644);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_imm(f, V0, 0); nir_ret(f, V0);
        nir_label(f, L_ok);
        nir_ld_loc(f, V1, 1); rt_call1(f, m, NRT_STRLEN, V2, V1);
        nir_ld_loc(f, V0, s_fd); nir_ld_loc(f, V1, 1);
        rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_imm(f, V0, 1); nir_ret(f, V0);
    }
    /* FILE_EXISTS(path) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_FILE_EXISTS]];
        int L_no = nir_new_label(f);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_imm(f, V1, 0); nir_bin(f, NIR_LT, V2, V0, V1); nir_jnz(f, V2, L_no);
        nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_imm(f, V0, 1); nir_ret(f, V0);
        nir_label(f, L_no);
        nir_imm(f, V0, 0); nir_ret(f, V0);
    }
    /* MKDIR(path) -> 1|0 (creates parent directories recursively like mkdir -p) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_MKDIR]];
        int s_len = nir_new_local(f), s_buf = nir_new_local(f), s_i = nir_new_local(f);
        int L_loop = nir_new_label(f), L_skip = nir_new_label(f), L_last = nir_new_label(f);
        nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V1, V0); nir_st_loc(f, s_len, V1);
        nir_imm(f, V2, 1); nir_bin(f, NIR_ADD, V2, V1, V2);
        rt_call1(f, m, NRT_ALLOC, V0, V2); nir_st_loc(f, s_buf, V0);
        nir_ld_loc(f, V1, 0); nir_ld_loc(f, V2, s_len);
        nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3);
        rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);

        nir_imm(f, V0, 1); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, s_i); nir_ld_loc(f, V1, s_len);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_last);
        nir_ld_loc(f, V3, s_buf); nir_bin(f, NIR_ADD, V3, V3, V0);
        nir_ld8u(f, V4, V3, 0); nir_imm(f, V5, '/');
        nir_bin(f, NIR_NE, V6, V4, V5); nir_jnz(f, V6, L_skip);
        nir_imm(f, V5, 0); nir_st8(f, V3, 0, V5);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, s_buf); nir_imm(f, V2, 0755);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_MKDIRAT, 3);
        nir_ld_loc(f, V3, s_buf); nir_ld_loc(f, V0, s_i); nir_bin(f, NIR_ADD, V3, V3, V0);
        nir_imm(f, V5, '/'); nir_st8(f, V3, 0, V5);
        nir_label(f, L_skip);
        nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1);
        nir_st_loc(f, s_i, V0);
        nir_jmp(f, L_loop);

        nir_label(f, L_last);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, s_buf); nir_imm(f, V2, 0755);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_MKDIRAT, 3);
        /* succeed on 0 or -EEXIST (-17) */
        int L_ok = nir_new_label(f);
        nir_jz(f, V0, L_ok);
        nir_imm(f, V1, -17); nir_bin(f, NIR_EQ, V0, V0, V1); nir_ret(f, V0);
        nir_label(f, L_ok);
        nir_imm(f, V0, 1); nir_ret(f, V0);
    }
    /* REMOVE(path) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_REMOVE]];
        int L_ok = nir_new_label(f);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_UNLINKAT, 3);
        nir_jz(f, V0, L_ok);
        /* retry with AT_REMOVEDIR (0x200) */
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0x200);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_UNLINKAT, 3);
        nir_label(f, L_ok);
        nir_imm(f, V1, 0); nir_bin(f, NIR_EQ, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* RENAME(old, new) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_RENAME]];
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, -100); nir_ld_loc(f, V3, 1);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_RENAMEAT, 4);
        nir_imm(f, V1, 0); nir_bin(f, NIR_EQ, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* CHMOD(path, mode) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_CHMOD]];
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_ld_loc(f, V2, 1); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_FCHMODAT, 4);
        nir_imm(f, V1, 0); nir_bin(f, NIR_EQ, V0, V0, V1);
        nir_ret(f, V0);
    }
    /* APPEND_FILE(path, content) -> 1|0 */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_APPEND_FILE]];
        int s_fd = nir_new_local(f);
        int L_ok = nir_new_label(f);
        /* O_WRONLY|O_CREAT|O_APPEND = 1|64|1024 = 1089 */
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 1089); nir_imm(f, V3, 0644);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_imm(f, V0, 0); nir_ret(f, V0);
        nir_label(f, L_ok);
        nir_ld_loc(f, V1, 1); rt_call1(f, m, NRT_STRLEN, V2, V1);
        nir_ld_loc(f, V0, s_fd); nir_ld_loc(f, V1, 1);
        rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_imm(f, V0, 1); nir_ret(f, V0);
    }
    /* IS_DIR(path) -> 1|0 (open + getdents64 probe works across all 5 ABIs) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_IS_DIR]];
        int s_fd = nir_new_local(f), s_res = nir_new_local(f);
        int L_ok = nir_new_label(f);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_imm(f, V0, 0); nir_ret(f, V0);
        nir_label(f, L_ok);
        nir_ld_loc(f, V0, s_fd);
        nir_bss(f, V1, NIR_BSS_SCRATCH);
        nir_imm(f, V2, 512);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_GETDENTS64, 3);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V0, V0, V1);
        nir_st_loc(f, s_res, V0);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(f, V0, s_res); nir_ret(f, V0);
    }
    /* LIST_DIR(path) -> string[] (skips "." and "..") */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_LIST_DIR]];
        int s_arr = nir_new_local(f), s_fd = nir_new_local(f), s_buf = nir_new_local(f);
        int s_n = nir_new_local(f), s_pos = nir_new_local(f), s_reclen = nir_new_local(f);
        int s_name = nir_new_local(f), s_len = nir_new_local(f), s_copy = nir_new_local(f);
        int L_ok = nir_new_label(f), L_outer = nir_new_label(f), L_done = nir_new_label(f);
        int L_inner = nir_new_label(f), L_next = nir_new_label(f), L_add = nir_new_label(f);
        int L_chk_dotdot = nir_new_label(f);

        nir_imm(f, V0, 8); rt_call1(f, m, NRT_ARR_NEW, V0, V0); nir_st_loc(f, s_arr, V0);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);

        nir_label(f, L_ok);
        nir_imm(f, V0, 4096); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_buf, V0);

        nir_label(f, L_outer);
        nir_ld_loc(f, V0, s_fd); nir_ld_loc(f, V1, s_buf); nir_imm(f, V2, 4096);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_GETDENTS64, 3);
        nir_st_loc(f, s_n, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_LE, V2, V0, V1); nir_jnz(f, V2, L_done);
        nir_imm(f, V0, 0); nir_st_loc(f, s_pos, V0);

        nir_label(f, L_inner);
        nir_ld_loc(f, V0, s_pos); nir_ld_loc(f, V1, s_n);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_outer);
        nir_ld_loc(f, V3, s_buf); nir_bin(f, NIR_ADD, V3, V3, V0); /* dirent* */
        /* d_reclen is uint16 LE at offset 16 */
        nir_ld8u(f, V4, V3, 16);
        nir_ld8u(f, V5, V3, 17);
        nir_imm(f, V6, 8); nir_bin(f, NIR_SHL, V5, V5, V6);
        nir_bin(f, NIR_OR, V4, V4, V5);
        nir_st_loc(f, s_reclen, V4);
        /* d_name at offset 19 */
        nir_imm(f, V5, 19); nir_bin(f, NIR_ADD, V5, V3, V5);
        nir_st_loc(f, s_name, V5);

        /* skip "." and ".." */
        nir_ld8u(f, V6, V5, 0); nir_imm(f, V7, '.');
        nir_bin(f, NIR_NE, V0, V6, V7); nir_jnz(f, V0, L_add);
        nir_ld8u(f, V6, V5, 1);
        nir_jz(f, V6, L_next);
        nir_label(f, L_chk_dotdot);
        nir_bin(f, NIR_NE, V0, V6, V7); nir_jnz(f, V0, L_add);
        nir_ld8u(f, V6, V5, 2);
        nir_jz(f, V6, L_next);

        nir_label(f, L_add);
        nir_ld_loc(f, V0, s_name); rt_call1(f, m, NRT_STRLEN, V1, V0);
        nir_st_loc(f, s_len, V1);
        nir_imm(f, V2, 1); nir_bin(f, NIR_ADD, V2, V1, V2);
        rt_call1(f, m, NRT_ALLOC, V0, V2); nir_st_loc(f, s_copy, V0);
        nir_ld_loc(f, V1, s_name); nir_ld_loc(f, V2, s_len);
        nir_imm(f, V3, 1); nir_bin(f, NIR_ADD, V2, V2, V3);
        rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
        nir_ld_loc(f, V0, s_arr); nir_ld_loc(f, V1, s_copy);
        nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V1, V2);

        nir_label(f, L_next);
        nir_ld_loc(f, V0, s_pos); nir_ld_loc(f, V1, s_reclen);
        nir_bin(f, NIR_ADD, V0, V0, V1); nir_st_loc(f, s_pos, V0);
        nir_jmp(f, L_inner);

        nir_label(f, L_done);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);
    }
    /* READ_BYTES(path) -> int[] */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_READ_BYTES]];
        int s_arr = nir_new_local(f), s_fd = nir_new_local(f), s_buf = nir_new_local(f);
        int s_n = nir_new_local(f), s_i = nir_new_local(f);
        int L_ok = nir_new_label(f), L_outer = nir_new_label(f), L_inner = nir_new_label(f);
        int L_done = nir_new_label(f);
        nir_imm(f, V0, 8); rt_call1(f, m, NRT_ARR_NEW, V0, V0); nir_st_loc(f, s_arr, V0);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 0); nir_imm(f, V3, 0);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);

        nir_label(f, L_ok);
        nir_imm(f, V0, 4096); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_buf, V0);
        nir_label(f, L_outer);
        nir_ld_loc(f, V0, s_fd); nir_ld_loc(f, V1, s_buf); nir_imm(f, V2, 4096);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2);
        nir_sys(f, V0, NIR_SYS_READ, 3);
        nir_st_loc(f, s_n, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_LE, V2, V0, V1); nir_jnz(f, V2, L_done);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_inner);
        nir_ld_loc(f, V0, s_i); nir_ld_loc(f, V1, s_n);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_outer);
        nir_ld_loc(f, V3, s_buf); nir_bin(f, NIR_ADD, V3, V3, V0);
        nir_ld8u(f, V4, V3, 0);
        nir_ld_loc(f, V5, s_arr);
        nir_imm(f, V2, NIR_TAG_INT); rt_call3(f, m, NRT_ARR_PUSH, V5, V5, V4, V2);
        nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1);
        nir_st_loc(f, s_i, V0);
        nir_jmp(f, L_inner);

        nir_label(f, L_done);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);
    }
    /* WRITE_BYTES(path, arr) -> bytes_written */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_WRITE_BYTES]];
        int s_fd = nir_new_local(f), s_cnt = nir_new_local(f), s_buf = nir_new_local(f);
        int s_i = nir_new_local(f);
        int L_ok = nir_new_label(f), L_loop = nir_new_label(f), L_wr = nir_new_label(f);
        nir_imm(f, V0, -100); nir_ld_loc(f, V1, 0); nir_imm(f, V2, 577); nir_imm(f, V3, 0644);
        nir_arg(f, 0, V0); nir_arg(f, 1, V1); nir_arg(f, 2, V2); nir_arg(f, 3, V3);
        nir_sys(f, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(f, s_fd, V0);
        nir_imm(f, V1, 0); nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_ok);
        nir_imm(f, V0, 0); nir_ret(f, V0);

        nir_label(f, L_ok);
        nir_ld_loc(f, V0, 1); nir_ld64(f, V1, V0, NIR_ARR_COUNT); nir_st_loc(f, s_cnt, V1);
        nir_imm(f, V2, 1); nir_bin(f, NIR_ADD, V2, V1, V2);
        rt_call1(f, m, NRT_ALLOC, V0, V2); nir_st_loc(f, s_buf, V0);
        nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
        nir_label(f, L_loop);
        nir_ld_loc(f, V0, s_i); nir_ld_loc(f, V1, s_cnt);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_wr);
        nir_ld_loc(f, V3, 1); rt_call2(f, m, NRT_ARR_GET, V4, V3, V0);
        nir_ld_loc(f, V0, s_i);
        nir_ld_loc(f, V5, s_buf); nir_bin(f, NIR_ADD, V5, V5, V0);
        nir_st8(f, V5, 0, V4);
        nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1); nir_st_loc(f, s_i, V0);
        nir_jmp(f, L_loop);

        nir_label(f, L_wr);
        nir_ld_loc(f, V0, s_fd); nir_ld_loc(f, V1, s_buf); nir_ld_loc(f, V2, s_cnt);
        rt_call3(f, m, NRT_WRITE_FD, V0, V0, V1, V2);
        nir_ld_loc(f, V0, s_fd); nir_arg(f, 0, V0); nir_sys(f, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(f, V0, s_cnt); nir_ret(f, V0);
    }
    /* ARGS() -> string[] (skips argv[0]; uses NIR_BSS_PTRSZ so argc=0,1 work cleanly) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ARGS]];
        int s_arr = nir_new_local(f), s_argc = nir_new_local(f), s_argv = nir_new_local(f);
        int s_ps = nir_new_local(f), s_i = nir_new_local(f);
        int L_loop = nir_new_label(f), L_p4 = nir_new_label(f), L_got = nir_new_label(f);
        int L_done = nir_new_label(f);
        nir_imm(f, V0, 8); rt_call1(f, m, NRT_ARR_NEW, V0, V0); nir_st_loc(f, s_arr, V0);
        nir_bss(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_BSS_ARGC);  nir_st_loc(f, s_argc, V1);
        nir_ld64(f, V2, V0, NIR_BSS_ARGV);  nir_st_loc(f, s_argv, V2);
        nir_ld64(f, V3, V0, NIR_BSS_PTRSZ); nir_st_loc(f, s_ps, V3);
        nir_imm(f, V4, 1); nir_st_loc(f, s_i, V4);

        nir_label(f, L_loop);
        nir_ld_loc(f, V0, s_i); nir_ld_loc(f, V1, s_argc);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_done);
        nir_ld_loc(f, V3, s_ps);
        nir_bin(f, NIR_MUL, V4, V0, V3);
        nir_ld_loc(f, V5, s_argv); nir_bin(f, NIR_ADD, V5, V5, V4);
        nir_imm(f, V6, 4); nir_bin(f, NIR_EQ, V7, V3, V6); nir_jnz(f, V7, L_p4);
        nir_ld64(f, V4, V5, 0); nir_jmp(f, L_got);
        nir_label(f, L_p4);
        nir_ld32u(f, V4, V5, 0);
        nir_label(f, L_got);
        nir_jz(f, V4, L_done);
        nir_ld_loc(f, V0, s_arr);
        nir_imm(f, V2, NIR_TAG_STRING); rt_call3(f, m, NRT_ARR_PUSH, V0, V0, V4, V2);
        nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1);
        nir_st_loc(f, s_i, V0);
        nir_jmp(f, L_loop);

        nir_label(f, L_done);
        nir_ld_loc(f, V0, s_arr); nir_ret(f, V0);
    }
    /* ENV(name) -> string (walks NIR_BSS_ENVP using NIR_BSS_PTRSZ) */
    {
        NirFunc *f = &m->funcs[m->rt_id[NRT_ENV]];
        int s_envp = nir_new_local(f), s_ps = nir_new_local(f), s_nlen = nir_new_local(f);
        int s_ent = nir_new_local(f), s_j = nir_new_local(f);
        int L_outer = nir_new_label(f), L_p4 = nir_new_label(f), L_got = nir_new_label(f);
        int L_cmp = nir_new_label(f), L_chk_eq = nir_new_label(f), L_next = nir_new_label(f);
        int L_miss = nir_new_label(f);

        nir_ld_loc(f, V0, 0); rt_call1(f, m, NRT_STRLEN, V1, V0); nir_st_loc(f, s_nlen, V1);
        nir_bss(f, V0, 0);
        nir_ld64(f, V1, V0, NIR_BSS_ENVP);  nir_st_loc(f, s_envp, V1);
        nir_ld64(f, V2, V0, NIR_BSS_PTRSZ); nir_st_loc(f, s_ps, V2);
        nir_jz(f, V1, L_miss);

        nir_label(f, L_outer);
        nir_ld_loc(f, V1, s_envp); nir_ld_loc(f, V2, s_ps);
        nir_imm(f, V3, 4); nir_bin(f, NIR_EQ, V4, V2, V3); nir_jnz(f, V4, L_p4);
        nir_ld64(f, V5, V1, 0); nir_jmp(f, L_got);
        nir_label(f, L_p4);
        nir_ld32u(f, V5, V1, 0);
        nir_label(f, L_got);
        nir_jz(f, V5, L_miss);
        nir_st_loc(f, s_ent, V5);

        nir_imm(f, V0, 0); nir_st_loc(f, s_j, V0);
        nir_label(f, L_cmp);
        nir_ld_loc(f, V0, s_j); nir_ld_loc(f, V1, s_nlen);
        nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_chk_eq);
        nir_ld_loc(f, V3, 0); nir_bin(f, NIR_ADD, V3, V3, V0); nir_ld8u(f, V4, V3, 0);
        nir_ld_loc(f, V5, s_ent); nir_bin(f, NIR_ADD, V5, V5, V0); nir_ld8u(f, V6, V5, 0);
        nir_bin(f, NIR_NE, V7, V4, V6); nir_jnz(f, V7, L_next);
        nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1); nir_st_loc(f, s_j, V0);
        nir_jmp(f, L_cmp);

        nir_label(f, L_chk_eq);
        nir_ld_loc(f, V5, s_ent); nir_ld_loc(f, V0, s_nlen);
        nir_bin(f, NIR_ADD, V5, V5, V0);
        nir_ld8u(f, V6, V5, 0);
        nir_imm(f, V7, '=');
        nir_bin(f, NIR_NE, V4, V6, V7); nir_jnz(f, V4, L_next);
        nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V5, V1);
        nir_ret(f, V0);

        nir_label(f, L_next);
        nir_ld_loc(f, V1, s_envp); nir_ld_loc(f, V2, s_ps);
        nir_bin(f, NIR_ADD, V1, V1, V2); nir_st_loc(f, s_envp, V1);
        nir_jmp(f, L_outer);

        nir_label(f, L_miss);
        nir_rodata(f, V0, nir_intern_str(m, ""));
        nir_ret(f, V0);
    }
}

/* ------------------------------------------------------------------------
   Full FIPS 180-4 SHA-256 in pure NIR (portable across all CPUs!)
   ------------------------------------------------------------------------ */
static void build_sha256(NirModule *m) {
    static const uint32_t K[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    static const uint32_t H0[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    int k_off   = nir_intern_bytes(m, K, sizeof(K));
    int h0_off  = nir_intern_bytes(m, H0, sizeof(H0));
    int hex_off = nir_intern_str(m, "0123456789abcdef");

    NirFunc *f = &m->funcs[m->rt_id[NRT_SHA256_BUF]];
    int s_len = nir_new_local(f), s_w = nir_new_local(f), s_H = nir_new_local(f);
    int s_pad = nir_new_local(f), s_nblk = nir_new_local(f), s_blk = nir_new_local(f);
    int s_i = nir_new_local(f), s_a = nir_new_local(f), s_b = nir_new_local(f), s_c = nir_new_local(f);
    int s_d = nir_new_local(f), s_e = nir_new_local(f), s_f = nir_new_local(f), s_g = nir_new_local(f);
    int s_h = nir_new_local(f), s_t1 = nir_new_local(f), s_out = nir_new_local(f);

    /* len passed as param 1 (binary-safe: allows embedded NUL bytes) */
    nir_ld_loc(f, V0, 1); nir_st_loc(f, s_len, V0);
    /* alloc W[64] (256B), H[8] (32B), pad (128B) */
    nir_imm(f, V0, 256); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_w, V0);
    nir_imm(f, V0, 32);  rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_H, V0);
    nir_imm(f, V0, 128); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_pad, V0);

    /* copy H0 -> H */
    nir_ld_loc(f, V0, s_H); nir_rodata(f, V1, h0_off); nir_imm(f, V2, 32);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);

    /* prepare tail pad (1 or 2 blocks): rem = len & 63, pad_blocks = (rem < 56) ? 1 : 2 */
    nir_ld_loc(f, V0, s_pad); nir_imm(f, V1, 0); nir_imm(f, V2, 128);
    int L_z = nir_new_label(f), L_ze = nir_new_label(f);
    nir_label(f, L_z);
    nir_bin(f, NIR_LT, V3, V1, V2); nir_jz(f, V3, L_ze);
    nir_bin(f, NIR_ADD, V4, V0, V1); nir_imm(f, V5, 0); nir_st8(f, V4, 0, V5);
    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V1, V1, V5); nir_jmp(f, L_z);
    nir_label(f, L_ze);

    nir_ld_loc(f, V0, s_len);
    nir_imm(f, V1, 63); nir_bin(f, NIR_AND, V2, V0, V1); /* rem */
    nir_imm(f, V1, 6);  nir_bin(f, NIR_SHR, V3, V0, V1); /* full_blocks */
    nir_imm(f, V4, 6);  nir_bin(f, NIR_SHL, V4, V3, V4); /* full_bytes */
    nir_ld_loc(f, V0, s_pad);
    nir_ld_loc(f, V1, 0); nir_bin(f, NIR_ADD, V1, V1, V4);
    rt_call3(f, m, NRT_MEMCPY, V0, V0, V1, V2);
    /* pad[rem] = 0x80 */
    nir_ld_loc(f, V0, s_len); nir_imm(f, V1, 63); nir_bin(f, NIR_AND, V2, V0, V1);
    nir_ld_loc(f, V3, s_pad); nir_bin(f, NIR_ADD, V4, V3, V2);
    nir_imm(f, V5, 0x80); nir_st8(f, V4, 0, V5);
    /* total_pad_len = (rem < 56) ? 64 : 128; total_blocks = full_blocks + (rem < 56 ? 1 : 2) */
    int L_2b = nir_new_label(f), L_pb_done = nir_new_label(f);
    nir_imm(f, V5, 56); nir_bin(f, NIR_GE, V6, V2, V5); nir_jnz(f, V6, L_2b);
    nir_imm(f, V4, 64); nir_imm(f, V5, 1); nir_jmp(f, L_pb_done);
    nir_label(f, L_2b);
    nir_imm(f, V4, 128); nir_imm(f, V5, 2);
    nir_label(f, L_pb_done);
    /* store big-endian bitlen at pad + V4 - 8 .. pad + V4 - 1 */
    nir_ld_loc(f, V0, s_len);
    nir_imm(f, V6, 6); nir_bin(f, NIR_SHR, V6, V0, V6); /* full_blocks */
    nir_bin(f, NIR_ADD, V6, V6, V5); nir_st_loc(f, s_nblk, V6);
    nir_imm(f, V1, 3); nir_bin(f, NIR_SHL, V0, V0, V1); /* bitlen */
    nir_ld_loc(f, V3, s_pad); nir_bin(f, NIR_ADD, V3, V3, V4); /* end of pad */
    for (int bi = 1; bi <= 8; bi++) {
        nir_imm(f, V2, (bi - 1) * 8);
        nir_bin(f, NIR_SHR, V5, V0, V2);
        nir_st8(f, V3, -bi, V5);
    }

    /* Loop over blk = 0 .. nblk - 1 */
    nir_imm(f, V0, 0); nir_st_loc(f, s_blk, V0);
    int L_bloop = nir_new_label(f), L_bdone = nir_new_label(f);
    nir_label(f, L_bloop);
    nir_ld_loc(f, V0, s_blk); nir_ld_loc(f, V1, s_nblk);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_bdone);

    /* src_blk = (blk < full_blocks) ? s + blk*64 : pad + (blk - full_blocks)*64 */
    nir_ld_loc(f, V1, s_len); nir_imm(f, V2, 6); nir_bin(f, NIR_SHR, V1, V1, V2); /* full_blocks */
    int L_from_pad = nir_new_label(f), L_got_blk = nir_new_label(f);
    nir_bin(f, NIR_GE, V2, V0, V1); nir_jnz(f, V2, L_from_pad);
    nir_imm(f, V2, 6); nir_bin(f, NIR_SHL, V3, V0, V2);
    nir_ld_loc(f, V4, 0); nir_bin(f, NIR_ADD, V4, V4, V3); nir_jmp(f, L_got_blk);
    nir_label(f, L_from_pad);
    nir_bin(f, NIR_SUB, V3, V0, V1);
    nir_imm(f, V2, 6); nir_bin(f, NIR_SHL, V3, V3, V2);
    nir_ld_loc(f, V4, s_pad); nir_bin(f, NIR_ADD, V4, V4, V3);
    nir_label(f, L_got_blk);
    nir_st_loc(f, s_t1, V4); /* borrow s_t1 for block ptr */

    /* Load W[0..15] big-endian */
    nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
    int L_w0 = nir_new_label(f), L_w0e = nir_new_label(f);
    nir_label(f, L_w0);
    nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 16);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_w0e);
    nir_imm(f, V1, 2); nir_bin(f, NIR_SHL, V2, V0, V1); /* i*4 */
    nir_ld_loc(f, V3, s_t1); nir_bin(f, NIR_ADD, V3, V3, V2);
    nir_ld8u(f, V4, V3, 0); nir_imm(f, V5, 24); nir_bin(f, NIR_SHL, V4, V4, V5);
    nir_ld8u(f, V6, V3, 1); nir_imm(f, V5, 16); nir_bin(f, NIR_SHL, V6, V6, V5); nir_bin(f, NIR_OR, V4, V4, V6);
    nir_ld8u(f, V6, V3, 2); nir_imm(f, V5, 8);  nir_bin(f, NIR_SHL, V6, V6, V5); nir_bin(f, NIR_OR, V4, V4, V6);
    nir_ld8u(f, V6, V3, 3); nir_bin(f, NIR_OR, V4, V4, V6);
    nir_ld_loc(f, V3, s_w); nir_bin(f, NIR_ADD, V3, V3, V2); nir_st32(f, V3, 0, V4);
    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V0, V0, V5); nir_st_loc(f, s_i, V0);
    nir_jmp(f, L_w0);
    nir_label(f, L_w0e);

    /* Extend W[16..63] */
    int L_w1 = nir_new_label(f), L_w1e = nir_new_label(f);
    nir_label(f, L_w1);
    nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 64);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_w1e);
    nir_imm(f, V1, 2); nir_bin(f, NIR_SHL, V2, V0, V1);
    nir_ld_loc(f, V3, s_w); nir_bin(f, NIR_ADD, V3, V3, V2); /* &W[i] */
    /* s0 = ror(W[i-15],7) ^ ror(W[i-15],18) ^ (W[i-15]>>3) */
    nir_ld32u(f, V4, V3, -15 * 4);
    nir_imm(f, V5, 7);  nir_bin(f, NIR_ROR32, V6, V4, V5);
    nir_imm(f, V5, 18); nir_bin(f, NIR_ROR32, V7, V4, V5); nir_bin(f, NIR_XOR, V6, V6, V7);
    nir_imm(f, V5, 3);  nir_bin(f, NIR_SHR,   V7, V4, V5); nir_bin(f, NIR_XOR, V6, V6, V7);
    /* s1 = ror(W[i-2],17) ^ ror(W[i-2],19) ^ (W[i-2]>>10) */
    nir_ld32u(f, V4, V3, -2 * 4);
    nir_imm(f, V5, 17); nir_bin(f, NIR_ROR32, V7, V4, V5);
    nir_imm(f, V5, 19); nir_bin(f, NIR_ROR32, V1, V4, V5); nir_bin(f, NIR_XOR, V7, V7, V1);
    nir_imm(f, V5, 10); nir_bin(f, NIR_SHR,   V1, V4, V5); nir_bin(f, NIR_XOR, V7, V7, V1);
    /* W[i] = W[i-16] + s0 + W[i-7] + s1 */
    nir_ld32u(f, V4, V3, -16 * 4); nir_bin(f, NIR_ADD, V4, V4, V6);
    nir_ld32u(f, V5, V3, -7 * 4);  nir_bin(f, NIR_ADD, V4, V4, V5);
    nir_bin(f, NIR_ADD, V4, V4, V7);
    nir_st32(f, V3, 0, V4);
    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V0, V0, V5); nir_st_loc(f, s_i, V0);
    nir_jmp(f, L_w1);
    nir_label(f, L_w1e);

    /* Load a..h from H[0..7] */
    nir_ld_loc(f, V0, s_H);
    nir_ld32u(f, V1, V0, 0);  nir_st_loc(f, s_a, V1);
    nir_ld32u(f, V1, V0, 4);  nir_st_loc(f, s_b, V1);
    nir_ld32u(f, V1, V0, 8);  nir_st_loc(f, s_c, V1);
    nir_ld32u(f, V1, V0, 12); nir_st_loc(f, s_d, V1);
    nir_ld32u(f, V1, V0, 16); nir_st_loc(f, s_e, V1);
    nir_ld32u(f, V1, V0, 20); nir_st_loc(f, s_f, V1);
    nir_ld32u(f, V1, V0, 24); nir_st_loc(f, s_g, V1);
    nir_ld32u(f, V1, V0, 28); nir_st_loc(f, s_h, V1);

    /* 64 compression rounds */
    nir_imm(f, V0, 0); nir_st_loc(f, s_i, V0);
    int L_r = nir_new_label(f), L_re = nir_new_label(f);
    nir_label(f, L_r);
    nir_ld_loc(f, V0, s_i); nir_imm(f, V1, 64);
    nir_bin(f, NIR_LT, V2, V0, V1); nir_jz(f, V2, L_re);
    /* S1 = ror(e,6)^ror(e,11)^ror(e,25) */
    nir_ld_loc(f, V1, s_e);
    nir_imm(f, V5, 6);  nir_bin(f, NIR_ROR32, V2, V1, V5);
    nir_imm(f, V5, 11); nir_bin(f, NIR_ROR32, V3, V1, V5); nir_bin(f, NIR_XOR, V2, V2, V3);
    nir_imm(f, V5, 25); nir_bin(f, NIR_ROR32, V3, V1, V5); nir_bin(f, NIR_XOR, V2, V2, V3);
    /* ch = (e & f) ^ (~e & g) */
    nir_ld_loc(f, V3, s_f); nir_bin(f, NIR_AND, V3, V1, V3);
    nir_un(f, NIR_NOT, V4, V1); nir_ld_loc(f, V5, s_g); nir_bin(f, NIR_AND, V4, V4, V5);
    nir_bin(f, NIR_XOR, V3, V3, V4);
    /* t1 = h + S1 + ch + K[i] + W[i] */
    nir_ld_loc(f, V4, s_h); nir_bin(f, NIR_ADD, V4, V4, V2); nir_bin(f, NIR_ADD, V4, V4, V3);
    nir_imm(f, V5, 2); nir_bin(f, NIR_SHL, V5, V0, V5);
    nir_rodata(f, V6, k_off); nir_bin(f, NIR_ADD, V6, V6, V5); nir_ld32u(f, V6, V6, 0);
    nir_bin(f, NIR_ADD, V4, V4, V6);
    nir_ld_loc(f, V6, s_w); nir_bin(f, NIR_ADD, V6, V6, V5); nir_ld32u(f, V6, V6, 0);
    nir_bin(f, NIR_ADD, V4, V4, V6);
    nir_imm(f, V7, 0xFFFFFFFFLL); nir_bin(f, NIR_AND, V4, V4, V7);
    nir_st_loc(f, s_t1, V4);

    /* S0 = ror(a,2)^ror(a,13)^ror(a,22) */
    nir_ld_loc(f, V1, s_a);
    nir_imm(f, V5, 2);  nir_bin(f, NIR_ROR32, V2, V1, V5);
    nir_imm(f, V5, 13); nir_bin(f, NIR_ROR32, V3, V1, V5); nir_bin(f, NIR_XOR, V2, V2, V3);
    nir_imm(f, V5, 22); nir_bin(f, NIR_ROR32, V3, V1, V5); nir_bin(f, NIR_XOR, V2, V2, V3);
    /* maj = (a&b)^(a&c)^(b&c) */
    nir_ld_loc(f, V3, s_b); nir_ld_loc(f, V4, s_c);
    nir_bin(f, NIR_AND, V5, V1, V3);
    nir_bin(f, NIR_AND, V6, V1, V4); nir_bin(f, NIR_XOR, V5, V5, V6);
    nir_bin(f, NIR_AND, V6, V3, V4); nir_bin(f, NIR_XOR, V5, V5, V6);
    /* t2 = S0 + maj */
    nir_bin(f, NIR_ADD, V2, V2, V5);

    /* shift working vars */
    nir_ld_loc(f, V5, s_g); nir_st_loc(f, s_h, V5);
    nir_ld_loc(f, V5, s_f); nir_st_loc(f, s_g, V5);
    nir_ld_loc(f, V5, s_e); nir_st_loc(f, s_f, V5);
    nir_ld_loc(f, V5, s_d); nir_ld_loc(f, V6, s_t1);
    nir_bin(f, NIR_ADD, V5, V5, V6); nir_bin(f, NIR_AND, V5, V5, V7); nir_st_loc(f, s_e, V5);
    nir_st_loc(f, s_d, V4); /* old c */
    nir_st_loc(f, s_c, V3); /* old b */
    nir_st_loc(f, s_b, V1); /* old a */
    nir_bin(f, NIR_ADD, V5, V6, V2); nir_bin(f, NIR_AND, V5, V5, V7); nir_st_loc(f, s_a, V5);

    nir_imm(f, V5, 1); nir_bin(f, NIR_ADD, V0, V0, V5); nir_st_loc(f, s_i, V0);
    nir_jmp(f, L_r);
    nir_label(f, L_re);

    /* H[0..7] += a..h */
    nir_ld_loc(f, V0, s_H);
    int hs[8] = { s_a, s_b, s_c, s_d, s_e, s_f, s_g, s_h };
    for (int hi = 0; hi < 8; hi++) {
        nir_ld32u(f, V1, V0, hi * 4);
        nir_ld_loc(f, V2, hs[hi]);
        nir_bin(f, NIR_ADD, V1, V1, V2);
        nir_st32(f, V0, hi * 4, V1);
    }

    nir_ld_loc(f, V0, s_blk); nir_imm(f, V1, 1); nir_bin(f, NIR_ADD, V0, V0, V1); nir_st_loc(f, s_blk, V0);
    nir_jmp(f, L_bloop);
    nir_label(f, L_bdone);

    /* Format 64 lowercase hex chars + NUL */
    nir_imm(f, V0, 65); rt_call1(f, m, NRT_ALLOC, V0, V0); nir_st_loc(f, s_out, V0);
    nir_imm(f, V1, 0); nir_st8(f, V0, 64, V1);
    nir_rodata(f, V6, hex_off);
    nir_ld_loc(f, V7, s_H);
    for (int hi = 0; hi < 8; hi++) {
        nir_ld32u(f, V1, V7, hi * 4);
        for (int nib = 0; nib < 8; nib++) {
            nir_imm(f, V2, (7 - nib) * 4);
            nir_bin(f, NIR_SHR, V3, V1, V2);
            nir_imm(f, V4, 15);
            nir_bin(f, NIR_AND, V3, V3, V4);
            nir_bin(f, NIR_ADD, V4, V6, V3);
            nir_ld8u(f, V5, V4, 0);
            nir_st8(f, V0, hi * 8 + nib, V5);
        }
    }
    nir_ret(f, V0);

    /* NRT_SHA256(str) -> NRT_SHA256_BUF(str, strlen(str)) */
    {
        NirFunc *sf = &m->funcs[m->rt_id[NRT_SHA256]];
        nir_ld_loc(sf, V0, 0);
        rt_call1(sf, m, NRT_STRLEN, V1, V0);
        nir_ld_loc(sf, V0, 0);
        rt_call2(sf, m, NRT_SHA256_BUF, V0, V0, V1);
        nir_ret(sf, V0);
    }
    /* NRT_CWD() -> cwd string (or "" on error) */
    {
        NirFunc *cf = &m->funcs[m->rt_id[NRT_CWD]];
        int s_buf = nir_new_local(cf);
        int L_ok = nir_new_label(cf);
        nir_imm(cf, V0, 4096); rt_call1(cf, m, NRT_ALLOC, V0, V0); nir_st_loc(cf, s_buf, V0);
        nir_imm(cf, V1, 4096);
        nir_arg(cf, 0, V0); nir_arg(cf, 1, V1);
        nir_sys(cf, V0, NIR_SYS_GETCWD, 2);
        nir_imm(cf, V1, 0); nir_bin(cf, NIR_GE, V2, V0, V1); nir_jnz(cf, V2, L_ok);
        nir_rodata(cf, V0, nir_intern_str(m, "")); nir_ret(cf, V0);
        nir_label(cf, L_ok);
        nir_ld_loc(cf, V0, s_buf); nir_ret(cf, V0);
    }
    /* NRT_SHA256_FILE(path) -> 64-char hex digest of raw bytes, or "" if missing */
    {
        NirFunc *ff = &m->funcs[m->rt_id[NRT_SHA256_FILE]];
        int s_fd = nir_new_local(ff), s_buf = nir_new_local(ff), s_cap = nir_new_local(ff), s_len = nir_new_local(ff);
        int L_ok = nir_new_label(ff), L_loop = nir_new_label(ff), L_fit = nir_new_label(ff), L_done = nir_new_label(ff);
        nir_imm(ff, V0, -100); nir_ld_loc(ff, V1, 0); nir_imm(ff, V2, 0); nir_imm(ff, V3, 0);
        nir_arg(ff, 0, V0); nir_arg(ff, 1, V1); nir_arg(ff, 2, V2); nir_arg(ff, 3, V3);
        nir_sys(ff, V0, NIR_SYS_OPENAT, 4);
        nir_st_loc(ff, s_fd, V0);
        nir_imm(ff, V1, 0); nir_bin(ff, NIR_GE, V2, V0, V1); nir_jnz(ff, V2, L_ok);
        nir_rodata(ff, V0, nir_intern_str(m, "")); nir_ret(ff, V0);

        nir_label(ff, L_ok);
        nir_imm(ff, V0, 4096); nir_st_loc(ff, s_cap, V0);
        rt_call1(ff, m, NRT_ALLOC, V0, V0); nir_st_loc(ff, s_buf, V0);
        nir_imm(ff, V0, 0); nir_st_loc(ff, s_len, V0);

        nir_label(ff, L_loop);
        nir_ld_loc(ff, V0, s_len); nir_imm(ff, V1, 1024); nir_bin(ff, NIR_ADD, V2, V0, V1);
        nir_ld_loc(ff, V3, s_cap); nir_bin(ff, NIR_LT, V4, V2, V3); nir_jnz(ff, V4, L_fit);
        nir_imm(ff, V4, 1); nir_bin(ff, NIR_SHL, V3, V3, V4); nir_st_loc(ff, s_cap, V3);
        rt_call1(ff, m, NRT_ALLOC, V2, V3);
        nir_ld_loc(ff, V1, s_buf); nir_ld_loc(ff, V0, s_len);
        rt_call3(ff, m, NRT_MEMCPY, V2, V2, V1, V0);
        nir_st_loc(ff, s_buf, V2);
        nir_label(ff, L_fit);
        nir_ld_loc(ff, V0, s_fd);
        nir_ld_loc(ff, V1, s_buf); nir_ld_loc(ff, V2, s_len); nir_bin(ff, NIR_ADD, V1, V1, V2);
        nir_ld_loc(ff, V3, s_cap); nir_bin(ff, NIR_SUB, V2, V3, V2);
        nir_arg(ff, 0, V0); nir_arg(ff, 1, V1); nir_arg(ff, 2, V2);
        nir_sys(ff, V0, NIR_SYS_READ, 3);
        nir_imm(ff, V1, 0); nir_bin(ff, NIR_LE, V2, V0, V1); nir_jnz(ff, V2, L_done);
        nir_ld_loc(ff, V1, s_len); nir_bin(ff, NIR_ADD, V1, V1, V0); nir_st_loc(ff, s_len, V1);
        nir_jmp(ff, L_loop);

        nir_label(ff, L_done);
        nir_ld_loc(ff, V0, s_fd); nir_arg(ff, 0, V0); nir_sys(ff, V0, NIR_SYS_CLOSE, 1);
        nir_ld_loc(ff, V0, s_buf); nir_ld_loc(ff, V1, s_len);
        rt_call2(ff, m, NRT_SHA256_BUF, V0, V0, V1);
        nir_ret(ff, V0);
    }
}

/* Emit all runtime functions into module `m` */
void nir_emit_runtime(NirModule *m) {
    static const struct { NirRtId id; const char *name; int nparams; } defs[NRT_COUNT] = {
        { NRT_ALLOC,       "__rt_alloc",       1 },
        { NRT_MEMCPY,      "__rt_memcpy",      3 },
        { NRT_WRITE_FD,    "__rt_write_fd",    3 },
        { NRT_STRLEN,      "__rt_strlen",      1 },
        { NRT_PUTS,        "__rt_puts",        1 },
        { NRT_PUTSN,       "__rt_putsn",       1 },
        { NRT_DIE,         "__rt_die",         1 },
        { NRT_I2S,         "__rt_i2s",         1 },
        { NRT_F2S,         "__rt_f2s",         1 },
        { NRT_B2S,         "__rt_b2s",         1 },
        { NRT_CONCAT,      "__rt_concat",      2 },
        { NRT_STRCMP,      "__rt_strcmp",      2 },
        { NRT_STRCASE,     "__rt_strcase",     2 },
        { NRT_TRIM,        "__rt_trim",        1 },
        { NRT_FIND,        "__rt_find",        2 },
        { NRT_SUBSTR,      "__rt_substr",      3 },
        { NRT_CHARAT,      "__rt_charat",      2 },
        { NRT_CONTAINS,    "__rt_contains",    2 },
        { NRT_REPLACE,     "__rt_replace",     3 },
        { NRT_ORD,         "__rt_ord",         1 },
        { NRT_CHR,         "__rt_chr",         1 },
        { NRT_IDIV,        "__rt_idiv",        2 },
        { NRT_IMOD,        "__rt_imod",        2 },
        { NRT_IPOW,        "__rt_ipow",        2 },
        { NRT_FDIV,        "__rt_fdiv",        2 },
        { NRT_FMOD,        "__rt_fmod",        2 },
        { NRT_FPOW,        "__rt_fpow",        2 },
        { NRT_STRTOL,      "__rt_strtol",      1 },
        { NRT_STRTOD,      "__rt_strtod",      1 },
        { NRT_ARR_NEW,     "__rt_arr_new",     1 },
        { NRT_ARR_TAG_SET, "__rt_arr_tag_set", 3 },
        { NRT_ARR_PUSH,    "__rt_arr_push",    3 },
        { NRT_ARR_POP,     "__rt_arr_pop",     1 },
        { NRT_ARR_GET,     "__rt_arr_get",     2 },
        { NRT_ARR_SET,     "__rt_arr_set",     4 },
        { NRT_ARR_SLICE,   "__rt_arr_slice",   3 },
        { NRT_ARR_REMOVE,  "__rt_arr_remove",  2 },
        { NRT_ARR_CLEAR,   "__rt_arr_clear",   1 },
        { NRT_SPLIT,       "__rt_split",       2 },
        { NRT_JOIN,        "__rt_join",        2 },
        { NRT_OBJ_NEW,     "__rt_obj_new",     0 },
        { NRT_OBJ_SET,     "__rt_obj_set",     4 },
        { NRT_OBJ_GET,     "__rt_obj_get",     2 },
        { NRT_OBJ_HAS,     "__rt_obj_has",     2 },
        { NRT_OBJ_KEYS,    "__rt_obj_keys",    1 },
        { NRT_OBJ_DELETE,  "__rt_obj_delete",  2 },
        { NRT_READ_FILE,   "__rt_read_file",   1 },
        { NRT_WRITE_FILE,  "__rt_write_file",  2 },
        { NRT_FILE_EXISTS, "__rt_file_exists", 1 },
        { NRT_MKDIR,       "__rt_mkdir",       1 },
        { NRT_REMOVE,      "__rt_remove",      1 },
        { NRT_RENAME,      "__rt_rename",      2 },
        { NRT_CHMOD,       "__rt_chmod",       2 },
        { NRT_ARGS,        "__rt_args",        0 },
        { NRT_ENV,         "__rt_env",         1 },
        { NRT_APPEND_FILE, "__rt_append_file", 2 },
        { NRT_IS_DIR,      "__rt_is_dir",      1 },
        { NRT_LIST_DIR,    "__rt_list_dir",    1 },
        { NRT_READ_BYTES,  "__rt_read_bytes",  1 },
        { NRT_WRITE_BYTES, "__rt_write_bytes", 2 },
        { NRT_CWD,         "__rt_cwd",         0 },
        { NRT_SHA256_BUF,  "__rt_sha256_buf",  2 },
        { NRT_SHA256_FILE, "__rt_sha256_file", 1 },
        { NRT_SHA256,      "__rt_sha256",      1 },
        { NRT_VAL_STR,     "__rt_val_str",     2 },
        { NRT_ARR_STR,     "__rt_arr_str",     1 },
        { NRT_OBJ_STR,     "__rt_obj_str",     1 },
        { NRT_INPUT,       "__rt_input",       0 },
        { NRT_FORMAT_APPEND, "__rt_format_append", 2 }
    };
    for (int i = 0; i < NRT_COUNT; i++)
        m->rt_id[defs[i].id] = nir_add_func(m, defs[i].name, defs[i].nparams);

    build_alloc(m);
    build_memcpy(m);
    build_write_fd(m);
    build_strlen(m);
    build_puts(m);
    build_putsn(m);
    build_input(m);
    build_die(m);
    build_i2s(m);
    build_f2s(m);
    build_b2s(m);
    build_val_str(m);
    build_concat(m);
    build_strcmp(m);
    build_strcase(m);
    build_trim(m);
    build_find(m);
    build_contains(m);
    build_substr(m);
    build_charat(m);
    build_replace(m);
    build_ord(m);
    build_chr(m);
    build_math(m);
    build_strtol(m);
    build_strtod(m);
    build_arrays(m);
    build_split(m);
    build_format_append(m);
    build_format(m, NRT_JOIN);
    build_format(m, NRT_ARR_STR);
    build_format(m, NRT_OBJ_STR);
    build_objects(m);
    build_fs(m);
    build_sha256(m);
}
