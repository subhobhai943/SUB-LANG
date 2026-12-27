/* ========================================
   SUB Language - Native Compiler Driver
   Direct native compilation, embedded targets and optional host C builds
   File: sub_native.c
   ======================================== */

#define _GNU_SOURCE
#include "sub_compiler.h"
#include "module.h"
#include "codegen_cpp.h"
#include "codegen_infer.h"
#include "native.h"
#include "logo.h"
#include "windows_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#ifdef _WIN32
#include <process.h>
#include <io.h>
#else
#include <unistd.h>
#include <sys/wait.h>
#endif

/* Helper: derive output name from input filename, or use user_out if provided */
static void derive_output_name(const char *input, const char *user_out,
                               char *out, size_t n) {
    if (user_out && *user_out) {
        strncpy(out, user_out, n - 1);
        out[n - 1] = '\0';
        return;
    }
    const char *base = input;
    for (const char *p = input; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    strncpy(out, base, n - 1);
    out[n - 1] = '\0';
    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
}

/* Print usage. main() prints the banner already, so this must not repeat it. */
void print_usage_native(const char *prog_name) {
    printf("Usage: %s <input.sb> [options]\n\n", prog_name);
    printf("Output Options:\n");
    printf("  -o <file>          Output filename (default: derived from input)\n\n");
    printf("Backend:\n");
    printf("  --native           Require direct machine code (default where supported).\n");
    printf("  --via-c            Explicitly generate C and build with $CC.\n");
    printf("  --target <name>    Native CPU/OS target (zero GCC/MinGW/NDK required):\n");
    printf("                       x86_64-linux    (amd64-linux)\n");
    printf("                       aarch64-linux   (arm64-linux)\n");
    printf("                       arm32-linux     (arm-linux, armv7-linux)\n");
    printf("                       riscv64-linux   (riscv-linux)\n");
    printf("                       riscv32-linux   (rv32-linux)\n");
    printf("                       x86-linux       (i386-linux)\n");
    printf("                       x86_64-windows  (win64, windows -> standalone .exe)\n");
    printf("                       aarch64-android (arm64-v8a)\n");
    printf("                       arm32-android   (armeabi-v7a)\n");
    printf("                       x86_64-android  (amd64-android)\n");
    printf("                       x86-android     (i386-android)\n");
    printf("                       riscv64-android (rv64-android, experimental)\n\n");
    printf("  Direct WebAssembly and native objects (objects require shared LLVM):\n");
    printf("                       wasm32 (wasm)       standalone .wasm module\n");
    printf("                       arm64-ios (ios)     iOS device .o\n");
    printf("                       arm64-ios-simulator or x86_64-ios-simulator .o\n");
    printf("                       arm64-macos, x86_64-macos, arm64-windows, x86-windows\n");
    printf("                       {x86_64,aarch64}-{freebsd,netbsd,openbsd}, x86_64-dragonfly\n");
    printf("                       <cpu>-linux-object (see docs/EMBEDDED.md)\n");
    printf("Optimization (--via-c and native objects):\n");
    printf("  -O0 -O1 -O2 -O3    Optimization level\n\n");
    printf("Debug:\n");
    printf("  -v, --verbose      Verbose output\n\n");
    printf("Examples:\n");
    printf("  %s hello.sb                             # Native binary for host OS/CPU\n", prog_name);
    printf("  %s hello.sb --target x86_64-windows     # Standalone Windows .exe (no MinGW)\n", prog_name);
    printf("  %s hello.sb --target aarch64-android    # Standalone Android ARM64 binary (no NDK)\n", prog_name);
    printf("  %s hello.sb --target aarch64-linux      # Cross-compile for Linux ARM64\n", prog_name);
    printf("  %s hello.sb -o myapp                    # Custom output name\n\n", prog_name);
}

/* Where the two backends agree: read the file, lex, parse, check.
   Returns the AST, or NULL after reporting why not. Both `tokens` and
   `source` are handed back so the caller can free them in the right order -
   AST nodes borrow strings from the token array. */
static ASTNode* front_end(const char *input_file, bool verbose,
                          Token **tokens_out, int *ntok_out, char **source_out) {
    FILE *f = fopen(input_file, "rb");
    if (!f) { fprintf(stderr, "Cannot open: %s\n", input_file); return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) {
        fprintf(stderr, "Error: Failed to seek file %s\n", input_file);
        fclose(f); return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fprintf(stderr, "Error: Failed to determine file size for %s\n", input_file);
        fclose(f); return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fprintf(stderr, "Error: Failed to rewind file %s\n", input_file);
        fclose(f); return NULL;
    }
    char *source = malloc((size_t)sz + 1);
    if (!source) {
        fprintf(stderr, "Error: Out of memory reading %s\n", input_file);
        fclose(f); return NULL;
    }
    size_t read_size = fread(source, 1, (size_t)sz, f);
    fclose(f);
    if (read_size != (size_t)sz) {
        fprintf(stderr, "Error: Failed to read complete file %s\n", input_file);
        free(source); return NULL;
    }
    source[read_size] = '\0';

    if (verbose) printf("[1/4] Lexing...\n");
    diag_set_source(input_file, source);
    int ntok;
    Token *tokens = lexer_tokenize(source, &ntok);
    if (!tokens) { diag_clear_source(); free(source); return NULL; }

    if (verbose) printf("[2/4] Parsing...\n");
    module_reset();
    module_set_source(input_file);
    ASTNode *ast = parser_parse(tokens, ntok);
    module_set_source(NULL);
    if (!ast) {
        fprintf(stderr, "Parsing failed.\n");
        diag_clear_source();
        lexer_free_tokens(tokens, ntok); free(source);
        return NULL;
    }

    if (verbose) printf("[3/4] Semantic analysis...\n");
    if (!semantic_analyze(ast)) {
        fprintf(stderr, "Semantic analysis failed.\n");
        diag_clear_source();
        parser_free_ast(ast); lexer_free_tokens(tokens, ntok); free(source);
        return NULL;
    }
    diag_clear_source();

    infer_function_signatures(ast);
    *tokens_out = tokens;
    *ntok_out   = ntok;
    *source_out = source;
    return ast;
}

/* Backend selection. `native` means "emit machine code from this process";
   `via_c` means "write C and hand it to a C compiler". */
typedef enum { BACKEND_AUTO, BACKEND_NATIVE, BACKEND_VIA_C } Backend;

/* Append the platform's executable suffix unless it is already there. */
static void with_exe_suffix(const char *name, char *out, size_t n) {
    const char *ext = sub_host_exe_suffix();
    size_t name_len = strlen(name), ext_len = strlen(ext);
    int has_ext = (ext_len > 0 && name_len >= ext_len &&
                   strcmp(name + name_len - ext_len, ext) == 0);
    snprintf(out, n, "%s%s", name, has_ext ? "" : ext);
}

/* Run the C compiler as a process rather than as a shell command line.
   Handing a string to system() meant quoting the paths, and any character
   the shell treats specially had to be rejected outright - which refused
   every absolute Windows path, because "D:/..." contains a colon. Spawning
   the compiler directly removes the quoting and the need to filter at all:
   there is no shell to inject into. */
static int invoke_cc(const char **argv, FILE *src) {
    const char *cc = argv[0];
#ifdef _WIN32
    /* Quote arguments containing whitespace or quotes for Windows _spawnvp. */
    const char *qargv[24];
    char *owned[24];
    int n = 0;
    for (; argv[n] && n < 23; n++) {
        const char *a = argv[n];
        int need_q = (!*a || strchr(a, ' ') || strchr(a, '\t') || strchr(a, '"'));
        if (!need_q) {
            qargv[n] = a;
            owned[n] = NULL;
        } else {
            size_t len = strlen(a);
            char *q = malloc(len * 2 + 4);
            if (!q) { qargv[n] = a; owned[n] = NULL; continue; }
            size_t j = 0;
            q[j++] = '"';
            for (size_t i = 0; i < len; i++) {
                if (a[i] == '"') q[j++] = '\\';
                q[j++] = a[i];
            }
            q[j++] = '"';
            q[j] = '\0';
            qargv[n] = q;
            owned[n] = q;
        }
    }
    qargv[n] = NULL;
    int saved = src ? _dup(0) : -1;
    intptr_t rc = -1;
    if (!src || (saved >= 0 && _dup2(_fileno(src), 0) == 0))
        rc = _spawnvp(_P_WAIT, cc, qargv);
    if (saved >= 0) { _dup2(saved, 0); _close(saved); }
    for (int i = 0; i < n; i++) free(owned[i]);
    return rc < 0 ? 127 : (int)rc;
#else
    pid_t pid = fork();
    if (pid < 0) return 127;
    if (pid == 0) {
        if (src && dup2(fileno(src), STDIN_FILENO) < 0) _exit(127);
        execvp(cc, (char *const *)argv);
        _exit(127);              /* only reached when cc is not on PATH */
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return 127;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 127;
#endif
}

static int run_cc(const char *cc, const char *opt,
                  const char *out, const char *src) {
#ifdef __linux__
    const char *argv[] = { cc, opt, "-o", out, src, "-lm", "-ldl", NULL };
#elif defined(_WIN32)
    const char *argv[] = { cc, opt, "-o", out, src, "-lm", "-lws2_32", NULL };
#else
    const char *argv[] = { cc, opt, "-o", out, src, "-lm", NULL };
#endif
    return invoke_cc(argv, NULL);
}

typedef struct {
    const char *name, *triple, *suffix;
} EmbeddedTarget;

static const EmbeddedTarget *embedded_target(const char *name) {
    static const EmbeddedTarget targets[] = {
        {"arm64-macos", "arm64-apple-macos11", ".o"},
        {"x86_64-macos", "x86_64-apple-macos11", ".o"},
        {"arm64-windows", "aarch64-pc-windows-msvc", ".obj"},
        {"aarch64-windows", "aarch64-pc-windows-msvc", ".obj"},
        {"x86-windows", "i686-pc-windows-msvc", ".obj"},
        {"x86_64-freebsd", "x86_64-unknown-freebsd", ".o"},
        {"aarch64-freebsd", "aarch64-unknown-freebsd", ".o"},
        {"x86_64-openbsd", "x86_64-unknown-openbsd", ".o"},
        {"aarch64-openbsd", "aarch64-unknown-openbsd", ".o"},
        {"x86_64-netbsd", "x86_64-unknown-netbsd", ".o"},
        {"aarch64-netbsd", "aarch64-unknown-netbsd", ".o"},
        {"x86_64-dragonfly", "x86_64-unknown-dragonfly", ".o"},
        {"mips-linux-object", "mips-unknown-linux-gnu", ".o"},
        {"mipsel-linux-object", "mipsel-unknown-linux-gnu", ".o"},
        {"mips64-linux-object", "mips64-unknown-linux-gnu", ".o"},
        {"mips64el-linux-object", "mips64el-unknown-linux-gnu", ".o"},
        {"powerpc-linux-object", "powerpc-unknown-linux-gnu", ".o"},
        {"powerpc64-linux-object", "powerpc64-unknown-linux-musl", ".o"},
        {"powerpc64le-linux-object", "powerpc64le-unknown-linux-gnu", ".o"},
        {"loongarch64-linux-object", "loongarch64-unknown-linux-gnu", ".o"},
        {"s390x-linux-object", "s390x-unknown-linux-gnu", ".o"},
        {"sparc64-linux-object", "sparcv9-unknown-linux-gnu", ".o"},
        {"x86_64-linux-object", "x86_64-unknown-linux-gnu", ".o"},
        {"aarch64-linux-object", "aarch64-unknown-linux-gnu", ".o"},
        {"wasm", "wasm32-unknown-unknown", ".wasm"},
        {"wasm32", "wasm32-unknown-unknown", ".wasm"},
        {"ios", "arm64-apple-ios15.0", ".o"},
        {"arm64-ios", "arm64-apple-ios15.0", ".o"},
        {"aarch64-ios", "arm64-apple-ios15.0", ".o"},
        {"ios-simulator", "arm64-apple-ios15.0-simulator", ".o"},
        {"arm64-ios-simulator", "arm64-apple-ios15.0-simulator", ".o"},
        {"x86_64-ios-simulator", "x86_64-apple-ios15.0-simulator", ".o"}
    };
    if (name)
        for (size_t i = 0; i < sizeof(targets)/sizeof(targets[0]); i++)
            if (!strcmp(name, targets[i].name)) return &targets[i];
    return NULL;
}

int emit_embedded_c(ASTNode *program, FILE *out);
int object_available(void);
int object_compile(ASTNode *, const char *, const char *, int);
int wasm_compile(ASTNode *program, const char *path);

static bool use_object_backend(const EmbeddedTarget *target) {
    return !strstr(target->triple, "-ios") || object_available() || getenv("SUB_LLVM");
}

static int build_embedded(ASTNode *ast, const EmbeddedTarget *target,
                          const char *out, int level) {
    if (!strcmp(target->suffix, ".wasm")) return wasm_compile(ast,out);
    if (use_object_backend(target))
        return object_compile(ast,target->triple,out,level);
    FILE *src = tmpfile();
    if (!src) { perror("Cannot open temporary compiler input"); return 1; }
    if (!emit_embedded_c(ast, src) || fflush(src) || fseek(src, 0, SEEK_SET)) {
        fclose(src);
        fprintf(stderr, "Failed to generate embedded module.\n");
        return 1;
    }
    const char *cc = getenv("SUB_CLANG");
    if (!cc || !*cc) cc = "clang";
    const char *opts[] = {"-O0","-O1","-O2","-O3"};
    const char *argv[22] = {cc,"-target",target->triple,"-std=c11",
        "-ffreestanding","-fno-math-errno","-ffp-contract=off",opts[level]};
    int n = 8;
    argv[n++] = "-c";
    argv[n++] = "-o"; argv[n++] = out;
    argv[n++] = "-x"; argv[n++] = "c"; argv[n++] = "-";
    int rc = invoke_cc(argv, src);
    fclose(src);
    if (rc) fprintf(stderr, "Cannot build %s. Check SUB_CLANG and the Clang target toolchain.\n", target->name);
    return rc;
}

static int build_via_c(ASTNode *ast, const char *out_with_ext,
                       bool verbose, int opt_level, const char *cc) {
    if (verbose) printf("[4/4] Generating C and invoking the host compiler...\n");
    char *c_code = codegen_generate(ast, sub_host_platform());
    if (!c_code) { fprintf(stderr, "Code generation failed.\n"); return 1; }

    char tmp_c[512];
#ifdef _WIN32
    const char *tdir = getenv("TEMP");
    if (!tdir || !*tdir) tdir = getenv("TMP");
    if (tdir && *tdir)
        snprintf(tmp_c, sizeof(tmp_c), "%s\\sub_tmp_%d.c", tdir, (int)_getpid());
    else
        snprintf(tmp_c, sizeof(tmp_c), "sub_tmp_%d.c", (int)_getpid());
#else
    const char *tdir = getenv("TMPDIR");
    if (tdir && *tdir)
        snprintf(tmp_c, sizeof(tmp_c), "%s/sub_tmp_%d.c", tdir, (int)getpid());
    else
        snprintf(tmp_c, sizeof(tmp_c), "/tmp/sub_tmp_%d.c", (int)getpid());
#endif
    FILE *cf = fopen(tmp_c, "w");
    if (!cf) { free(c_code); fprintf(stderr, "Cannot write temp file.\n"); return 1; }
    fputs(c_code, cf); fclose(cf); free(c_code);

    const char *opt = opt_level >= 2 ? "-O2" : opt_level == 1 ? "-O1" : "-O0";
    int ret = run_cc(cc, opt, out_with_ext, tmp_c);
    remove(tmp_c);
    if (ret != 0) {
        fprintf(stderr, "Compilation failed. Make sure %s is installed "
                        "(set CC to choose a different compiler).\n", cc);
        return 1;
    }
    return 0;
}

static const char *g_native_target = NULL;
static bool        g_user_specified_out = false;

static bool is_windows_target_name(const char *t) {
    if (!t) return false;
    return !strcmp(t, "x86_64-windows") || !strcmp(t, "amd64-windows") ||
           !strcmp(t, "x64-windows")    || !strcmp(t, "win64") ||
           !strcmp(t, "windows")        || !strcmp(t, "x86_64-win64");
}

static bool needs_host_compiler(Backend backend) {
    return backend == BACKEND_AUTO && !g_native_target && !native_host_target();
}

int compile_to_native(const char *input_file, const char *output_name,
                      bool verbose, int opt_level, Backend backend) {
    if (!output_name || !*output_name) {
        fprintf(stderr, "Error: empty output name.\n");
        return 1;
    }

    Token *tokens = NULL; int ntok = 0; char *source = NULL;
    ASTNode *ast = front_end(input_file, verbose, &tokens, &ntok, &source);
    if (!ast) return 1;

    const EmbeddedTarget *embedded = embedded_target(g_native_target);
    char out_with_ext[512];
    if (embedded && !g_user_specified_out) {
        snprintf(out_with_ext, sizeof(out_with_ext), "%s%s", output_name, embedded->suffix);
    } else if (g_native_target) {
        if (is_windows_target_name(g_native_target) && !g_user_specified_out) {
            size_t len = strlen(output_name);
            int has_exe = (len >= 4 && strcasecmp(output_name + len - 4, ".exe") == 0);
            snprintf(out_with_ext, sizeof(out_with_ext), "%s%s",
                     output_name, has_exe ? "" : ".exe");
        } else {
            /* Explicit cross-target with -o or non-Windows target: honor verbatim. */
            snprintf(out_with_ext, sizeof(out_with_ext), "%s", output_name);
        }
    } else {
        with_exe_suffix(output_name, out_with_ext, sizeof(out_with_ext));
    }

    int rc = 1;
    int used_native = 0;

    if (embedded) {
        if (backend == BACKEND_NATIVE && strcmp(embedded->suffix, ".wasm") &&
            !use_object_backend(embedded)) {
            fprintf(stderr, "--native requires shared LLVM for iOS. Set SUB_LLVM.\n");
        } else {
            rc = build_embedded(ast, embedded, out_with_ext, opt_level);
        }
    } else if (backend == BACKEND_VIA_C) {
        rc = build_via_c(ast, out_with_ext, verbose, opt_level, sub_host_cc());
    } else if (needs_host_compiler(backend)) {
        /* GCC is the Windows host toolchain. Other hosts without an
           emitter default to Clang unless CC is set. */
#ifdef _WIN32
        const char *cc = sub_host_cc();
#else
        const char *cc = getenv("CC");
        if (!cc || !*cc) cc = "clang";
#endif
        fprintf(stderr, "No native host emitter. Building via C with %s. "
                        "Use --native to require direct output.\n", cc);
        rc = build_via_c(ast, out_with_ext, verbose, opt_level, cc);
    } else {
        const char *target = g_native_target ? g_native_target : native_host_target();
        if (verbose) printf("[4/4] Emitting native machine code (%s)...\n", target ? target : "host");
        char why[256] = "";
        rc = native_compile_target(ast, out_with_ext, why, sizeof(why), target);
        used_native = rc == 0;
        if (rc != 0) {
            fprintf(stderr, "%s\n", why);
            if (g_native_target)
                fprintf(stderr, "Cross-compiling to %s failed.\n", g_native_target);
            else if (target)
                fprintf(stderr, "For a host build with a C compiler, explicitly pass --via-c.\n");
        }
    }

    parser_free_ast(ast);
    lexer_free_tokens(tokens, ntok);
    free(source);

    if (rc == 0)
        printf("\u2705 Compiled: %s%s\n", out_with_ext,
               used_native ? "  (native backend, no C compiler used)" : "");
    return rc;
}

/* Target type classification */
typedef enum {
    TARGET_KIND_PLATFORM,
    TARGET_KIND_LANGUAGE
} TargetKind;

typedef struct {
    const char *name;
    TargetKind kind;
    Platform platform;
    const char *extension;
    const char *run_hint;
} TargetDescriptor;

static const TargetDescriptor* lookup_target_native(const char *name) {
    static const TargetDescriptor targets[] = {
        {"interpret",  TARGET_KIND_PLATFORM, PLATFORM_LINUX,   "",       "Interpret directly"},
        {"run",        TARGET_KIND_PLATFORM, PLATFORM_LINUX,   "",       "Interpret directly"},
        {"android",    TARGET_KIND_PLATFORM, PLATFORM_ANDROID, ".java",  "javac SubProgram.java"},
        {"ios",        TARGET_KIND_PLATFORM, PLATFORM_IOS,     ".swift", "swiftc output.swift -o program && ./program"},
        {"web",        TARGET_KIND_PLATFORM, PLATFORM_WEB,     ".html",  "Open output.html in a web browser"},
        {"windows",    TARGET_KIND_PLATFORM, PLATFORM_WINDOWS, ".c",     "cc output.c -o program && program.exe"},
        {"macos",      TARGET_KIND_PLATFORM, PLATFORM_MACOS,   ".c",     "cc output.c -o program && ./program"},
        {"linux",      TARGET_KIND_PLATFORM, PLATFORM_LINUX,   ".c",     "cc output.c -o program && ./program"},
        {"python",     TARGET_KIND_LANGUAGE, 0, ".py",    "python3 output.py"},
        {"py",         TARGET_KIND_LANGUAGE, 0, ".py",    "python3 output.py"},
        {"javascript", TARGET_KIND_LANGUAGE, 0, ".js",    "node output.js"},
        {"js",         TARGET_KIND_LANGUAGE, 0, ".js",    "node output.js"},
        {"typescript", TARGET_KIND_LANGUAGE, 0, ".ts",    "tsc output.ts && node output.js"},
        {"ts",         TARGET_KIND_LANGUAGE, 0, ".ts",    "tsc output.ts && node output.js"},
        {"java",       TARGET_KIND_LANGUAGE, 0, ".java",  "javac SubProgram.java && java SubProgram"},
        {"c",          TARGET_KIND_LANGUAGE, PLATFORM_LINUX, ".c", "cc output.c -o program && ./program"},
        {"cpp",        TARGET_KIND_LANGUAGE, PLATFORM_LINUX, ".cpp", "c++ output.cpp -o program && ./program"},
        {"c++",        TARGET_KIND_LANGUAGE, PLATFORM_LINUX, ".cpp", "c++ output.cpp -o program && ./program"},
        {"rust",       TARGET_KIND_LANGUAGE, 0, ".rs",    "rustc output.rs && ./output"},
        {"rs",         TARGET_KIND_LANGUAGE, 0, ".rs",    "rustc output.rs && ./output"},
        {"go",         TARGET_KIND_LANGUAGE, 0, ".go",    "go run output.go"},
        {"golang",     TARGET_KIND_LANGUAGE, 0, ".go",    "go run output.go"},
        {"swift",      TARGET_KIND_LANGUAGE, 0, ".swift", "swiftc output.swift -o program && ./program"},
        {"kotlin",     TARGET_KIND_LANGUAGE, 0, ".kt",    "kotlinc output.kt -include-runtime -d output.jar && java -jar output.jar"},
        {"kt",         TARGET_KIND_LANGUAGE, 0, ".kt",    "kotlinc output.kt -include-runtime -d output.jar && java -jar output.jar"},
        {"ruby",       TARGET_KIND_LANGUAGE, 0, ".rb",    "ruby output.rb"},
        {"rb",         TARGET_KIND_LANGUAGE, 0, ".rb",    "ruby output.rb"},
        {"assembly",   TARGET_KIND_LANGUAGE, 0, ".s",     "cc output.s -o output -lm && ./output"},
        {"asm",        TARGET_KIND_LANGUAGE, 0, ".s",     "cc output.s -o output -lm && ./output"},
        {"css",        TARGET_KIND_LANGUAGE, 0, ".css",   "(link in HTML or open in browser)"},
    };
    static const int target_count = sizeof(targets) / sizeof(targets[0]);
    for (int i = 0; i < target_count; i++) {
        if (strcasecmp(name, targets[i].name) == 0) {
            return &targets[i];
        }
    }
    return NULL;
}

extern char* codegen_python(ASTNode *ast, const char *source);
extern char* codegen_javascript(ASTNode *ast, const char *source);
extern char* codegen_typescript(ASTNode *ast, const char *source);
extern char* codegen_java(ASTNode *ast, const char *source);
extern char* codegen_swift(ASTNode *ast, const char *source);
extern char* codegen_kotlin(ASTNode *ast, const char *source);
extern char* codegen_rust(ASTNode *ast, const char *source);
extern char* codegen_go(ASTNode *ast, const char *source);
extern char* codegen_ruby(ASTNode *ast, const char *source);
extern char* codegen_assembly(ASTNode *ast, const char *source);
extern char* codegen_css(ASTNode *ast, const char *source);
char* read_file(const char *filename) {
    FILE *file = fopen(filename, "rb");
    if (!file) {
        fprintf(stderr, "Error: Cannot open file %s\n", filename);
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fprintf(stderr, "Error: Failed to seek file %s\n", filename);
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0) {
        fprintf(stderr, "Error: Failed to read file size for %s\n", filename);
        fclose(file);
        return NULL;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fprintf(stderr, "Error: Failed to rewind file %s\n", filename);
        fclose(file);
        return NULL;
    }
    char *content = malloc((size_t)size + 1);
    if (!content) {
        fclose(file);
        return NULL;
    }
    size_t read_size = fread(content, 1, (size_t)size, file);
    fclose(file);
    if (read_size != (size_t)size) {
        fprintf(stderr, "Error: Failed to read complete file %s\n", filename);
        free(content);
        return NULL;
    }
    content[read_size] = '\0';
    return content;
}

void write_file(const char *filename, const char *content) {
    FILE *file = fopen(filename, "w");
    if (!file) {
        fprintf(stderr, "Error: Cannot write to file %s\n", filename);
        return;
    }
    fputs(content, file);
    fclose(file);
}

static char* generate_language_code_native(const char *name, ASTNode *ast, const char *source) {
    infer_function_signatures(ast);
    if (strcasecmp(name, "c") == 0) return codegen_generate(ast, sub_host_platform());
    if (strcasecmp(name, "cpp") == 0 || strcasecmp(name, "c++") == 0) return codegen_cpp_generate(ast, source);
    if (strcasecmp(name, "typescript") == 0 || strcasecmp(name, "ts") == 0) return codegen_typescript(ast, source);
    if (strcasecmp(name, "python") == 0     || strcasecmp(name, "py") == 0)     return codegen_python(ast, source);
    if (strcasecmp(name, "javascript") == 0 || strcasecmp(name, "js") == 0)     return codegen_javascript(ast, source);
    if (strcasecmp(name, "java") == 0)                                          return codegen_java(ast, source);
    if (strcasecmp(name, "swift") == 0)                                         return codegen_swift(ast, source);
    if (strcasecmp(name, "kotlin") == 0     || strcasecmp(name, "kt") == 0)     return codegen_kotlin(ast, source);
    if (strcasecmp(name, "rust") == 0       || strcasecmp(name, "rs") == 0)     return codegen_rust(ast, source);
    if (strcasecmp(name, "go") == 0         || strcasecmp(name, "golang") == 0) return codegen_go(ast, source);
    if (strcasecmp(name, "ruby") == 0       || strcasecmp(name, "rb") == 0)     return codegen_ruby(ast, source);
    if (strcasecmp(name, "assembly") == 0   || strcasecmp(name, "asm") == 0)    return codegen_assembly(ast, source);
    if (strcasecmp(name, "css") == 0)                                           return codegen_css(ast, source);
    return NULL;
}

static void get_output_basename_native(const char *input_file, char *out, size_t n) {
    const char *base = input_file;
    for (const char *p = input_file; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    strncpy(out, base, n - 1);
    out[n - 1] = '\0';
    char *dot = strrchr(out, '.');
    if (dot && (strcmp(dot, ".sb") == 0 || strcmp(dot, ".sub") == 0))
        *dot = '\0';
}

int main(int argc, char *argv[]) {
    sub_console_init_utf8();
    printf(SUB_LOGO);

    if (argc < 2) {
        print_usage_native(argv[0]);
        return 1;
    }

    /* Asking for help is not an error, so it exits 0 - `subc --help` used to
       report failure, which makes it unusable as a CI liveness check. */
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_usage_native(argv[0]);
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("subc %s\n", SUB_VERSION);
        return 0;
    }

    const char *input_file = argv[1];

    if (argc > 2 && argv[2][0] != '-') {
        // Run transpiler/interpreter driver instead
        const char *target_str = argv[2];
        
        // Direct interpreter run
        if (strcasecmp(target_str, "interpret") == 0 || strcasecmp(target_str, "run") == 0) {
            printf("Interpreting %s...\n\n", input_file);
            extern int interpret_file(const char *path);
            extern void interp_set_args(int argc, char **argv);
            interp_set_args(argc - 1, argv + 1);
            return interpret_file(input_file);
        }
        
        const TargetDescriptor *target = lookup_target_native(target_str);
        if (!target) {
            fprintf(stderr, "Error: Unknown target '%s'\n", target_str);
            return 1;
        }
        
        printf("Compiling %s for %s...\n\n", input_file, target_str);
        char *source = read_file(input_file);
        if (!source) return 1;
        
        int token_count;
        Token *tokens = lexer_tokenize(source, &token_count);
        if (!tokens) { free(source); return 1; }
        ASTNode *ast = parser_parse(tokens, token_count);
        if (!ast) {
            fprintf(stderr, "Parsing failed.\n");
            free(source);
            lexer_free_tokens(tokens, token_count);
            return 1;
        }
        
        if (!semantic_analyze(ast)) {
            fprintf(stderr, "Semantic analysis failed\n");
            free(source);
            lexer_free_tokens(tokens, token_count);
            parser_free_ast(ast);
            return 1;
        }
        
        char *output_code = NULL;
        if (target->kind == TARGET_KIND_PLATFORM) {
            infer_function_signatures(ast);
            output_code = codegen_generate(ast, target->platform);
        } else {
            output_code = generate_language_code_native(target_str, ast, source);
        }
        
        if (!output_code) {
            fprintf(stderr, "Code generation failed\n");
            free(source);
            lexer_free_tokens(tokens, token_count);
            parser_free_ast(ast);
            return 1;
        }
        
        char output_file[256];
        char base_name[256];
        get_output_basename_native(input_file, base_name, sizeof(base_name));
        if (argc > 3) {
            snprintf(output_file, sizeof(output_file), "%s", argv[3]);
        } else if ((target->kind == TARGET_KIND_LANGUAGE &&
                    strcasecmp(target_str, "java") == 0) ||
                   (target->kind == TARGET_KIND_PLATFORM &&
                    target->platform == PLATFORM_ANDROID)) {
            snprintf(output_file, sizeof(output_file), "SubProgram%s", target->extension);
        } else {
            snprintf(output_file, sizeof(output_file), "%s%s", base_name, target->extension);
        }
        write_file(output_file, output_code);
        
        printf("\n\u2713 Compilation successful!\n");
        printf("\u2713 Output written to: %s\n", output_file);
        
        // If it is the Linux or Windows platform target, emit standalone native machine code directly (zero GCC/MinGW!)
        if (target->kind == TARGET_KIND_PLATFORM && target->platform == PLATFORM_LINUX) {
            char bin_name[512];
            snprintf(bin_name, sizeof(bin_name), "%s", base_name);
            char why[256] = "";
            const char *ht = native_host_target();
            const char *linux_target = (ht && strstr(ht, "-linux")) ? ht : "x86_64-linux";
            if (native_compile_target(ast, bin_name, why, sizeof(why), linux_target) == 0) {
                printf("\u2705 Native machine code compiled directly: ./%s (no C compiler used)\n", bin_name);
            } else {
                fprintf(stderr, "Native compilation failed: %s\n", why);
            }
        } else if (target->kind == TARGET_KIND_PLATFORM && target->platform == PLATFORM_WINDOWS) {
            char bin_name[512];
            snprintf(bin_name, sizeof(bin_name), "%s.exe", base_name);
            char why[256] = "";
            if (native_compile_target(ast, bin_name, why, sizeof(why), "x86_64-windows") == 0) {
                printf("\u2705 Native Windows PE32+ executable compiled directly: %s (no C compiler/MinGW used)\n", bin_name);
            } else {
                fprintf(stderr, "Native Windows compilation failed: %s\n", why);
            }
        } else if (target->kind == TARGET_KIND_PLATFORM && target->platform == PLATFORM_MACOS) {
            char bin_name[512];
            snprintf(bin_name, sizeof(bin_name), "%s", base_name);
            printf("\nCompiling intermediate C code to native machine code...\n");
            int ret = run_cc(sub_host_cc(), "-O2", bin_name, output_file);
            if (ret == 0) {
                printf("\u2705 Machine code compiled successfully: ./%s\n", bin_name);
            } else {
                fprintf(stderr, "Warning: %s compilation failed. Make sure it "
                                "is installed.\n", sub_host_cc());
            }
        } else {
            printf("\nNext steps:\n");
            printf("  %s\n", target->run_hint);
        }
        
        free(source);
        lexer_free_tokens(tokens, token_count);
        parser_free_ast(ast);
        free(output_code);
        return 0;
    }

    const char *user_out = NULL;
    bool verbose = false;
    int opt_level = 2;
    Backend backend = BACKEND_AUTO;
    
    // Parse command line options
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            user_out = argv[++i];
            g_user_specified_out = true;
        } else if (strcmp(argv[i], "-O0") == 0) {
            opt_level = 0;
        } else if (strcmp(argv[i], "-O1") == 0) {
            opt_level = 1;
        } else if (strcmp(argv[i], "-O2") == 0) {
            opt_level = 2;
        } else if (strcmp(argv[i], "-O3") == 0) {
            opt_level = 3;
        } else if (strcmp(argv[i], "--native") == 0) {
            if (backend == BACKEND_VIA_C) {
                fprintf(stderr, "--native and --via-c are mutually exclusive.\n");
                return 1;
            }
            backend = BACKEND_NATIVE;
        } else if (strcmp(argv[i], "--via-c") == 0) {
            if (backend == BACKEND_NATIVE) {
                fprintf(stderr, "--native and --via-c are mutually exclusive.\n");
                return 1;
            }
            backend = BACKEND_VIA_C;
        } else if (strcmp(argv[i], "--target") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '-') {
                fprintf(stderr, "--target requires a target name (e.g. aarch64-linux)\n");
                return 1;
            }
            g_native_target = argv[++i];
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (backend == BACKEND_VIA_C && g_native_target) {
        fprintf(stderr, "--via-c builds for the host only. Omit --target.\n");
        return 1;
    }
    char output_name[512];
    derive_output_name(input_file, user_out, output_name, sizeof(output_name));

    if (verbose) {
        const EmbeddedTarget *t = embedded_target(g_native_target);
        printf("[Input]   %s\n", input_file);
        printf("[Mode]    %s\n",
               t && !strcmp(t->suffix, ".wasm") ? "direct WebAssembly" :
               t ? (use_object_backend(t) ? "native object via LLVM" : "iOS compatibility via Clang") :
               (backend == BACKEND_VIA_C || needs_host_compiler(backend))
                   ? "C backend + host compiler" :
               "direct machine code");
        printf("[Output]  %s\n\n", output_name);
    }
    
    return compile_to_native(input_file, output_name, verbose, opt_level, backend);
}
