# SUB Language Compiler Makefile

# Native GNU Make uses cmd recipes even when launched from an MSYS2 terminal.
# MSYS2's own make continues to use its POSIX shell.
ifeq ($(OS),Windows_NT)
    ifneq ($(or $(findstring mingw,$(MAKE_HOST)),$(findstring windows,$(MAKE_HOST)),$(if $(MSYSTEM),,native)),)
        WINDOWS_SHELL = yes
        SHELL := cmd.exe
        .SHELLFLAGS := /d /c
    endif
    ifeq ($(origin CC),default)
        CC = gcc
    endif
endif

# Use the system C compiler or respect CC from the environment.
CC ?= cc

# gnu11 rather than c11: the sources use POSIX (strdup, strcasecmp, getpid)
# and say so with _GNU_SOURCE. glibc honours that even under -std=c11, but
# MinGW keys off __STRICT_ANSI__ instead and hides those declarations, so a
# strict-ANSI build only ever worked on Linux and macOS.
CFLAGS = -Wall -Wextra -std=gnu11 -O2 -Isrc/include -Isrc/core -Isrc/codegen -Isrc/native -I.
LDFLAGS = -lm

# Portable baseline CPU target flags. Release binaries built on modern CI
# runners (e.g. x86-64-v3 / AVX2 / AVX-512 servers or newer macOS hosts) must
# run on older user hardware without SIGILL or OS-version mismatches. Callers
# who want a host-tuned local build can override via `make ARCH_CFLAGS=...`.
ifeq ($(WINDOWS_SHELL),yes)
    CC_TARGET := $(shell $(CC) -dumpmachine 2>NUL)
else
    UNAME_S := $(shell uname -s)
    UNAME_M := $(shell uname -m)
    CC_TARGET := $(shell $(CC) -dumpmachine 2>/dev/null)
endif
TARGET_ARCH := $(if $(CC_TARGET),$(CC_TARGET),$(UNAME_M))

# Vendor names and OS version suffixes differ between C and Rust triples.
target_os = $(if $(findstring mingw,$(1)),windows,$(firstword $(foreach os,windows darwin freebsd openbsd netbsd dragonfly android linux,$(if $(findstring $(os),$(1)),$(os)))))
CC_OS := $(call target_os,$(CC_TARGET))
BUILD_OS := $(or $(CC_OS),$(UNAME_S))
IS_DARWIN := $(filter darwin Darwin,$(BUILD_OS))

ifeq ($(origin ARCH_CFLAGS), undefined)
    ifneq (,$(filter x86_64% amd64%,$(TARGET_ARCH)))
        ARCH_CFLAGS = -march=x86-64 -mtune=generic
        ifneq ($(IS_DARWIN),)
            ARCH_CFLAGS += -mmacosx-version-min=10.15
            LINK_ARCH_CFLAGS = -mmacosx-version-min=10.15
        endif
    else ifneq (,$(filter aarch64% arm64%,$(TARGET_ARCH)))
        ifneq ($(IS_DARWIN),)
            ARCH_CFLAGS = -mmacosx-version-min=11.0
            LINK_ARCH_CFLAGS = -mmacosx-version-min=11.0
        else
            ARCH_CFLAGS = -march=armv8-a -mtune=generic
        endif
    else ifneq (,$(filter i386% i486% i586% i686%,$(TARGET_ARCH)))
        ARCH_CFLAGS = -march=i686 -mtune=generic
    else
        ARCH_CFLAGS =
    endif
endif

# Extra flags for callers who want to add to the build rather than replace it.
# CI uses `make EXTRA_CFLAGS=-Werror` so it never has to restate the include
# paths - restating them meant adding a source directory silently broke the
# warnings job while the ordinary build kept working.
CFLAGS += $(ARCH_CFLAGS) $(EXTRA_CFLAGS)

# Link-only flags. Passing compile-only flags (-I..., -D..., -std=gnu11,
# -march=..., -Werror) to `clang` when linking object files fails under
# `-Werror` with `-Wunused-command-line-argument`. Keep only linker-relevant
# flags (deployment target, sanitizers, debug info, -Wl,...).
LINK_CFLAGS = $(LINK_ARCH_CFLAGS) $(filter -fsanitize=% -g% -Wl% -fuse-ld=% -static -pie -no-pie -rdynamic,$(EXTRA_CFLAGS))

# Integrated Rust runtime (`Cargo.toml` + `src/runtime/*.rs`, zero external crates).
# USE_RUST=auto (default): links `libsub_runtime.a` whenever a matching host `cargo`/`rustc`
#                          toolchain is installed for the target ABI/architecture;
#                          falls back seamlessly to portable C11 otherwise.
# USE_RUST=1:              require and link the Rust runtime (`src/runtime/*.rs`).
#                          Pass `RUST_TARGET=<triple>` when cross-compiling with Rust.
# USE_RUST=0:              force the portable C11 fallback.
USE_RUST ?= auto
RUST_TARGET ?=
ifneq ($(USE_RUST),0)
    ifeq ($(WINDOWS_SHELL),yes)
        HAS_CARGO := $(shell where.exe cargo 2>NUL)
        RUSTC_HOST := $(filter %-windows-gnu %-windows-msvc %-windows-gnullvm,$(shell rustc -vV 2>NUL))
    else
        HAS_CARGO := $(shell command -v cargo 2>/dev/null)
        RUSTC_HOST := $(shell rustc -vV 2>/dev/null | sed -n 's/^host: //p')
    endif
endif
RUST_EFFECTIVE_TARGET := $(if $(RUST_TARGET),$(RUST_TARGET),$(RUSTC_HOST))

# Match architecture, OS and ABI before linking the Rust static library.
# The suffix distinguishes GNU/musl, ARM float ABIs and Windows toolchains.
target_arch = $(firstword $(subst -, ,$(1)))
target_suffix = $(lastword $(subst -, ,$(1)))
arch_alias_amd64 = x86_64
arch_alias_arm64 = aarch64
arch_alias_i386 = x86
arch_alias_i486 = x86
arch_alias_i586 = x86
arch_alias_i686 = x86
arch_alias_armv6 = arm
arch_alias_armv7 = arm
arch_alias_armv7a = arm
arch_alias_riscv32gc = riscv32
arch_alias_riscv64gc = riscv64
normalized_arch = $(or $(arch_alias_$(1)),$(1))
target_abi = $(if $(findstring mingw,$(1)),gnu,$(if $(filter linux,$(2)),$(patsubst linux,gnu,$(call target_suffix,$(1))),$(if $(filter windows,$(2)),$(call target_suffix,$(1)),default)))
CC_ABI := $(call target_abi,$(CC_TARGET),$(CC_OS))
RUST_OS := $(call target_os,$(RUST_EFFECTIVE_TARGET))
RUST_ABI := $(call target_abi,$(RUST_EFFECTIVE_TARGET),$(RUST_OS))
CC_IS_MINGW := $(and $(filter windows,$(CC_OS)),$(filter gnu gnullvm,$(CC_ABI)))
# The Makefile links GNU-style .a archives. MSVC builds use the C fallback.
RUST_LINK_SUPPORTED := $(if $(filter windows,$(CC_OS)),$(CC_IS_MINGW),yes)

CC_RUNTIME_TARGET := $(call normalized_arch,$(call target_arch,$(CC_TARGET)))/$(CC_OS)/$(CC_ABI)
RUST_RUNTIME_TARGET := $(call normalized_arch,$(call target_arch,$(RUST_EFFECTIVE_TARGET)))/$(RUST_OS)/$(RUST_ABI)

ifeq ($(USE_RUST),1)
    RUST_ENABLED = yes
else ifeq ($(USE_RUST),auto)
    ifneq ($(and $(HAS_CARGO),$(RUSTC_HOST),$(CC_OS),$(CC_ABI),$(RUST_LINK_SUPPORTED)),)
        ifeq ($(CC_RUNTIME_TARGET),$(RUST_RUNTIME_TARGET))
            RUST_ENABLED = yes
        endif
    endif
endif

# Portable baseline CPU flags for Rust runtime (never target-cpu=native).
ifneq (,$(filter x86_64% amd64%,$(TARGET_ARCH)))
    RUST_CPU_FLAGS = -C target-cpu=x86-64
else ifneq (,$(filter aarch64% arm64%,$(TARGET_ARCH)))
    RUST_CPU_FLAGS = -C target-cpu=generic
else
    RUST_CPU_FLAGS =
endif

ifneq ($(IS_DARWIN),)
    ifneq (,$(filter aarch64% arm64%,$(TARGET_ARCH)))
        RUST_ENV_PREFIX = MACOSX_DEPLOYMENT_TARGET=11.0
    else
        RUST_ENV_PREFIX = MACOSX_DEPLOYMENT_TARGET=10.15
    endif
else
    RUST_ENV_PREFIX =
endif

ifneq ($(RUST_TARGET),)
    CARGO_TARGET_FLAG = --target $(RUST_TARGET)
    SUB_RUST_LIB = target/$(RUST_TARGET)/release/libsub_runtime.a
else
    CARGO_TARGET_FLAG =
    SUB_RUST_LIB = target/release/libsub_runtime.a
endif

SUB_RUST_SRC = Cargo.toml src/runtime/lib.rs src/runtime/map.rs src/runtime/sha256.rs src/runtime/bytes.rs src/runtime/codec.rs src/runtime/json.rs src/runtime/http.rs src/runtime/math.rs src/runtime/regex.rs src/runtime/intern.rs
SUB_FAST_FALLBACK_OBJ = src/core/sub_fast_fallback.o

ifeq ($(RUST_ENABLED),yes)
    SUB_FAST_LINK = $(SUB_RUST_LIB)
    RUST_SYS_LIBS =
    ifneq ($(CC_IS_MINGW),)
        RUST_SYS_LIBS += -lws2_32 -luserenv -lbcrypt -lntdll
    else ifneq (,$(filter linux Linux,$(BUILD_OS)))
        RUST_SYS_LIBS += -ldl
    endif
else
    SUB_FAST_LINK = $(SUB_FAST_FALLBACK_OBJ)
    RUST_SYS_LIBS =
endif

# Standalone multi-architecture assembly kernels (src/native/native_asm_kernels.S
# dispatches to src/native/asm/native_asm_{x86_64,aarch64,riscv64,arm32,x86}.S).
NATIVE_ASM_OBJ = src/native/native_asm_kernels.o
# Keep native_asm_target.h feature checks consistent between C and .S.
ASFLAGS = -Isrc/native -I. $(ARCH_CFLAGS) $(filter -m% -DSUB_DISABLE_ASM%,$(EXTRA_CFLAGS))

# Retargetable multi-architecture native backends (zero GCC/as/ld required):
# Linux/Android static ELF (x86-64, AArch64, ARM32, RISC-V 64/32, x86-32)
# and Windows x86-64 standalone PE32+ (.exe) emitter.
NATIVE_BACKEND_SRC = src/native/native_asm.c src/native/x64_emit.c src/native/x64_runtime.c src/native/x64_win_runtime.c src/native/x64_codegen.c src/native/elf64.c src/native/pe64.c src/native/elf_writer.c src/native/nir_runtime.c src/native/nir_lower.c src/native/nir_opt.c src/native/desktop.c src/native/backend_a64.c src/native/backend_arm32.c src/native/backend_rv64.c src/native/backend_rv32.c src/native/backend_x86.c src/native/native_target.c

# Source files for the main compiler/transpiler (sub)
COMPILER_SRC = src/compilers/sub.c $(NATIVE_BACKEND_SRC) src/core/interpreter.c src/core/foreign.c src/core/sub_tls.c src/core/sub_db.c src/core/sub_gpu.c src/core/vm.c src/core/lexer.c src/core/module.c src/core/parser_enhanced.c src/core/semantic.c src/core/type_system.c src/codegen/codegen.c src/codegen/codegen_db.c src/codegen/codegen_json.c src/codegen/codegen_infer.c src/codegen/codegen_switch.c src/codegen/codegen_globals.c src/codegen/codegen_multilang.c src/codegen/codegen_asm.c src/codegen/codegen_css.c src/codegen/codegen_rust.c src/codegen/codegen_cpp.c src/core/utils.c
COMPILER_OBJ = $(COMPILER_SRC:.c=.o) $(NATIVE_ASM_OBJ)
COMPILER_TARGET = sub

# Source files for the native compiler (subc).
NATIVE_COMPILER_SRC = src/compilers/sub_native.c src/native/embedded.c src/native/wasm.c src/native/object.c $(NATIVE_BACKEND_SRC) src/core/interpreter.c src/core/foreign.c src/core/sub_tls.c src/core/sub_db.c src/core/sub_gpu.c src/core/vm.c src/core/lexer.c src/core/module.c src/core/parser_enhanced.c src/core/semantic.c src/core/type_system.c src/codegen/codegen.c src/codegen/codegen_db.c src/codegen/codegen_json.c src/codegen/codegen_infer.c src/codegen/codegen_switch.c src/codegen/codegen_globals.c src/codegen/codegen_multilang.c src/codegen/codegen_asm.c src/codegen/codegen_css.c src/codegen/codegen_rust.c src/codegen/codegen_cpp.c src/core/utils.c
NATIVE_COMPILER_OBJ = $(NATIVE_COMPILER_SRC:.c=.o) $(NATIVE_ASM_OBJ)
NATIVE_COMPILER_TARGET = subc

# Source files for the interpreter (subi)
INTERP_SRC = src/compilers/subi.c src/native/native_asm.c src/core/interpreter.c src/core/foreign.c src/core/sub_tls.c src/core/sub_db.c src/core/sub_gpu.c src/core/vm.c src/core/lexer.c src/core/module.c src/core/parser_enhanced.c src/core/semantic.c src/core/type_system.c src/core/utils.c src/codegen/codegen.c src/codegen/codegen_db.c src/codegen/codegen_json.c src/codegen/codegen_infer.c src/codegen/codegen_switch.c src/codegen/codegen_globals.c src/codegen/codegen_multilang.c src/codegen/codegen_asm.c src/codegen/codegen_css.c src/codegen/codegen_rust.c src/codegen/codegen_cpp.c
INTERP_OBJ = $(INTERP_SRC:.c=.o) $(NATIVE_ASM_OBJ)
INTERP_TARGET = subi

# Platform detection. Checks the compiler target first, not `uname`, so a
# cross build (e.g. x86_64-w64-mingw32-gcc on Linux) picks up the right
# define and .exe names instead of inheriting the host's Linux settings.
ifneq ($(CC_IS_MINGW),)
    CFLAGS += -DWINDOWS -D__USE_MINGW_ANSI_STDIO=1
    ifeq ($(CC_TARGET),mingw32)
        # MinGW.org's snprintf supports C99 formats, but GCC 6 checks the
        # builtin against the old MSVCRT format rules.
        CFLAGS += -fno-builtin-snprintf
    endif
    LDFLAGS += -static -lws2_32
    COMPILER_TARGET = sub.exe
    NATIVE_COMPILER_TARGET = subc.exe
    INTERP_TARGET = subi.exe
else ifeq ($(CC_OS),windows)
    CFLAGS += -DWINDOWS
    LDFLAGS += -static -lws2_32
    COMPILER_TARGET = sub.exe
    NATIVE_COMPILER_TARGET = subc.exe
    INTERP_TARGET = subi.exe
else ifneq ($(IS_DARWIN),)
    # macOS
    CFLAGS += -DMACOS
else ifneq (,$(filter linux Linux android,$(BUILD_OS)))
    # Linux
    CFLAGS += -DLINUX
    # The interpreter runs on a big-stack pthread. glibc >= 2.34 merged
    # libpthread into libc so this flag is a no-op there, but older glibc
    # (Debian 10, RHEL 8, ...) still needs it to resolve pthread_create.
    LDFLAGS += -pthread -ldl
else ifneq (,$(filter freebsd FreeBSD,$(BUILD_OS)))
    CFLAGS += -DFREEBSD -DBSD
    LDFLAGS += -pthread
else ifneq (,$(filter openbsd OpenBSD,$(BUILD_OS)))
    CFLAGS += -DOPENBSD -DBSD
    LDFLAGS += -pthread
else ifneq (,$(filter netbsd NetBSD,$(BUILD_OS)))
    CFLAGS += -DNETBSD -DBSD
    LDFLAGS += -pthread
else ifneq (,$(filter dragonfly DragonFly,$(BUILD_OS)))
    CFLAGS += -DDRAGONFLY -DBSD
    LDFLAGS += -pthread
else
    # Keep the generic C build for unrecognized platform names.
    CFLAGS += -DLINUX
endif

.PHONY: all clean test bootstrap compiler native_compiler interpreter rust-test install install-tools \
        install-doc install-desktop uninstall help

# Default target - build all three
all: compiler native_compiler interpreter
	@echo "Build complete! (runtime kernels: $(if $(filter yes,$(RUST_ENABLED)),Rust src/runtime,portable C11))"
	@echo "Compiler/Transpiler: ./$(COMPILER_TARGET)"
	@echo "Native Compiler:     ./$(NATIVE_COMPILER_TARGET)"
	@echo "Interpreter:         ./$(INTERP_TARGET)"

$(SUB_RUST_LIB): $(SUB_RUST_SRC)
ifeq ($(WINDOWS_SHELL),yes)
	@set "RUSTFLAGS=$(strip $(RUST_CPU_FLAGS) $(RUSTFLAGS))"&& cargo build --release $(CARGO_TARGET_FLAG)
else
	$(RUST_ENV_PREFIX) RUSTFLAGS="$(RUST_CPU_FLAGS) $(RUSTFLAGS)" cargo build --release $(CARGO_TARGET_FLAG)
endif

rust-test:
	cargo test

ifeq ($(WINDOWS_SHELL),yes)
    TEST_INTERP = .\$(INTERP_TARGET)
    TEST_NULL = NUL
else
    TEST_INTERP = ./$(INTERP_TARGET)
    TEST_NULL = /dev/null
endif

# Probe only for make test. A Windows Store alias can exist on PATH without Python.
ifeq ($(OS),Windows_NT)
    ifneq ($(filter test,$(MAKECMDGOALS)),)
        ifeq ($(origin PYTHON),undefined)
            PYTHON_CHECK = -c "import sys; sys.exit(sys.platform != 'win32' or sys.version_info.major != 3)" >$(TEST_NULL) 2>&1
            find_python = $(if $(shell $(1) $(PYTHON_CHECK) && echo found),$(1))
            PYTHON := $(or $(call find_python,python),$(call find_python,python3),$(call find_python,py -3))
        endif
    endif
endif
PYTHON ?= python3

# Linux x86-64 self-hosting build. Keep the seed tools untouched.
bootstrap: native_compiler interpreter
	$(PYTHON) tests/bootstrap/run_backend.py --output-dir target/bootstrap

# Run the regression and subpkg readiness test suites.
test: all
	$(if $(strip $(PYTHON)),,$(error Install Windows Python 3 or set PYTHON to its launcher))
	@$(PYTHON) tests/run_tests.py
	@$(PYTHON) tests/test_backend_selection.py
	@$(PYTHON) tests/test_desktop_native.py
	@$(PYTHON) tests/test_frontend_validation.py
	@$(PYTHON) tests/test_error_reporting.py
	@$(TEST_INTERP) tests/test_gpu.sb
	@$(PYTHON) tests/test_subpkg_ready.py
ifeq ($(OS),Windows_NT)
	@echo SKIP: native subpkg parity and allocator probes use Unix executables.
else
	@$(PYTHON) tests/test_native_subpkg_readiness.py
	@$(PYTHON) tests/test_native_allocator.py
	@$(PYTHON) tests/test_native_lifetime.py
endif

# Main compiler/transpiler
compiler: $(COMPILER_TARGET)

$(COMPILER_TARGET): $(COMPILER_OBJ) $(SUB_FAST_LINK)
	$(CC) $(LINK_CFLAGS) -o $@ $^ $(LDFLAGS) $(RUST_SYS_LIBS)

# Native compiler
native_compiler: $(NATIVE_COMPILER_TARGET)

$(NATIVE_COMPILER_TARGET): $(NATIVE_COMPILER_OBJ) $(SUB_FAST_LINK)
	$(CC) $(LINK_CFLAGS) -o $@ $^ $(LDFLAGS) $(RUST_SYS_LIBS)

# Interpreter
interpreter: $(INTERP_TARGET)

$(INTERP_TARGET): $(INTERP_OBJ) $(SUB_FAST_LINK)
	$(CC) $(LINK_CFLAGS) -o $@ $^ $(LDFLAGS) $(RUST_SYS_LIBS)

# -MMD -MP records which headers each object used, so editing a header
# rebuilds what depends on it. Without this a change to an enum in a shared
# header left already-built objects using the old numbering, and the two
# halves of the program disagreed about what the values meant.
%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

%.o: %.S
	$(CC) $(ASFLAGS) -MMD -MP -c $< -o $@

DEPS = $(COMPILER_OBJ:.o=.d) $(NATIVE_COMPILER_OBJ:.o=.d) $(INTERP_OBJ:.o=.d) $(SUB_FAST_FALLBACK_OBJ:.o=.d)
-include $(DEPS)

# Clean both executable name variants so switching toolchains leaves no stale build.
CLEAN_FILES = $(sort $(COMPILER_OBJ) $(NATIVE_COMPILER_OBJ) $(INTERP_OBJ) $(SUB_FAST_FALLBACK_OBJ) $(DEPS) \
    $(COMPILER_TARGET) $(NATIVE_COMPILER_TARGET) $(INTERP_TARGET) sub subc subi sub.exe subc.exe subi.exe)

clean:
	@echo Cleaning build artifacts...
ifeq ($(WINDOWS_SHELL),yes)
	@for %%f in ($(subst /,\,$(CLEAN_FILES)) *.o) do @if exist "%%~f" (del /f /q "%%~f" & if exist "%%~f" exit /b 1)
	@if exist target rmdir /s /q target
else
	@rm -f $(CLEAN_FILES) *.o
	@rm -rf target
endif
	@echo Clean complete.

# Install. The binaries go in bin/ and the standard library in
# lib/sub/stdlib, which is the second of the two places the module resolver
# looks for it relative to the executable -- so `import "math"` works from
# anywhere after this.
#
# This is also what the .deb and the .rpm are built from
# (installer/linux/build-deb.sh, installer/linux/sub-lang.spec, both with
# PREFIX=/usr). Reuse an existing Linux installation prefix so a source
# install updates release binaries instead of creating a second copy.
ifeq ($(OS),Windows_NT)
    INSTALL_PREFIX_DEFAULT = $(subst \,/,$(LOCALAPPDATA))/sub-lang
else ifeq ($(UNAME_S),Linux)
    ifneq ($(wildcard /usr/local/bin/sub /usr/local/bin/subc /usr/local/bin/subi),)
        INSTALL_PREFIX_DEFAULT = /usr/local
    else ifneq ($(wildcard /usr/bin/sub /usr/bin/subc /usr/bin/subi),)
        INSTALL_PREFIX_DEFAULT = /usr
    else
        INSTALL_PREFIX_DEFAULT = /usr/local
    endif
else
    INSTALL_PREFIX_DEFAULT = /usr/local
endif
PREFIX ?= $(INSTALL_PREFIX_DEFAULT)
BINDIR ?= $(PREFIX)/bin
LIBDIR ?= $(PREFIX)/lib/sub
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man/man1
DOCDIR ?= $(DATADIR)/doc/sub-lang
ICONDIR ?= $(DATADIR)/icons/hicolor

# The sizes installer/assets/make-assets.py emits.
ICON_SIZES = 16 22 24 32 48 64 128 256 512

# The freedesktop files -- the desktop entry, the MIME type and the icon
# theme -- mean nothing on macOS, and installing them there would leave
# /usr/local/share/icons/hicolor on a machine that has no such thing. So
# `install` is composed rather than monolithic, and the .pkg gets the same
# recipe as the .deb minus the part that does not apply.
ifeq ($(UNAME_S),Linux)
INSTALL_PARTS = install-tools install-doc install-desktop
else
INSTALL_PARTS = install-tools install-doc
endif

install: all $(INSTALL_PARTS)
	@echo "Installed to $(DESTDIR)$(PREFIX)"

install-tools: compiler native_compiler interpreter
ifeq ($(OS),Windows_NT)
	@$(WINDOWS_INSTALL) tools -BinDir "$(DESTDIR)$(BINDIR)" -LibDir "$(DESTDIR)$(LIBDIR)"
else
	@install -d "$(DESTDIR)$(BINDIR)"
	@install -m 755 sub subc subi "$(DESTDIR)$(BINDIR)/"
	@install -m 755 tools/subpkg "$(DESTDIR)$(BINDIR)/subpkg"
	@install -d "$(DESTDIR)$(LIBDIR)/stdlib"
	@install -m 644 stdlib/*.sb "$(DESTDIR)$(LIBDIR)/stdlib/"
	@install -d "$(DESTDIR)$(LIBDIR)/subpkg/src"
	@sed '1{/^#!/d;}' subpkg/subpkg.sb > "$(DESTDIR)$(LIBDIR)/subpkg/subpkg.sb"
	@chmod 644 "$(DESTDIR)$(LIBDIR)/subpkg/subpkg.sb"
	@install -m 644 subpkg/src/*.sb "$(DESTDIR)$(LIBDIR)/subpkg/src/"
endif

WINDOWS_INSTALL = powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File installer/windows/install-local.ps1

install-doc:
ifeq ($(OS),Windows_NT)
	@$(WINDOWS_INSTALL) docs -ManDir "$(DESTDIR)$(MANDIR)" -DocDir "$(DESTDIR)$(DOCDIR)"
else
	@install -d "$(DESTDIR)$(MANDIR)"
	@install -m 644 installer/man/sub.1 installer/man/subc.1 installer/man/subi.1 installer/man/subpkg.1 \
	         "$(DESTDIR)$(MANDIR)/"
	@install -d "$(DESTDIR)$(DOCDIR)"
	@install -m 644 README.md LICENSE "$(DESTDIR)$(DOCDIR)/"
endif

# What gives a .sb file an icon in a file manager and an application to
# open it with. The same artwork goes in under two names: sub-lang for the
# application, and text-x-sub because that is the icon name a file manager
# derives from the MIME type when it draws a .sb file.
install-desktop:
ifeq ($(OS),Windows_NT)
	@echo The Windows MSI installer provides desktop integration.
else
	@install -d "$(DESTDIR)$(DATADIR)/applications"
	@install -m 644 installer/linux/sub-lang.desktop "$(DESTDIR)$(DATADIR)/applications/"
	@install -d "$(DESTDIR)$(DATADIR)/mime/packages"
	@install -m 644 installer/linux/sub-lang-mime.xml "$(DESTDIR)$(DATADIR)/mime/packages/"
	@for s in $(ICON_SIZES); do \
	  install -d "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps" \
	             "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/mimetypes"; \
	  install -m 644 "installer/linux/icons/sub-lang-$${s}.png" \
	                 "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/sub-lang.png"; \
	  install -m 644 "installer/linux/icons/sub-lang-$${s}.png" \
	                 "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/mimetypes/text-x-sub.png"; \
	done
endif

uninstall:
ifeq ($(OS),Windows_NT)
	@$(WINDOWS_INSTALL) remove -BinDir "$(DESTDIR)$(BINDIR)" -LibDir "$(DESTDIR)$(LIBDIR)" -ManDir "$(DESTDIR)$(MANDIR)" -DocDir "$(DESTDIR)$(DOCDIR)"
else
	@rm -f "$(DESTDIR)$(BINDIR)/sub" \
	       "$(DESTDIR)$(BINDIR)/subc" \
	       "$(DESTDIR)$(BINDIR)/subi" \
	       "$(DESTDIR)$(BINDIR)/subpkg"
	@rm -rf "$(DESTDIR)$(LIBDIR)"
	@rm -f "$(DESTDIR)$(MANDIR)/sub.1" \
	       "$(DESTDIR)$(MANDIR)/subc.1" \
	       "$(DESTDIR)$(MANDIR)/subi.1" \
	       "$(DESTDIR)$(MANDIR)/subpkg.1"
	@rm -rf "$(DESTDIR)$(DOCDIR)"
	@rm -f "$(DESTDIR)$(DATADIR)/applications/sub-lang.desktop"
	@rm -f "$(DESTDIR)$(DATADIR)/mime/packages/sub-lang-mime.xml"
	@for s in $(ICON_SIZES); do \
	  rm -f "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/apps/sub-lang.png" \
	        "$(DESTDIR)$(ICONDIR)/$${s}x$${s}/mimetypes/text-x-sub.png"; \
	done
endif
	@echo "Removed from $(DESTDIR)$(PREFIX)"

# Help
help:
	@echo "SUB Language Build System"
	@echo "--------------------------"
	@echo "Targets:"
	@echo "  all              - Build all three tools (default)"
	@echo "  compiler         - Build the main compiler/transpiler (sub)"
	@echo "  native_compiler  - Build the native compiler (subc)"
	@echo "  interpreter      - Build the interpreter (subi)"
	@echo "  test             - Build and run the test suites"
	@echo "  bootstrap        - Build and verify three self-hosting stages (Linux x86-64)"
	@echo "  rust-test        - Run Rust runtime tests"
ifeq ($(OS),Windows_NT)
	@echo "  install          - Install under LOCALAPPDATA/sub-lang by default"
else
	@echo "  install          - Install to existing Linux prefix, else /usr/local"
endif
	@echo "  install-tools    - Install only the three programs and the stdlib"
	@echo "  install-doc      - Install only the manual pages and the licence"
ifneq ($(OS),Windows_NT)
	@echo "  install-desktop  - Install only the icons, .desktop and MIME files"
endif
	@echo "  uninstall        - Remove an installation"
	@echo "  clean            - Remove build artifacts"
	@echo "  help             - Show this help message"
ifeq ($(WINDOWS_SHELL),yes)
	@echo.
	@echo Usage:
	@echo   .\$(COMPILER_TARGET) hello.sb python
	@echo   .\$(NATIVE_COMPILER_TARGET) hello.sb hello
	@echo   .\$(INTERP_TARGET) hello.sb
else
	@echo ""
	@echo "Usage:"
	@echo "  ./$(COMPILER_TARGET) hello.sb python      # transpile to hello.py"
	@echo "  ./$(NATIVE_COMPILER_TARGET) hello.sb hello      # compile to native binary"
	@echo "  ./$(INTERP_TARGET) hello.sb            # interpret directly"
endif
