#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "desktop.h"
#include "sub_fast.h"
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

/* Reject Linux-only operations before constructing a desktop image. */
int desktop_check(const NirModule *m, int os, char *err, size_t size) {
    for (int i = 0; i < m->nfuncs; i++) {
        const NirFunc *f = &m->funcs[i];
        if (!f->used) continue;
        if (os == DESK_WINDOWS && (i == m->rt_id[NRT_ARGS] || i == m->rt_id[NRT_ENV])) {
            if (err && size) snprintf(err, size, "Windows x86/ARM64 backend: args and env are unsupported");
            return 1;
        }
        for (size_t j = 0; j < f->len; j++) {
            const NirInst *in = &f->code[j];
            if (in->op != NIR_SYSCALL) continue;
            if (in->imm32 == NIR_SYS_WRITE || in->imm32 == NIR_SYS_READ ||
                in->imm32 == NIR_SYS_EXIT_GROUP) continue;
            if (err && size) snprintf(err, size, "desktop backend: unsupported system operation in %s", f->name);
            return 1;
        }
    }
    return 0;
}

static int save(const char *path, Buf *b) {
    FILE *out = fopen(path, "wb");
    int failed = !out;
    if (out) {
        failed = fwrite(b->data, 1, b->len, out) != b->len;
#ifndef _WIN32
        if (!failed && (fflush(out) || fchmod(fileno(out), 0755))) failed = 1;
#endif
        if (fclose(out)) failed = 1;
    }
    buf_free(b);
    return failed;
}

static void u32(Buf *b, size_t i, uint32_t x) {
    for (unsigned j = 0; j < 4; j++) b->data[i+j] = (uint8_t)(x >> (8*j));
}

static void section(Buf *b, size_t at, const char *name, uint32_t va,
                    uint32_t size, uint32_t file, uint32_t raw, uint32_t flags) {
    memcpy(b->data+at, name, strlen(name));
    u32(b, at+8, size); u32(b, at+12, va);
    u32(b, at+16, raw); u32(b, at+20, file); u32(b, at+36, flags);
}

/* PE32/i386 and PE32+/ARM64. The import table occupies the first page.
   The NIR heap is zero-filled by the loader and consumes no file space. */
int desktop_pe(const char *path, const Buf *code, size_t entry, int arm) {
    if (code->len > NIR_BSS_BASE - NIR_TEXT_BASE - PE_CODE_RVA) return 1;
    Buf b;
    buf_init(&b);
    buf_zero(&b, 0x600);
    uint32_t raw = ((uint32_t)code->len + 511) & ~511u;
    uint32_t data = NIR_BSS_BASE - NIR_TEXT_BASE;
    uint32_t opt = arm ? 240 : 224;
    memcpy(b.data, "MZ", 2); u32(&b, 60, 128);
    memcpy(b.data+128, "PE", 2);
    u32(&b, 132, (3u << 16) | (arm ? 0xaa64 : 0x14c));
    u32(&b, 148, opt | ((arm ? 0x22u : 0x103u) << 16));
    size_t o = 152, dirs = o + opt - 128;
    u32(&b, o, arm ? 0x20b : 0x10b);
    u32(&b, o+4, raw); u32(&b, o+8, 512); u32(&b, o+12, NIR_BSS_SIZE);
    u32(&b, o+16, PE_CODE_RVA + (uint32_t)entry);
    u32(&b, o+20, PE_CODE_RVA);
    if (!arm) u32(&b, o+24, 0x1000);
    u32(&b, o+(arm ? 24 : 28), NIR_TEXT_BASE);
    u32(&b, o+32, 4096); u32(&b, o+36, 512);
    u32(&b, o+40, 6); u32(&b, o+48, 6);
    u32(&b, o+56, data+NIR_BSS_SIZE); u32(&b, o+60, 1024);
    u32(&b, o+68, 3 | (arm ? 0x01400000u : 0x01000000u));
    unsigned width = arm ? 8 : 4;
    for (unsigned i = 0; i < 4; i++) u32(&b, o+72+i*width, i%2 ? 4096 : 1048576);
    u32(&b, dirs-4, 16);
    u32(&b, dirs+8, 0x1000); u32(&b, dirs+12, 40);
    u32(&b, dirs+96, PE_IAT_RVA); u32(&b, dirs+100, width*4);
    size_t s = o+opt;
    section(&b,s,".idata",0x1000,512,1024,512,0xc0000040);
    section(&b,s+40,".text",PE_CODE_RVA,(uint32_t)code->len,1536,raw,0x60000020);
    section(&b,s+80,".bss",data,NIR_BSS_SIZE,0,0,0xc0000080);
    u32(&b,1024,0x1060); u32(&b,1036,0x1080); u32(&b,1040,PE_IAT_RVA);
    memcpy(b.data+0x480,"msvcrt.dll",11);
    const char *names[] = {"_read","_write","_exit"};
    for (unsigned i = 0; i < 3; i++) {
        u32(&b,0x440+i*width,0x1090+i*16);
        u32(&b,0x460+i*width,0x1090+i*16);
        memcpy(b.data+0x492+i*16,names[i],strlen(names[i]));
    }
    if (arm) {
        /* All ARM64 references are PC-relative. Emit an empty relocation block. */
        u32(&b,dirs+40,0x10d0); u32(&b,dirs+44,12);
        u32(&b,0x4d0,PE_CODE_RVA); u32(&b,0x4d4,12);
    }
    buf_bytes(&b,code->data,code->len);
    buf_zero(&b,raw-code->len);
    return save(path,&b);
}

/* Mach-O load commands are little endian. The embedded code signature is
   big endian, including on Intel and Apple Silicon. */
static void be32(Buf *b, uint32_t x) {
    for (int i = 3; i >= 0; --i) buf_u8(b, (uint8_t)(x >> (8*i)));
}

static int sign_mach(Buf *b, uint32_t text, uint32_t slots) {
    uint32_t limit = (uint32_t)b->len, length = 96 + 32*slots;
    be32(b, 0xfade0cc0); be32(b, length+20); be32(b, 1);
    be32(b, 0); be32(b, 20);
    /* CodeDirectory v2.4, ad hoc and linker signed. */
    be32(b, 0xfade0c02); be32(b, length); be32(b, 0x20400); be32(b, 0x20002);
    be32(b, 96); be32(b, 88); be32(b, 0); be32(b, slots); be32(b, limit);
    be32(b, 0x2002000c); /* SHA-256, 4096-byte pages */
    buf_zero(b, 32);
    be32(b, 0); be32(b, text); be32(b, 0); be32(b, 1);
    buf_bytes(b, "sub\0\0\0\0", 8);
    for (uint32_t i = 0; i < limit; i += 4096) {
        char hex[65];
        if (sub_fast_sha256_hex(b->data+i, limit-i < 4096 ? limit-i : 4096, hex)) return 1;
        for (int j = 0; j < 64; j += 2) {
            unsigned byte;
            if (sscanf(hex+j, "%2x", &byte) != 1) return 1;
            buf_u8(b, (uint8_t)byte);
        }
    }
    return 0;
}

static void name16(Buf *b, const char *name) {
    buf_bytes(b, name, strlen(name));
    buf_zero(b, 16-strlen(name));
}

static void segment(Buf *b, const char *name, uint64_t addr, uint64_t size,
                    uint32_t file, uint32_t bytes, unsigned prot, uint32_t code) {
    buf_u32(b, 0x19); buf_u32(b, code ? 152 : 72);
    name16(b, name);
    buf_u64(b, addr); buf_u64(b, size); buf_u64(b, file); buf_u64(b, bytes);
    buf_u32(b, prot); buf_u32(b, prot); buf_u32(b, !!code); buf_u32(b, 0);
    if (!code) return;
    int text = prot == 5;
    name16(b, text ? "__text" : "__bss"); name16(b, name);
    buf_u64(b, addr + (text ? MACH_CODE_OFF : 0));
    buf_u64(b, text ? code : size);
    buf_u32(b, text ? MACH_CODE_OFF : 0); buf_u32(b, 4);
    buf_zero(b, 8); buf_u32(b, text ? 0x80000400 : 1); buf_zero(b, 12);
}

static void load_path(Buf *b, unsigned cmd, const char *path) {
    unsigned offset = cmd == 14 ? 12 : 24;
    unsigned size = (offset + (unsigned)strlen(path) + 8) & ~7u;
    buf_u32(b, cmd); buf_u32(b, size); buf_u32(b, offset);
    if (offset == 24) {
        buf_u32(b, 0); buf_u32(b, 0x10000); buf_u32(b, 0x10000);
    }
    buf_bytes(b, path, strlen(path));
    buf_zero(b, size-offset-strlen(path));
}

int desktop_mach(const char *path, const Buf *code, size_t entry, int arm) {
    if (code->len > MACH_DATA_OFF - MACH_CODE_OFF || entry >= code->len) return 1;
    uint32_t text = (MACH_CODE_OFF + (uint32_t)code->len + 16383) & ~16383u;
    uint32_t sig = text + 16, slots = (sig + 4095) / 4096;
    uint32_t sigsize = 116 + 32*slots;
    uint64_t data = MACH_BASE + MACH_DATA_OFF;
    Buf b;
    buf_init(&b);
    buf_u32(&b, 0xfeedfacf); buf_u32(&b, arm ? 0x100000c : 0x1000007);
    buf_u32(&b, arm ? 0 : 3); buf_u32(&b, 2);
    buf_u32(&b, 12); buf_u32(&b, 0); buf_u32(&b, 0x200085); buf_u32(&b, 0);
    segment(&b, "__PAGEZERO", 0, MACH_BASE, 0, 0, 0, 0);
    segment(&b, "__TEXT", MACH_BASE, text, 0, text, 5, (uint32_t)code->len);
    segment(&b, "__DATA", data, NIR_BSS_SIZE, text, 0, 3, 1);
    segment(&b, "__LINKEDIT", data+NIR_BSS_SIZE, (sigsize+16+16383)&~16383u,
            text, sigsize+16, 1, 0);
    buf_u32(&b, 0x80000022); buf_u32(&b, 48); buf_zero(&b, 40);
    buf_u32(&b, 2); buf_u32(&b, 24); buf_u32(&b, text); buf_u32(&b, 0);
    buf_u32(&b, text); buf_u32(&b, 16);
    buf_u32(&b, 11); buf_u32(&b, 80); buf_zero(&b, 72);
    load_path(&b, 14, "/usr/lib/dyld");
    load_path(&b, 12, "/usr/lib/libSystem.B.dylib");
    buf_u32(&b, 0x32); buf_u32(&b, 24); buf_u32(&b, 1);
    buf_u32(&b, 0xb0000); buf_u32(&b, 0xb0000); buf_u32(&b, 0);
    buf_u32(&b, 0x80000028); buf_u32(&b, 24);
    buf_u64(&b, MACH_CODE_OFF+entry); buf_u64(&b, 0);
    buf_u32(&b, 29); buf_u32(&b, 16); buf_u32(&b, sig); buf_u32(&b, sigsize);
    u32(&b, 20, (uint32_t)b.len-32);
    buf_zero(&b, MACH_CODE_OFF-b.len);
    buf_bytes(&b, code->data, code->len);
    buf_zero(&b, sig-b.len);
    if (sign_mach(&b, text, slots)) {
        buf_free(&b);
        return 1;
    }
    return save(path, &b);
}
