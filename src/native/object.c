/* NIR -> LLVM IR -> target object using the optional LLVM C API.
   All identifiers are compiler-owned. Guest addresses are checked offsets. */
#include "nir.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define TokenType SubWin32TokenType
#include <windows.h>
#undef TokenType
#undef ERROR
#undef CONST
#undef IN
#undef OUT
#undef DELETE
#undef VOID
#undef interface
#define symbol(h, n) GetProcAddress((HMODULE)(h), n)
#define open_library(n) LoadLibraryA(n)
#define LOAD_SYMBOL(dst, h, n)                                                                         \
    do {                                                                                                \
        FARPROC proc = symbol(h, n);                                                                    \
        _Static_assert(sizeof(dst) == sizeof(proc), "Windows function pointer sizes differ");          \
        if (proc)                                                                                       \
            memcpy(&(dst), &proc, sizeof(dst));                                                          \
    } while (0)
#else
#include <dlfcn.h>
#define symbol(h, n) dlsym(h, n)
#define open_library(n) dlopen(n, RTLD_NOW | RTLD_LOCAL)
#define LOAD_SYMBOL(dst, h, n) ((dst) = (__typeof__(dst))symbol(h, n))
#endif

static void *library(void) {
    static void *handle;
    if (handle)
        return handle;
    const char *path = getenv("SUB_LLVM");
    if (path && *path)
        return handle = open_library(path);
    const char *names[] = {
        "libLLVM.so",    "libLLVM-21.so", "libLLVM-20.so", "libLLVM-19.so", "libLLVM-18.so",
        "libLLVM-17.so", "libLLVM.dylib", "LLVM-C.dll",    "LLVM.dll",      NULL};
    for (int i = 0; names[i]; i++)
        if ((handle = open_library(names[i])))
            break;
    return handle;
}

/* Avoid a build or startup dependency on LLVM. Only load the stable C
   interface when the user requests an object. */
#define API(ret, name, ...)                                                                             \
    ret (*name)(__VA_ARGS__) = NULL;                                                                    \
    LOAD_SYMBOL(name, h, #name);                                                                        \
    if (!name) {                                                                                        \
        fprintf(stderr, "Missing LLVM API: %s\n", #name);                                               \
        return 1;                                                                                       \
    }
static int compile_ir(Buf *ir, const char *arch, const char *triple, const char *path, int level) {
    void *h = library();
    if (!h) {
        fprintf(stderr,
                "Native objects require shared LLVM 17 or newer. Set SUB_LLVM to the library path.\n");
        return 1;
    }
    const char *parts[] = {"TargetInfo", "Target", "TargetMC", "AsmPrinter"};
    for (int i = 0; i < 4; i++) {
        char name[96];
        snprintf(name, sizeof name, "LLVMInitialize%s%s", arch, parts[i]);
        void (*init)(void) = NULL;
        LOAD_SYMBOL(init, h, name);
        if (!init) {
            fprintf(stderr, "LLVM lacks %s\n", name);
            return 1;
        }
        init();
    }
    API(void *, LLVMContextCreate, void)
    API(void, LLVMContextDispose, void *)
    API(void *, LLVMCreateMemoryBufferWithMemoryRangeCopy, const char *, size_t, const char *)
    API(int, LLVMParseIRInContext, void *, void *, void **, char **)
    API(int, LLVMVerifyModule, void *, int, char **)
    API(int, LLVMGetTargetFromTriple, const char *, void **, char **)
    API(void *, LLVMCreateTargetMachine, void *, const char *, const char *, const char *, int, int, int)
    API(int, LLVMTargetMachineEmitToFile, void *, void *, const char *, int, char **)
    API(void, LLVMDisposeTargetMachine, void *)
    API(void, LLVMDisposeMessage, char *)
    API(void, LLVMDisposeModule, void *)
    API(void *, LLVMCreatePassBuilderOptions, void)
    API(void, LLVMDisposePassBuilderOptions, void *)
    API(void *, LLVMRunPasses, void *, const char *, void *, void *)
    API(void, LLVMConsumeError, void *)
    void *ctx = LLVMContextCreate(), *mod = NULL, *target = NULL, *tm = NULL;
    char *err = NULL;
    int rc = 1;
    void *buf = LLVMCreateMemoryBufferWithMemoryRangeCopy((char *)ir->data, ir->len, "sub");
    if (LLVMParseIRInContext(ctx, buf, &mod, &err))
        goto done;
    if (LLVMVerifyModule(mod, 2, &err))
        goto done;
    if (err) {
        LLVMDisposeMessage(err);
        err = NULL;
    }
    if (LLVMGetTargetFromTriple(triple, &target, &err))
        goto done;
    const char *features = !strcmp(arch, "LoongArch") ? "+f,+d" : "";
    tm = LLVMCreateTargetMachine(target, triple, "", features, level, 2, 0);
    if (!tm)
        goto done;
    if (level) {
        void *opts = LLVMCreatePassBuilderOptions();
        void *error = LLVMRunPasses(mod, "function(mem2reg,simplifycfg)", tm, opts);
        LLVMDisposePassBuilderOptions(opts);
        if (error) {
            LLVMConsumeError(error);
            goto done;
        }
    }
    rc = LLVMTargetMachineEmitToFile(tm, mod, path, 1, &err);
done:
    if (rc)
        fprintf(stderr, "Object generation for %s failed: %.500s\n", triple, err ? err : "LLVM error");
    if (err)
        LLVMDisposeMessage(err);
    if (tm)
        LLVMDisposeTargetMachine(tm);
    if (mod)
        LLVMDisposeModule(mod);
    LLVMContextDispose(ctx);
    return rc;
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void emit(Buf *out, const char *fmt, ...) {
    char line[1024];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    if (n < 0 || n >= (int)sizeof line)
        abort();
    buf_bytes(out, line, n);
}
#define IR(...) #__VA_ARGS__ "\n"
// clang-format off
static const char runtime[]=IR(
 @input = internal global [65536 x i8] zeroinitializer
 @output = internal global [65536 x i8] zeroinitializer
 @written = internal global i32 0
 @status = internal global i32 0
 @stop = internal global i1 false
 @dirty = internal global i64 0
 @frames = internal global [131072 x i64] zeroinitializer
 declare void @llvm.memset.p0.i64(ptr,i8,i64,i1)
 declare double @llvm.sqrt.f64(double)
 declare i32 @llvm.fshr.i32(i32,i32,i32)
 declare i64 @llvm.bswap.i64(i64)
 declare i32 @llvm.bswap.i32(i32)
 declare i16 @llvm.bswap.i16(i16)
 define ptr @sub_input(){ret ptr @input}
 define ptr @sub_output(){ret ptr @output}
 define i32 @sub_output_len(){%n=load i32,ptr @written ret i32 %n}
 define internal void @fail(){
 store i32 70,ptr @status store i1 true,ptr @stop ret void
 }
 define internal ptr @address(i64 %a,i64 %w,i1 %write){
 %offset=sub i64 %a,8388608
 %limit=sub i64 67108864,%w
 %valid=icmp ule i64 %offset,%limit
 br i1 %valid,label %ram,label %checkrom
 ram:
 %end=add i64 %offset,%w
 %prev=load i64,ptr @dirty
 %high=icmp ugt i64 %end,%prev
 %update=and i1 %write,%high
 %new=select i1 %update,i64 %end,i64 %prev
 store i64 %new,ptr @dirty
 %p=getelementptr i8,ptr @arena,i64 %offset
 ret ptr %p
 checkrom:
 %idx=sub i64 %a,1
 %size=load i64,ptr @romsize
 %fits=icmp uge i64 %size,%w
 %last=sub i64 %size,%w
 %inside=icmp ule i64 %idx,%last
 %ok=and i1 %fits,%inside
 %read=xor i1 %write,true
 %allowed=and i1 %ok,%read
 br i1 %allowed,label %rom,label %bad
 rom:
 %r=getelementptr i8,ptr @data,i64 %idx
 ret ptr %r
 bad:
 call void @fail()
 ret ptr null
 }
 define internal i64 @write(i64 %fd,i64 %a,i64 %count){
 %used=load i32,ptr @written
 %remaining=sub i32 65536,%used
 %left=zext i32 %remaining to i64
 %fits=icmp ule i64 %count,%left
 %d=sub i64 %fd,1
 %good=icmp ult i64 %d,2
 %ok=and i1 %fits,%good
 br i1 %ok,label %check,label %bad
 bad: call void @fail() ret i64 0
 check:
 %empty=icmp eq i64 %count,0
 br i1 %empty,label %done,label %copy
 copy:
 %src=call ptr @address(i64 %a,i64 %count,i1 false)
 %invalid=icmp eq ptr %src,null
 br i1 %invalid,label %bad,label %loop
 loop:
 %i=phi i32 [0,%copy],[%next,%loop]
 %from=getelementptr i8,ptr %src,i32 %i
 %ch=load i8,ptr %from
 %j=add i32 %used,%i
 %to=getelementptr i8,ptr @output,i32 %j
 store i8 %ch,ptr %to
 %next=add i32 %i,1
 %n=trunc i64 %count to i32
 %end=icmp eq i32 %next,%n
 br i1 %end,label %finish,label %loop
 finish:
 %total=add i32 %used,%n
 store i32 %total,ptr @written
 br label %done
 done: ret i64 %count
 }
);
_Static_assert(NIR_BSS_BASE==8388608 && NIR_BSS_SIZE==67108864 && NIR_BSS_HEAP_OFF==65536,
 "Update object runtime memory layout");
static const char run[]=IR(
 define i32 @sub_run(i32 %len){
 store i32 0,ptr @written
 store i32 0,ptr @status
 store i1 false,ptr @stop
 %oversize=icmp ugt i32 %len,65536
 br i1 %oversize,label %invalid,label %prepare
 invalid: ret i32 64
 prepare:
 %prev=load i64,ptr @dirty
 call void @llvm.memset.p0.i64(ptr @arena,i8 0,i64 %prev,i1 false)
 %n=zext i32 %len to i64
 %end=add i64 %n,65553
 store i64 %end,ptr @dirty
 %empty=icmp eq i32 %len,0
 br i1 %empty,label %init,label %copy
 copy:
 %i=phi i32 [0,%prepare],[%next,%more]
 %src=getelementptr i8,ptr @input,i32 %i
 %ch=load i8,ptr %src
 %nul=icmp eq i8 %ch,0
 br i1 %nul,label %invalid,label %more
 more:
 %idx=add i32 %i,65552
 %dst=getelementptr i8,ptr @arena,i32 %idx
 store i8 %ch,ptr %dst
 %next=add i32 %i,1
 %last=icmp eq i32 %next,%len
 br i1 %last,label %init,label %copy
 init:
 %argc=select i1 %empty,i64 1,i64 2
 %after=add i64 %n,8454168
 %heap=and i64 %after,-8
 call void @put(i64 0,i64 %heap)
 call void @put(i64 8,i64 %argc)
 call void @put(i64 16,i64 8454144)
 call void @put(i64 32,i64 8)
 call void @put(i64 65544,i64 8454160)
 call i64 @start(i32 0,ptr null)
 %rc=load i32,ptr @status
 ret i32 %rc
 }
);
// clang-format on
static const char *const ops[NIR_SYSCALL + 1] = {
    [NIR_ADD] = "add",   [NIR_SUB] = "sub",   [NIR_MUL] = "mul",   [NIR_AND] = "and",
    [NIR_OR] = "or",     [NIR_XOR] = "xor",   [NIR_SDIV] = "sdiv", [NIR_SMOD] = "srem",
    [NIR_UDIV] = "udiv", [NIR_UMOD] = "urem", [NIR_SHL] = "shl",   [NIR_SHR] = "lshr",
    [NIR_SAR] = "ashr",  [NIR_EQ] = "eq",     [NIR_NE] = "ne",     [NIR_LT] = "slt",
    [NIR_LE] = "sle",    [NIR_GT] = "sgt",    [NIR_GE] = "sge",    [NIR_ULT] = "ult",
    [NIR_FADD] = "fadd", [NIR_FSUB] = "fsub", [NIR_FMUL] = "fmul", [NIR_FDIV] = "fdiv",
    [NIR_FEQ] = "oeq",   [NIR_FNE] = "une",   [NIR_FLT] = "olt",   [NIR_FLE] = "ole",
    [NIR_FGT] = "ogt",   [NIR_FGE] = "oge"};
#define line(...) emit(out, __VA_ARGS__)
static int inst(Buf *out, const NirInst *in, int j, int be) {
    int o = in->op, k = in->imm32, a = in->a, b = in->b, d = in->dst;
    if (o == NIR_LABEL) {
        line("br label %%L%d\nL%d:\n", k, k);
        return 1;
    }
    if (o == NIR_JMP) {
        line("br label %%L%d\nnext%d:\n", k, j);
        return 1;
    }
    if (o == NIR_NOP)
        return 1;
    // Local temporaries use a unique suffix per instruction. mem2reg
    // constructs SSA phi nodes for the virtual registers at control joins.
    line("%%a%d=load i64,ptr %%r%d\n%%b%d=load i64,ptr %%r%d\n", j, a, j, b);
    if (o >= NIR_FADD && o <= NIR_FGE)
        line("%%x%d=bitcast i64 %%a%d to double\n%%y%d=bitcast i64 %%b%d to double\n", j, j, j, j);
    int check = 0;
    switch (o) {
    case NIR_JZ:
    case NIR_JNZ:
        line("%%z%d=icmp %s i64 %%a%d,0\nbr i1 %%z%d,label %%L%d,label %%next%d\nnext%d:\n", j,
             o == NIR_JZ ? "eq" : "ne", j, j, k, j, j);
        return 1;
    case NIR_RET:
        line("ret i64 %%a%d\nnext%d:\n", j, j);
        return 1;
    case NIR_ARG:
        line("store i64 %%a%d,ptr %%arg%d\n", j, k);
        return 1;
    case NIR_CALL:
        line("%%v%d=call i64 @f%d(i32 %%dep,ptr %%args)\n", j, k);
        check = 1;
        break;
    case NIR_STORE_LOCAL:
        line("store i64 %%a%d,ptr %%l%d\n", j, k);
        return 1;
    case NIR_LOAD_LOCAL:
        line("%%v%d=load i64,ptr %%l%d\n", j, k);
        break;
    case NIR_STORE_GLOBAL:
    case NIR_LOAD_GLOBAL:
    case NIR_LOAD8U:
    case NIR_LOAD32U:
    case NIR_LOAD64:
    case NIR_STORE8:
    case NIR_STORE16:
    case NIR_STORE32:
    case NIR_STORE64: {
        int store = o == NIR_STORE_GLOBAL || o >= NIR_STORE8,
            global = o == NIR_STORE_GLOBAL || o == NIR_LOAD_GLOBAL;
        int w = global             ? 8
                : store            ? 1 << (o - NIR_STORE8)
                : o == NIR_LOAD8U  ? 1
                : o == NIR_LOAD32U ? 4
                                   : 8;
        if (global)
            line("%%addr%d=add i64 0,%u\n", j, NIR_BSS_BASE + NIR_BSS_GLOBALS + 8u * k);
        else
            line("%%addr%d=add i64 %%a%d,%d\n", j, j, k);
        line("%%p%d=call ptr @address(i64 %%addr%d,i64 %d,i1 %d)\n%%bad%d=icmp eq ptr %%p%d,null\nbr i1 "
             "%%bad%d,label %%halt,label %%safe%d\nsafe%d:\n",
             j, j, w, store, j, j, j, j, j);
        int bits = w * 8;
        if (store) {
            line("%%raw%d=%s i64 %%%c%d%s\n", j, w == 8 ? "add" : "trunc", global ? 'a' : 'b', j,
                 w == 8   ? ",0"
                 : w == 1 ? " to i8"
                 : w == 2 ? " to i16"
                          : " to i32");
        } else
            line("%%raw%d=load i%d,ptr %%p%d,align 1\n", j, bits, j);
        const char *name = "raw";
        if (be && w > 1) {
            line("%%swap%d=call i%d @llvm.bswap.i%d(i%d %%raw%d)\n", j, bits, bits, bits, j);
            name = "swap";
        }
        if (store) {
            line("store i%d %%%s%d,ptr %%p%d,align 1\n", bits, name, j, j);
            return 1;
        }
        line("%%v%d=%s i%d %%%s%d%s\n", j, w == 8 ? "add" : "zext", bits, name, j,
             w == 8 ? ",0" : " to i64");
        break;
    }
    case NIR_IMM64:
    case NIR_BSS_ADDR:
    case NIR_RODATA_ADDR:
        line("%%v%d=add i64 0,%" PRId64 "\n", j,
             o == NIR_IMM64 ? in->imm64 : (int64_t)(o == NIR_BSS_ADDR ? NIR_BSS_BASE : 1) + k);
        break;
    case NIR_MOV:
    case NIR_NOT:
    case NIR_NEG:
        line("%%v%d=%s,%%a%d\n", j,
             o == NIR_MOV   ? "add i64 0"
             : o == NIR_NOT ? "xor i64 -1"
                            : "sub i64 0",
             j);
        break;
    case NIR_SDIV:
    case NIR_SMOD:
    case NIR_UDIV:
    case NIR_UMOD:
        line("%%zero%d=icmp eq i64 %%b%d,0\n%%minus%d=icmp eq i64 %%b%d,-1\n", j, j, j, j);
        line("%%div%d=select i1 %%zero%d,i64 1,i64 %%b%d\n", j, j, j);
        if (o == NIR_SDIV || o == NIR_SMOD) {
            line("%%divs%d=select i1 %%minus%d,i64 1,i64 %%div%d\n%%quot%d=%s i64 %%a%d,%%divs%d\n", j,
                 j, j, j, ops[o], j, j);
            if (o == NIR_SDIV)
                line("%%neg%d=sub i64 0,%%a%d\n%%res%d=select i1 %%minus%d,i64 %%neg%d,i64 "
                     "%%quot%d\n%%v%d=select i1 %%zero%d,i64 0,i64 %%res%d\n",
                     j, j, j, j, j, j, j, j, j);
            else
                line("%%v%d=select i1 %%zero%d,i64 %%a%d,i64 %%quot%d\n", j, j, j, j);
        } else
            line("%%quot%d=%s i64 %%a%d,%%div%d\n%%v%d=select i1 %%zero%d,i64 0,i64 %%quot%d\n", j,
                 ops[o], j, j, j, j, j);
        break;
    case NIR_SHL:
    case NIR_SHR:
    case NIR_SAR:
        line("%%shift%d=and i64 %%b%d,63\n%%v%d=%s i64 %%a%d,%%shift%d\n", j, j, j, ops[o], j, j);
        break;
    case NIR_ROR32:
        line("%%x%d=trunc i64 %%a%d to i32\n%%y%d=trunc i64 %%b%d to i32\n%%rot%d=call i32 "
             "@llvm.fshr.i32(i32 %%x%d,i32 %%x%d,i32 %%y%d)\n%%v%d=zext i32 %%rot%d to i64\n",
             j, j, j, j, j, j, j, j, j, j);
        break;
    case NIR_F2I:
        line("%%lo%d=fcmp oge double %%x%d,0xC3E0000000000000\n%%hi%d=fcmp olt double "
             "%%x%d,0x43E0000000000000\n%%valid%d=and i1 %%lo%d,%%hi%d\n%%int%d=fptosi double %%x%d to "
             "i64\n%%v%d=select i1 %%valid%d,i64 %%int%d,i64 -9223372036854775808\n",
             j, j, j, j, j, j, j, j, j, j, j, j);
        break;
    case NIR_SYSCALL:
        line("%%fd%d=load i64,ptr %%arg0\n", j);
        if (k == NIR_SYS_EXIT_GROUP) {
            line("%%rc%d=trunc i64 %%fd%d to i32\nstore i32 %%rc%d,ptr @status\nstore i1 true,ptr "
                 "@stop\nret i64 0\nnext%d:\n",
                 j, j, j, j);
            return 1;
        }
        if (k != NIR_SYS_WRITE) {
            fprintf(stderr, "Unsupported object OS service %d\n", k);
            return 0;
        }
        line("%%s%d=load i64,ptr %%arg1\n%%n%d=load i64,ptr %%arg2\n%%v%d=call i64 @write(i64 "
             "%%fd%d,i64 %%s%d,i64 %%n%d)\n",
             j, j, j, j, j, j);
        check = 1;
        break;
    default:
        if (o >= NIR_EQ && o <= NIR_ULT)
            line("%%t%d=icmp %s i64 %%a%d,%%b%d\n%%v%d=zext i1 %%t%d to i64\n", j, ops[o], j, j, j, j);
        else if (o >= NIR_FEQ && o <= NIR_FGE)
            line("%%t%d=fcmp %s double %%x%d,%%y%d\n%%v%d=zext i1 %%t%d to i64\n", j, ops[o], j, j, j,
                 j);
        else if (o >= NIR_FADD && o <= NIR_I2F) {
            if (o == NIR_I2F)
                line("%%t%d=sitofp i64 %%a%d to double\n", j, j);
            else if (o == NIR_FNEG)
                line("%%t%d=fneg double %%x%d\n", j, j);
            else if (o == NIR_FSQRT)
                line("%%t%d=call double @llvm.sqrt.f64(double %%x%d)\n", j, j);
            else
                line("%%t%d=%s double %%x%d,%%y%d\n", j, ops[o], j, j);
            line("%%v%d=bitcast double %%t%d to i64\n", j, j);
        } else if (o <= NIR_SYSCALL && ops[o])
            line("%%v%d=%s i64 %%a%d,%%b%d\n", j, ops[o], j, j);
        else
            return 0;
    }
    if (check)
        line("%%stop%d=load i1,ptr @stop\nbr i1 %%stop%d,label %%halt,label %%next%d\nnext%d:\n", j, j,
             j, j);
    line("store i64 %%v%d,ptr %%r%d\n", j, d);
    return 1;
}
// A foreign function receives a pointer only if there is a terminator
// within the same checked guest range. Borrowed strings expire on return.
// clang-format off
static const char strings[]=IR(
 define internal ptr @cstring(i64 %a){
 %p=call ptr @address(i64 %a,i64 1,i1 false)
 %bad=icmp eq ptr %p,null
 br i1 %bad,label %invalid,label %scan
 scan:
 %i=phi i64 [%a,%0],[%next,%read]
 %ptr=call ptr @address(i64 %i,i64 1,i1 false)
 %missing=icmp eq ptr %ptr,null
 br i1 %missing,label %invalid,label %read
 read:
 %ch=load i8,ptr %ptr
 %end=icmp eq i8 %ch,0
 %next=add i64 %i,1
 br i1 %end,label %done,label %scan
 invalid: ret ptr null
 done: ret ptr %p
 }
);

// clang-format on
static const char *abi_type(char c) {
    return c == 's' ? "ptr" : c == 'd' ? "double" : c == 'i' ? "i64" : "i32";
}
static void emit_import(Buf *out, const NirFunc *f, int i) {
    const char *sig = f->signature;
    int managed = strchr("SOA", sig[0]) != NULL;
    const char *result = managed ? "i64" : abi_type(sig[0]);
    line("declare %s @%s(", result, f->link_name);
    if (managed)
        line("ptr,ptr");
    for (int j = 0; j < f->nparams; j++)
        line("%s%s", j || managed ? "," : "", abi_type(sig[j + 1]));
    line(")\ndefine internal i64 @f%d(i32 %%depth,ptr %%args){\n", i);
    for (int j = 0; j < f->nparams; j++) {
        line("%%p%d=getelementptr i64,ptr %%args,i32 %d\n%%v%d=load i64,ptr %%p%d\n", j, j, j, j);
        switch (sig[j + 1]) {
        case 's':
            line("%%a%d=call ptr @cstring(i64 %%v%d)\n%%bad%d=icmp eq ptr %%a%d,null\nbr i1 "
                 "%%bad%d,label %%fail,label %%next%d\nnext%d:\n",
                 j, j, j, j, j, j, j);
            break;
        case 'i':
            line("%%a%d=add i64 %%v%d,0\n", j, j);
            break;
        case 'd':
            line("%%a%d=bitcast i64 %%v%d to double\n", j, j);
            break;
        default:
            line("%%a%d=trunc i64 %%v%d to i32\n", j, j);
        }
    }
    line("%%value=call %s @%s(", result, f->link_name);
    if (managed)
        line("ptr @arena,ptr @dirty");
    for (int j = 0; j < f->nparams; j++)
        line("%s%s %%a%d", j || managed ? "," : "", abi_type(sig[j + 1]), j);
    line(")\n");
    switch (sig[0]) {
    case 'S':
    case 'O':
    case 'A':
        line("%%res=add i64 %%value,0\n%%empty=icmp eq i64 %%res,0\nbr i1 %%empty,label "
             "%%badresult,label %%success\nbadresult: call void @fail() ret i64 0\nsuccess:\n");
        break;
    case 'd':
        line("%%res=bitcast double %%value to i64\n");
        break;
    case 'i':
        line("%%res=add i64 %%value,0\n");
        break;
    case 'b':
        line("%%ok=icmp ne i32 %%value,0\n%%res=zext i1 %%ok to i64\n");
        break;
    default:
        line("%%res=sext i32 %%value to i64\n");
    }
    line("ret i64 %%res\nfail: ret i64 0\n}\n");
}

static int generate(Buf *out, const NirModule *m, const char *triple, int be) {
    if (m->rodata.len + 1 >= NIR_BSS_BASE ||
        m->nglobals > (int)((NIR_BSS_HEAP_OFF - NIR_BSS_GLOBALS) / 8))
        return 0;
    line("target triple = \"%s\"\n", triple);
    line("@arena = internal global [%u x i8] zeroinitializer,align 8\n", NIR_BSS_SIZE);
    line("@romsize=internal constant i64 %" PRIu64 "\n@data=internal constant [%" PRIu64 " x i8] c\"",
         (uint64_t)(m->rodata.len + 1), (uint64_t)(m->rodata.len + 1));
    for (size_t i = 0; i < m->rodata.len; i++)
        line("\\%02X", m->rodata.data[i]);
    line("\\00\"\n");
    buf_bytes(out, runtime, strlen(runtime));
    buf_bytes(out, strings, strlen(strings));
    line("define internal void @put(i64 %%offset,i64 %%v){\n%%p=getelementptr i8,ptr @arena,i64 "
         "%%offset\n");
    if (be)
        line("%%sw=call i64 @llvm.bswap.i64(i64 %%v)\n");
    line("store i64 %%%s,ptr %%p,align 1\nret void\n}\n", be ? "sw" : "v");
    for (int i = 0; i < m->nfuncs; i++) {
        const NirFunc *f = &m->funcs[i];
        if (!f->used)
            continue;
        if (f->link_name) {
            emit_import(out, f, i);
            continue;
        }
        if (f->nlocals > 1024 || f->max_call_args > 16 || f->nparams > 16)
            return 0;
        line("define internal i64 @f%d(i32 %%depth,ptr %%params){\n", i);
        for (int j = 0; j < 8; j++)
            line("%%r%d=alloca i64\nstore i64 0,ptr %%r%d\n", j, j);
        line("%%args=alloca [16 x i64]\ncall void @llvm.memset.p0.i64(ptr %%args,i8 0,i64 128,i1 "
             "false)\n");
        for (int j = 0; j < 16; j++)
            line("%%arg%d=getelementptr i64,ptr %%args,i32 %d\n", j, j);
        line("%%dep=add i32 %%depth,1\n%%deep=icmp uge i32 %%depth,128\nbr i1 %%deep,label %%bad,label "
             "%%body\nbad: call void @fail()\nbr label %%halt\nhalt: ret i64 0\nbody:\n");
        line("%%off=mul i32 %%depth,1024\n%%frame=getelementptr i64,ptr @frames,i32 %%off\n");
        for (int j = 0; j < f->nlocals; j++) {
            line("%%l%d=getelementptr i64,ptr %%frame,i32 %d\n", j, j);
            if (j < f->nparams)
                line("%%q%d=getelementptr i64,ptr %%params,i32 %d\n%%param%d=load i64,ptr %%q%d\nstore "
                     "i64 %%param%d,ptr %%l%d\n",
                     j, j, j, j, j, j);
            else
                line("store i64 0,ptr %%l%d\n", j);
        }
        for (size_t j = 0; j < f->len; j++)
            if (!inst(out, &f->code[j], j, be))
                return 0;
        line("ret i64 0\n}\n");
    }
    line("define internal i64 @start(i32 %%depth,ptr %%p){%%v=call i64 @f%d(i32 0,ptr null) ret i64 "
         "%%v}\n",
         m->entry_func);
    buf_bytes(out, run, strlen(run));
    return 1;
}
int object_available(void) { return library() != NULL; }
int object_compile(ASTNode *ast, const char *triple, const char *path, int level) {
    static const struct {
        const char *cpu, *backend;
        int be;
    } cpus[] = {{"x86_64", "X86", 0},        {"i686", "X86", 0},
                {"arm64", "AArch64", 0},     {"aarch64", "AArch64", 0},
                {"mips64el", "Mips", 0},     {"mipsel", "Mips", 0},
                {"mips", "Mips", 1},         {"mips64", "Mips", 1},
                {"powerpc", "PowerPC", 1},   {"powerpc64le", "PowerPC", 0},
                {"powerpc64", "PowerPC", 1}, {"sparcv9", "Sparc", 1},
                {"s390x", "SystemZ", 1},     {"loongarch64", "LoongArch", 0}};
    const char *arch = NULL;
    int be = 0;
    for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; i++) {
        size_t n = strlen(cpus[i].cpu);
        if (!strncmp(triple, cpus[i].cpu, n) && triple[n] == '-') {
            arch = cpus[i].backend;
            be = cpus[i].be;
            break;
        }
    }
    if (!arch)
        return 1;
    NirModule m;
    Buf ir = {0};
    int rc = 1;
    if (nir_lower_object(ast, &m))
        fprintf(stderr, "Object backend: %s\n", m.err);
    else if (!generate(&ir, &m, triple, be))
        fprintf(stderr, "Cannot generate object IR.\n");
    else
        rc = compile_ir(&ir, arch, triple, path, level);
    buf_free(&ir);
    nir_module_free(&m);
    return rc;
}
