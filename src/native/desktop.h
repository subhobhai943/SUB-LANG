#ifndef SUB_DESKTOP_H
#define SUB_DESKTOP_H
#include "nir.h"

enum { DESK_LINUX, DESK_ANDROID, DESK_WINDOWS, DESK_MACOS };
#define PE_CODE_RVA 0x2000u
#define PE_IAT_RVA 0x1040u
#define MACH_CODE_OFF 0x4000u
#define MACH_BASE UINT64_C(0x100000000)
#define MACH_DATA_OFF 0x400000u

int desktop_check(const NirModule *m, int os, char *err, size_t size);
int desktop_pe(const char *path, const Buf *code, size_t entry, int arm);
int desktop_mach(const char *path, const Buf *code, size_t entry, int arm);
int a64_desktop_compile(ASTNode *, const char *, char *, size_t, int);
int x86_windows_compile(ASTNode *, const char *, char *, size_t);
int x64_macos_compile(ASTNode *, const char *, char *, size_t);
#endif
