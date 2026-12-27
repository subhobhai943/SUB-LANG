/* Lower the shared native IR to freestanding C for Clang's Wasm and Apple
   targets. All SUB addresses are offsets, never host machine pointers. */
#include "nir.h"
#include <stdio.h>
#include <inttypes.h>

/* Stringify the small runtime so a distributed subc needs no header files. */
#define C_SOURCE(...) #__VA_ARGS__ "\n"
static const char runtime[] = C_SOURCE(
    typedef unsigned long long U;
    typedef long long I;
    typedef unsigned char Byte;
    typedef union { U u; double f; } Bits;
    static double fp(U u) { return ((Bits){.u=u}).f; }
    static U bits(double f) { return ((Bits){.f=f}).u; }
    static U to_int(double f) {
        return f >= -0x1p63 && f < 0x1p63 ? (U)(I)f : 1ULL << 63;
    }
    static U rotate(unsigned x, unsigned n) {
        return (x >> (n & 31)) | (x << ((0u-n) & 31));
    }
    static U divide(I a, I b, int rem) {
        if (!b) return rem ? (U)a : 0;
        if ((U)a == (1ULL << 63) && b == -1) return rem ? 0 : (U)a;
        return rem ? (U)(a % b) : (U)(a / b);
    }
    static Byte ram[SIZE], input[65536], output[65536];
    static unsigned written, dirty, stopped, status;
    /* Keep SUB local slots off the iOS thread stack. */
    static U locals[128][1024];
    static U fail(void) { stopped = 1; status = 70; return 0; }
    static U load(U address, unsigned width) {
        const Byte *p;
        if (address >= BASE && address - BASE <= SIZE - width)
            p = ram + (address - BASE);
        else if (address >= 1 && address <= sizeof(rom) && width <= sizeof(rom)-address+1)
            p = rom + (address - 1);
        else return fail();
        U result = 0;
        for (unsigned i=0; i<width; i++) result |= (U)p[i] << (8*i);
        return result;
    }
    static void store(U address, U value, unsigned width) {
        U offset = address - BASE;
        if (offset > SIZE - width) { fail(); return; }
        for (unsigned i=0; i<width; i++) ram[offset+i] = value >> (8*i);
        if (offset + width > dirty) dirty = offset + width;
    }
    static U write_bytes(U fd, U ptr, U count) {
        if ((fd != 1 && fd != 2) || count > sizeof(output)-written) return fail();
        for (U i=0; i<count; i++) {
            U c = load(ptr+i,1);
            if (stopped) return 0;
            output[written++] = c;
        }
        return count;
    }
    Byte *sub_input(void) { return input; }
    const Byte *sub_output(void) { return output; }
    unsigned sub_output_len(void) { return written; }
);

/* One optional UTF-8 argument, visible as args()[0]. A new invocation
   resets state and clears just the portion of the arena written last time. */
static const char entry[] = C_SOURCE(
    int sub_run(unsigned length) {
        written = status = stopped = 0;
        if (length > sizeof(input)) return 64;
        for (unsigned i=0; i<dirty; i++) ram[i]=0;
        dirty=0;
        U argv = BASE + HEAP, text = argv + 16;
        for (unsigned i=0; i<length; i++) {
            if (!input[i]) return 64;
            store(text+i,input[i],1);
        }
        store(text+length,0,1);
        store(argv+8,text,8);
        store(BASE+ARGC,length ? 2 : 1,8);
        store(BASE+ARGV,argv,8);
        store(BASE+PTRSZ,8,8);
        store(BASE+HEAP_PTR,(text+length+8)&~7ULL,8);
        start((U*)0,0);
        return status;
    }
);

/* Only compiler-generated identifiers and numeric constants enter the
   generated source. SUB string data is emitted as decimal bytes. */
static const char *const operators[] = {
    [NIR_ADD]="+", [NIR_SUB]="-", [NIR_MUL]="*", [NIR_AND]="&",
    [NIR_OR]="|", [NIR_XOR]="^", [NIR_EQ]="==", [NIR_NE]="!=",
    [NIR_ULT]="<", [NIR_LT]="<", [NIR_LE]="<=", [NIR_GT]=">", [NIR_GE]=">=",
    [NIR_FADD]="+", [NIR_FSUB]="-", [NIR_FMUL]="*", [NIR_FDIV]="/",
    [NIR_FEQ]="==", [NIR_FNE]="!=", [NIR_FLT]="<", [NIR_FLE]="<=",
    [NIR_FGT]=">", [NIR_FGE]=">="
};

static int emit_inst(FILE *out, const NirInst *in) {
    int op=in->op, d=in->dst, a=in->a, b=in->b, k=in->imm32;
    const char *sym = op <= NIR_FGE ? operators[op] : NULL;
    if (sym) {
        const char *cast = op >= NIR_FADD ? "fp" : op >= NIR_LT && op <= NIR_GE ? "(I)" : "";
        fprintf(out, "v%d=%s(%s(v%d)%s%s(v%d));\n", d,
                op >= NIR_FADD && op <= NIR_FDIV ? "bits" : "", cast,a,sym,cast,b);
        return 1;
    }
    switch (op) {
    case NIR_NOP: return 1;
    case NIR_LABEL: fprintf(out,"L%d:;\n",k); return 1;
    case NIR_JMP: fprintf(out,"goto L%d;\n",k); return 1;
    case NIR_JZ: case NIR_JNZ:
        fprintf(out,"if (%sv%d) goto L%d;\n", op==NIR_JZ?"!":"",a,k); return 1;
    case NIR_ARG: fprintf(out,"args[%d]=v%d;\n",k,a); return 1;
    case NIR_CALL: fprintf(out,"v%d=f%d(args,depth+1); if(stopped) return 0;\n",d,k); return 1;
    case NIR_RET: fprintf(out,"return v%d;\n",a); return 1;
    case NIR_STORE_LOCAL: fprintf(out,"l[%d]=v%d;\n",k,a); return 1;
    case NIR_STORE_GLOBAL:
        fprintf(out,"store(BASE+%u,v%d,8);\n",NIR_BSS_GLOBALS+8u*k,a); return 1;
    case NIR_STORE8: case NIR_STORE16: case NIR_STORE32: case NIR_STORE64:
        fprintf(out,"store(v%d+(%d),v%d,%d); if(stopped) return 0;\n",
                a,k,b,1 << (op-NIR_STORE8)); return 1;
    case NIR_SYSCALL:
        if (k == NIR_SYS_EXIT_GROUP) {
            fputs("status=(unsigned)args[0]; stopped=1; return 0;\n",out);
        } else if (k == NIR_SYS_WRITE) {
            fprintf(out,"v%d=write_bytes(args[0],args[1],args[2]); if(stopped) return 0;\n",d);
        } else {
            fprintf(stderr,"Embedded targets do not support OS service %d (file, process or network access).\n",k);
            return 0;
        }
        return 1;
    default: break;
    }
    fprintf(out,"v%d=",d);
    switch (op) {
    case NIR_MOV: fprintf(out,"v%d",a); break;
    case NIR_IMM64: fprintf(out,"%" PRIu64 "ULL",(uint64_t)in->imm64); break;
    case NIR_RODATA_ADDR: fprintf(out,"1+%d",k); break;
    case NIR_BSS_ADDR: fprintf(out,"BASE+%d",k); break;
    case NIR_LOAD_LOCAL: fprintf(out,"l[%d]",k); break;
    case NIR_LOAD_GLOBAL: fprintf(out,"load(BASE+%u,8)",NIR_BSS_GLOBALS+8u*k); break;
    case NIR_LOAD8U: case NIR_LOAD32U: case NIR_LOAD64:
        fprintf(out,"load(v%d+(%d),%d); if(stopped) return 0",a,k,
                op==NIR_LOAD8U ? 1 : op==NIR_LOAD32U ? 4 : 8); break;
    case NIR_SDIV: case NIR_SMOD: fprintf(out,"divide(v%d,v%d,%d)",a,b,op==NIR_SMOD); break;
    case NIR_UDIV: case NIR_UMOD:
        fprintf(out,"v%d?v%d%cv%d:0",b,a,op==NIR_UDIV?'/':'%',b); break;
    case NIR_NEG: case NIR_NOT: fprintf(out,"%cv%d",op==NIR_NEG?'-':'~',a); break;
    case NIR_SHL: case NIR_SHR: case NIR_SAR:
        fprintf(out,"%sv%d%s(v%d&63)",op==NIR_SAR?"(I)":"",a,op==NIR_SHL?"<<":">>",b); break;
    case NIR_ROR32: fprintf(out,"rotate(v%d,v%d)",a,b); break;
    case NIR_FNEG: fprintf(out,"v%d^(1ULL<<63)",a); break;
    case NIR_FSQRT: fprintf(out,"bits(__builtin_sqrt(fp(v%d)))",a); break;
    case NIR_I2F: fprintf(out,"bits((double)(I)v%d)",a); break;
    case NIR_F2I: fprintf(out,"to_int(fp(v%d))",a); break;
    default: fprintf(stderr,"Unsupported embedded IR opcode %d\n",op); return 0;
    }
    fputs(";\n",out);
    return 1;
}

static int emit_module(FILE *out, const NirModule *m) {
    if (m->rodata.len >= NIR_BSS_BASE || m->nglobals > (int)((NIR_BSS_HEAP_OFF-NIR_BSS_GLOBALS)/8))
        return 0;
    fprintf(out, "enum{BASE=%u,SIZE=%u,HEAP=%u,HEAP_PTR=%u,ARGC=%u,ARGV=%u,PTRSZ=%u};\n",
            NIR_BSS_BASE,NIR_BSS_SIZE,NIR_BSS_HEAP_OFF,NIR_BSS_HEAP_PTR,
            NIR_BSS_ARGC,NIR_BSS_ARGV,NIR_BSS_PTRSZ);
    fputs("static const unsigned char rom[]={",out);
    for (size_t i=0; i<m->rodata.len; i++) fprintf(out,"%u,",m->rodata.data[i]);
    fputs("0};\n",out);
    fputs(runtime,out);
    for (int i=0; i<m->nfuncs; i++)
        if (m->funcs[i].used) fprintf(out,"static U f%d(const U*,unsigned);\n",i);
    for (int i=0; i<m->nfuncs; i++) {
        const NirFunc *f=&m->funcs[i];
        if (!f->used) continue;
        fprintf(out,"static U f%d(const U *p,unsigned depth){\n",i);
        if (f->nlocals > 1024 || f->max_call_args > 16) {
            fprintf(stderr,"Embedded function exceeds frame limits.\n");
            return 0;
        }
        fprintf(out,"if(depth>=128) return fail();\n"
                    "U v0=0,v1=0,v2=0,v3=0,v4=0,v5=0,v6=0,v7=0,args[16];\n"
                    "U *l=locals[depth]; for(unsigned i=%d;i<%d;i++) l[i]=0;\n",
                f->nparams, f->nlocals);
        for (int j=0; j<f->nparams; j++) fprintf(out,"l[%d]=p[%d];\n",j,j);
        for (size_t j=0; j<f->len; j++)
            if (!emit_inst(out,&f->code[j])) return 0;
        fputs("return 0;}\n",out);
    }
    fprintf(out,"#define start f%d\n",m->entry_func);
    fputs(entry,out);
    return !ferror(out);
}

int emit_embedded_c(ASTNode *program, FILE *out) {
    NirModule m;
    int ok = nir_lower_program(program,&m,0) == 0;
    if (!ok) fprintf(stderr,"Embedded backend: %s\n",m.err);
    else ok = emit_module(out,&m);
    nir_module_free(&m);
    return ok;
}
