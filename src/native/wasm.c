/* Direct WebAssembly encoder. Guest addresses coincide with linear memory
   offsets. The two host buffers lie outside both legal guest ranges. */
#include "nir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    I32 = 0x7f,
    I64 = 0x7e,
    VOID_TYPE = 0x40,
    INPUT = NIR_BSS_BASE + NIR_BSS_SIZE,
    OUTPUT = INPUT + 65536,
    PAGES = OUTPUT / 65536 + 1,
    WRITTEN = 0,
    STATUS,
    STOP,
    DIRTY,
    FIRST_FUNC = 4
};
static void leb(Buf *b, unsigned v) {
    do {
        unsigned byte = v & 127;
        v >>= 7;
        buf_u8(b, byte | (v ? 128 : 0));
    } while (v);
}
static void number(Buf *b, int64_t n) {
    for (;;) {
        unsigned byte = n & 127;
        n >>= 7;
        if ((n == 0 && !(byte & 64)) || (n == -1 && (byte & 64))) {
            buf_u8(b, byte);
            return;
        }
        buf_u8(b, byte | 128);
    }
}
static void append(Buf *dst, Buf *src) {
    leb(dst, src->len);
    buf_bytes(dst, src->data, src->len);
    src->len = 0;
}
static void section(Buf *dst, unsigned id, Buf *src) {
    buf_u8(dst, id);
    append(dst, src);
}
static void export_name(Buf *b, const char *name, int kind, int idx) {
    leb(b, strlen(name));
    buf_bytes(b, name, strlen(name));
    buf_u8(b, kind);
    leb(b, idx);
}
// Opcodes with no immediate, an index, or a memory alignment and offset.
#define op(x) buf_u8(b, (x))
#define idx(x, y)                                                                                       \
    do {                                                                                                \
        op(x);                                                                                          \
        leb(b, (y));                                                                                    \
    } while (0)
#define mem(x)                                                                                          \
    do {                                                                                                \
        op(x);                                                                                          \
        op(0);                                                                                          \
        op(0);                                                                                          \
    } while (0)
#define get(x) idx(0x20, x)
#define set(x) idx(0x21, x)
#define global(x) idx(0x23, x)
#define assign(x) idx(0x24, x)
#define i32(x)                                                                                          \
    do {                                                                                                \
        op(0x41);                                                                                       \
        number(b, (x));                                                                                 \
    } while (0)
#define i64(x)                                                                                          \
    do {                                                                                                \
        op(0x42);                                                                                       \
        number(b, (x));                                                                                 \
    } while (0)
#define IF                                                                                              \
    op(4);                                                                                              \
    op(VOID_TYPE)
#define END op(11)
static void stop(Buf *b) {
    assign(STATUS);
    i32(1);
    assign(STOP);
    i64(0);
    op(15);
}
static void fail_if(Buf *b) {
    IF;
    i32(70);
    stop(b);
    END;
}

// The stack contains the unsigned i64 address. Check the entire access
// before narrowing to i32. Keep a high-water mark for the next invocation.
static void address(Buf *b, int tmp, int width, int write, size_t rom) {
    set(tmp);
    get(tmp);
    i64(NIR_BSS_BASE);
    op(0x7d);
    i64(NIR_BSS_SIZE - width);
    op(0x56);
    if (!write && rom >= (size_t)width) {
        get(tmp);
        i64(1);
        op(0x7d);
        i64(rom - width);
        op(0x56);
        op(0x71);
    }
    fail_if(b);
    if (write) {
        get(tmp);
        op(0xa7);
        i32(width);
        op(0x6a);
        idx(0x22, tmp + 1);
        global(DIRTY);
        op(0x4b);
        IF;
        get(tmp + 1);
        assign(DIRTY);
        END;
    }
    get(tmp);
    op(0xa7);
}
static void write_output(Buf *b, int arg, int tmp, size_t rom) {
    get(arg);
    i64(1);
    op(0x7d);
    i64(1);
    op(0x56);
    fail_if(b);
    get(arg + 2);
    i32(65536);
    global(WRITTEN);
    op(0x6b);
    op(0xad);
    op(0x56);
    fail_if(b);
    i32(0);
    set(tmp + 1);
    op(2);
    op(VOID_TYPE);
    op(3);
    op(VOID_TYPE);
    get(tmp + 1);
    get(arg + 2);
    op(0xa7);
    op(0x46);
    idx(13, 1);
    i32(OUTPUT);
    global(WRITTEN);
    op(0x6a);
    get(arg + 1);
    get(tmp + 1);
    op(0xad);
    op(0x7c);
    address(b, tmp, 1, 0, rom);
    mem(0x2d);
    mem(0x3a);
    global(WRITTEN);
    i32(1);
    op(0x6a);
    assign(WRITTEN);
    get(tmp + 1);
    i32(1);
    op(0x6a);
    set(tmp + 1);
    idx(12, 0);
    END;
    END;
    get(arg + 2);
}
static const unsigned char binary[NIR_SYSCALL + 1] = {
    [NIR_ADD] = 0x7c, [NIR_SUB] = 0x7d,  [NIR_MUL] = 0x7e,  [NIR_AND] = 0x83,  [NIR_OR] = 0x84,
    [NIR_XOR] = 0x85, [NIR_SHL] = 0x86,  [NIR_SAR] = 0x87,  [NIR_SHR] = 0x88,  [NIR_EQ] = 0x51,
    [NIR_NE] = 0x52,  [NIR_LT] = 0x53,   [NIR_ULT] = 0x54,  [NIR_GT] = 0x55,   [NIR_LE] = 0x57,
    [NIR_GE] = 0x59,  [NIR_FADD] = 0xa0, [NIR_FSUB] = 0xa1, [NIR_FMUL] = 0xa2, [NIR_FDIV] = 0xa3,
    [NIR_FEQ] = 0x61, [NIR_FNE] = 0x62,  [NIR_FLT] = 0x63,  [NIR_FGT] = 0x64,  [NIR_FLE] = 0x65,
    [NIR_FGE] = 0x66};
static int function(Buf *b, const NirFunc *f, const int *ids, size_t rom) {
    if (f->nlocals > 1024 || f->max_call_args > 16 || f->nparams > 16)
        return 0;
    // Parameter 0 is call depth. Slots 1..16 hold incoming arguments.
    int reg = 1 + (f->nlocals < 16 ? 16 : f->nlocals), arg = reg + 8, tmp = arg + 16, pc = tmp + 2;
    leb(b, 2);
    leb(b, tmp - 16);
    op(I64);
    leb(b, 2);
    op(I32);
    get(0);
    i32(128);
    op(0x4f);
    fail_if(b);
    // A br_table dispatches to the entry or a label. Fallthrough just
    // closes a block. A jump sets the selector and branches to the loop.
    unsigned *labels = calloc((size_t)f->nlabels + 1, sizeof(*labels));
    if (!labels)
        return 0;
    unsigned remaining = 0;
    for (size_t j = 0; j < f->len; j++)
        if (f->code[j].op == NIR_LABEL)
            labels[f->code[j].imm32] = ++remaining;
    op(3);
    op(VOID_TYPE);
    for (unsigned j = 0; j <= remaining; j++) {
        op(2);
        op(VOID_TYPE);
    }
    get(pc);
    idx(14, remaining + 1);
    for (unsigned j = 0; j <= remaining; j++)
        leb(b, j);
    leb(b, 0);
    END;
    int ok = 1;
    for (size_t j = 0; j < f->len && ok; j++) {
        const NirInst *in = &f->code[j];
        int o = in->op, a = reg + in->a, c = reg + in->b, k = in->imm32;
        if (o <= NIR_SYSCALL && binary[o]) {
            get(a);
            if (o >= NIR_FADD)
                op(0xbf);
            get(c);
            if (o >= NIR_FADD)
                op(0xbf);
            op(binary[o]);
            if ((o >= NIR_EQ && o <= NIR_ULT) || o >= NIR_FEQ)
                op(0xad);
            else if (o >= NIR_FADD)
                op(0xbd);
        } else
            switch (o) {
            case NIR_NOP:
                continue;
            case NIR_LABEL:
                END;
                remaining--;
                continue;
            case NIR_JZ:
            case NIR_JNZ:
            case NIR_JMP:
                i32(labels[k]);
                set(pc);
                if (o == NIR_JMP) {
                    idx(12, remaining);
                } else {
                    get(a);
                    op(0x50);
                    if (o == NIR_JNZ)
                        op(0x45);
                    idx(13, remaining);
                }
                continue;
            case NIR_ARG:
                get(a);
                set(arg + k);
                continue;
            case NIR_CALL:
                get(0);
                i32(1);
                op(0x6a);
                for (int i = 0; i < 16; i++) {
                    if (i < in->sz) {
                        get(arg + i);
                    } else {
                        i64(0);
                    }
                }
                idx(16, ids[k]);
                global(STOP);
                IF;
                i64(0);
                op(15);
                END;
                break;
            case NIR_RET:
                get(a);
                op(15);
                continue;
            case NIR_IMM64:
                i64(in->imm64);
                break;
            case NIR_MOV:
                get(a);
                break;
            case NIR_BSS_ADDR:
                i64(NIR_BSS_BASE + k);
                break;
            case NIR_RODATA_ADDR:
                i64(1 + k);
                break;
            case NIR_LOAD_LOCAL:
                get(1 + k);
                break;
            case NIR_STORE_LOCAL:
                get(a);
                set(1 + k);
                continue;
            case NIR_LOAD_GLOBAL:
                i32(NIR_BSS_BASE + NIR_BSS_GLOBALS + 8 * k);
                mem(0x29);
                break;
            case NIR_STORE_GLOBAL:
                i32(NIR_BSS_BASE + NIR_BSS_GLOBALS + 8 * k);
                get(a);
                mem(0x37);
                continue;
            case NIR_LOAD8U:
            case NIR_LOAD32U:
            case NIR_LOAD64:
                get(a);
                i64(k);
                op(0x7c);
                address(b, tmp, o == NIR_LOAD8U ? 1 : o == NIR_LOAD32U ? 4 : 8, 0, rom);
                mem(o == NIR_LOAD8U ? 0x31 : o == NIR_LOAD32U ? 0x35 : 0x29);
                break;
            case NIR_STORE8:
            case NIR_STORE16:
            case NIR_STORE32:
            case NIR_STORE64:
                get(a);
                i64(k);
                op(0x7c);
                address(b, tmp, 1 << (o - NIR_STORE8), 1, rom);
                get(c);
                mem(o == NIR_STORE64 ? 0x37 : 0x3c + o - NIR_STORE8);
                continue;
            case NIR_NEG:
                i64(0);
                get(a);
                op(0x7d);
                break;
            case NIR_NOT:
                get(a);
                i64(-1);
                op(0x85);
                break;
            case NIR_ROR32:
                get(a);
                op(0xa7);
                get(c);
                op(0xa7);
                op(0x78);
                op(0xad);
                break;
            case NIR_SDIV:
            case NIR_SMOD:
            case NIR_UDIV:
            case NIR_UMOD:
                get(c);
                op(0x50);
                op(4);
                op(I64);
                if (o == NIR_SMOD) {
                    get(a);
                } else {
                    i64(0);
                }
                op(5);
                if (o == NIR_SDIV) {
                    get(c);
                    i64(-1);
                    op(0x51);
                    op(4);
                    op(I64);
                    i64(0);
                    get(a);
                    op(0x7d);
                    op(5);
                }
                get(a);
                get(c);
                op(o == NIR_SDIV ? 0x7f : o == NIR_UDIV ? 0x80 : o == NIR_SMOD ? 0x81 : 0x82);
                if (o == NIR_SDIV) {
                    END;
                }
                END;
                break;
            case NIR_FNEG:
            case NIR_FSQRT:
                get(a);
                op(0xbf);
                op(o == NIR_FNEG ? 0x9a : 0x9f);
                op(0xbd);
                break;
            case NIR_I2F:
                get(a);
                op(0xb9);
                op(0xbd);
                break;
            case NIR_F2I:
                get(a);
                op(0xbf);
                op(0x44);
                buf_u64(b, 0xc3e0000000000000ULL);
                op(0x66);
                get(a);
                op(0xbf);
                op(0x44);
                buf_u64(b, 0x43e0000000000000ULL);
                op(0x63);
                op(0x71);
                op(4);
                op(I64);
                get(a);
                op(0xbf);
                op(0xb0);
                op(5);
                i64(INT64_MIN);
                END;
                break;
            case NIR_SYSCALL:
                if (k == NIR_SYS_EXIT_GROUP) {
                    get(arg);
                    op(0xa7);
                    stop(b);
                    continue;
                }
                if (k != NIR_SYS_WRITE) {
                    fprintf(stderr, "WebAssembly does not support OS service %d.\n", k);
                    ok = 0;
                    continue;
                }
                write_output(b, arg, tmp, rom);
                break;
            default:
                ok = 0;
                continue;
            }
        set(reg + in->dst);
    }
    END;
    i64(0);
    END;
    free(labels);
    return ok;
}
static void entry(Buf *b, int start) {
    int base = NIR_BSS_BASE, argv = base + NIR_BSS_HEAP_OFF, text = argv + 16;
    leb(b, 1);
    leb(b, 1);
    op(I32);
    for (int i = 0; i < 3; i++) {
        i32(0);
        assign(i);
    }
    get(0);
    i32(65536);
    op(0x4b);
    IF;
    i32(64);
    op(15);
    END;
    i32(base);
    i32(0);
    global(DIRTY);
    i32(base);
    op(0x6b);
    idx(0xfc, 11);
    op(0);
    i32(text + 1);
    get(0);
    op(0x6a);
    assign(DIRTY);
    op(2);
    op(VOID_TYPE);
    op(3);
    op(VOID_TYPE);
    get(1);
    get(0);
    op(0x46);
    idx(13, 1);
    i32(INPUT);
    get(1);
    op(0x6a);
    mem(0x2d);
    op(0x45);
    IF;
    i32(64);
    op(15);
    END;
    get(1);
    i32(1);
    op(0x6a);
    set(1);
    idx(12, 0);
    END;
    END;
    i32(text);
    i32(INPUT);
    get(0);
    idx(0xfc, 10);
    op(0);
    op(0);
    i32(argv + 8);
    i64(text);
    mem(0x37);
    i32(base + NIR_BSS_ARGC);
    i64(2);
    i64(1);
    get(0);
    op(0x1b);
    mem(0x37);
    i32(base + NIR_BSS_ARGV);
    i64(argv);
    mem(0x37);
    i32(base + NIR_BSS_PTRSZ);
    i64(8);
    mem(0x37);
    i32(base + NIR_BSS_HEAP_PTR);
    i32(text + 8);
    get(0);
    op(0x6a);
    i32(-8);
    op(0x71);
    op(0xad);
    mem(0x37);
    i32(0);
    for (int j = 0; j < 16; j++) {
        i64(0);
    }
    idx(16, start);
    op(0x1a);
    global(STATUS);
    END;
}
static int module(Buf *out, const NirModule *m) {
    if (m->rodata.len + 1 >= NIR_BSS_BASE ||
        m->nglobals > (int)((NIR_BSS_HEAP_OFF - NIR_BSS_GLOBALS) / 8))
        return 0;
    int *ids = calloc(m->nfuncs, sizeof(*ids));
    if (!ids)
        return 0;
    int n = FIRST_FUNC;
    for (int i = 0; i < m->nfuncs; i++)
        if (m->funcs[i].used)
            ids[i] = n++;
    Buf data = {0}, body = {0}, *b = &data;
    buf_u32(out, 0x6d736100);
    buf_u32(out, 1);
    leb(b, 3);
    op(0x60);
    op(0);
    op(1);
    op(I32);
    op(0x60);
    op(1);
    op(I32);
    op(1);
    op(I32);
    op(0x60);
    op(17);
    op(I32);
    for (int j = 0; j < 16; j++)
        op(I64);
    op(1);
    op(I64);
    section(out, 1, b);
    leb(b, n);
    for (int j = 0; j < n; j++)
        op(j < 3 ? 0 : j == 3 ? 1 : 2);
    section(out, 3, b);
    op(1);
    op(1);
    leb(b, PAGES);
    leb(b, PAGES);
    section(out, 5, b);
    op(4);
    for (int j = 0; j < 4; j++) {
        op(I32);
        op(1);
        i32(j == DIRTY ? NIR_BSS_BASE : 0);
        END;
    }
    section(out, 6, b);
    op(5);
    export_name(b, "memory", 2, 0);
    export_name(b, "sub_input", 0, 0);
    export_name(b, "sub_output", 0, 1);
    export_name(b, "sub_output_len", 0, 2);
    export_name(b, "sub_run", 0, 3);
    section(out, 7, b);
    leb(b, n);
    b = &body;
    op(0);
    i32(INPUT);
    END;
    append(&data, b);
    op(0);
    i32(OUTPUT);
    END;
    append(&data, b);
    op(0);
    global(WRITTEN);
    END;
    append(&data, b);
    entry(b, ids[m->entry_func]);
    append(&data, b);
    int ok = 1;
    for (int i = 0; i < m->nfuncs && ok; i++)
        if (ids[i]) {
            ok = function(b, &m->funcs[i], ids, m->rodata.len + 1);
            append(&data, b);
        }
    section(out, 10, &data);
    op(1);
    op(0);
    i32(1);
    END;
    leb(b, m->rodata.len);
    if (m->rodata.len)
        buf_bytes(b, m->rodata.data, m->rodata.len);
    section(out, 11, b);
    buf_free(&data);
    buf_free(&body);
    free(ids);
    return ok;
}
int wasm_compile(ASTNode *program, const char *path) {
    NirModule m;
    Buf result = {0};
    int ok = nir_lower_program(program, &m, 0) == 0;
    if (!ok)
        fprintf(stderr, "WebAssembly: %s\n", m.err);
    else if (!(ok = module(&result, &m)))
        fprintf(stderr, "Failed to encode WebAssembly module.\n");
    if (ok) {
        FILE *fp = fopen(path, "wb");
        if (!fp) {
            perror(path);
            ok = 0;
        } else {
            ok = fwrite(result.data, 1, result.len, fp) == result.len;
            if (fclose(fp))
                ok = 0;
        }
    }
    buf_free(&result);
    nir_module_free(&m);
    return !ok;
}
