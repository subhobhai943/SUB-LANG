/* ============================================================
   SUB Language - Cross-Platform GPU Compute Subsystem
   Runtime dynamic loading for Vulkan / OpenCL / CUDA with a
   portable multi-arch CPU fallback (zero external link flags).
   ============================================================ */

#define _GNU_SOURCE
#include "sub_fast.h"
#include "sub_gpu.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define GPU_CALL __stdcall
static void *gpu_dlopen(const char *name) { return (void *)LoadLibraryA(name); }
static void *gpu_dlsym(void *h, const char *sym) { return (void *)GetProcAddress((HMODULE)h, sym); }
static void  gpu_dlclose(void *h) { if (h) FreeLibrary((HMODULE)h); }
#else
#include <dlfcn.h>
#define GPU_CALL
static void *gpu_dlopen(const char *name) { return dlopen(name, RTLD_LAZY | RTLD_LOCAL); }
static void *gpu_dlsym(void *h, const char *sym) { return dlsym(h, sym); }
static void  gpu_dlclose(void *h) { if (h) dlclose(h); }
#endif

static SubGpuInfo g_gpu_info;
static int g_gpu_probed = 0;

/* Minimal ABI-compatible Vulkan structs for headless compute device discovery */
typedef struct {
    uint32_t    sType;
    const void *pNext;
    const char *pApplicationName;
    uint32_t    applicationVersion;
    const char *pEngineName;
    uint32_t    engineVersion;
    uint32_t    apiVersion;
} SubVkAppInfo;

typedef struct {
    uint32_t            sType;
    const void         *pNext;
    uint32_t            flags;
    const SubVkAppInfo *pApplicationInfo;
    uint32_t            enabledLayerCount;
    const char *const  *ppEnabledLayerNames;
    uint32_t            enabledExtensionCount;
    const char *const  *ppEnabledExtensionNames;
} SubVkInstCreateInfo;

/* Vulkan uses the hard-float calling convention on 32-bit Android ARM. */
#if defined(__ANDROID__) && defined(__ARM_32BIT_STATE) && defined(__ARM_ARCH) && __ARM_ARCH >= 7
#define VK_CALL __attribute__((pcs("aapcs-vfp")))
#else
#define VK_CALL GPU_CALL
#endif
typedef int32_t (VK_CALL *pfn_vkCreateInstance)(const SubVkInstCreateInfo *, const void *, void **);
typedef void    (VK_CALL *pfn_vkDestroyInstance)(void *, const void *);
typedef int32_t (VK_CALL *pfn_vkEnumPhysDevs)(void *, uint32_t *, void **);
typedef void    (VK_CALL *pfn_vkGetPhysDevProps)(void *, void *);

static int probe_vulkan(SubGpuInfo *info) {
#ifdef _WIN32
    void *lib = gpu_dlopen("vulkan-1.dll");
#elif defined(__ANDROID__)
    void *lib = gpu_dlopen("libvulkan.so");
#elif defined(__APPLE__)
    void *lib = gpu_dlopen("libvulkan.1.dylib");
    if (!lib) lib = gpu_dlopen("libMoltenVK.dylib");
#else
    void *lib = gpu_dlopen("libvulkan.so.1");
#endif
    if (!lib) return 0;

    pfn_vkCreateInstance  vkCreate  = (pfn_vkCreateInstance)gpu_dlsym(lib, "vkCreateInstance");
    pfn_vkDestroyInstance vkDestroy = (pfn_vkDestroyInstance)gpu_dlsym(lib, "vkDestroyInstance");
    pfn_vkEnumPhysDevs    vkEnum    = (pfn_vkEnumPhysDevs)gpu_dlsym(lib, "vkEnumeratePhysicalDevices");
    pfn_vkGetPhysDevProps vkProps   = (pfn_vkGetPhysDevProps)gpu_dlsym(lib, "vkGetPhysicalDeviceProperties");
    if (!vkCreate || !vkDestroy || !vkEnum || !vkProps) {
        gpu_dlclose(lib);
        return 0;
    }

    SubVkAppInfo app = { 0, NULL, "sub-lang", 1, "sub-gpu", 1, (1u << 22) }; /* VK_API_VERSION_1_0 */
    SubVkInstCreateInfo ci = { 1, NULL, 0, &app, 0, NULL, 0, NULL };
    void *inst = NULL;
    if (vkCreate(&ci, NULL, &inst) != 0 || !inst) {
        gpu_dlclose(lib);
        return 0;
    }

    uint32_t count = 0;
    if (vkEnum(inst, &count, NULL) != 0 || count == 0) {
        vkDestroy(inst, NULL);
        gpu_dlclose(lib);
        return 0;
    }
    if (count > 16) count = 16;
    void *devs[16] = {0};
    if (vkEnum(inst, &count, devs) != 0 || count == 0 || !devs[0]) {
        vkDestroy(inst, NULL);
        gpu_dlclose(lib);
        return 0;
    }

    /* VkPhysicalDeviceProperties is <= 824 bytes; deviceName is at offset 20 (256 bytes). */
    _Alignas(uint64_t) unsigned char props[1024];
    memset(props, 0, sizeof(props));
    vkProps(devs[0], props);

    info->available = 1;
    info->device_count = (int)count;
    snprintf(info->backend, sizeof(info->backend), "%s", "vulkan");
    const char *name = (const char *)(props + 20);
    if (name && *name) {
        size_t nlen = strnlen(name, sizeof(info->device_name) - 1);
        memcpy(info->device_name, name, nlen);
        info->device_name[nlen] = '\0';
    } else {
        memcpy(info->device_name, "Vulkan Physical Device", sizeof("Vulkan Physical Device"));
    }

    vkDestroy(inst, NULL);
    gpu_dlclose(lib);
    return 1;
}

#define CL_CALL GPU_CALL
typedef int32_t (CL_CALL *pfn_clGetPlatformIDs)(uint32_t, void **, uint32_t *);
typedef int32_t (CL_CALL *pfn_clGetDeviceIDs)(void *, uint64_t, uint32_t, void **, uint32_t *);
typedef int32_t (CL_CALL *pfn_clGetDeviceInfo)(void *, uint32_t, size_t, void *, size_t *);

static void *load_opencl(void) {
#ifdef _WIN32
    void *lib = gpu_dlopen("OpenCL.dll");
#elif defined(__APPLE__)
    void *lib = gpu_dlopen("/System/Library/Frameworks/OpenCL.framework/OpenCL");
#else
    void *lib = gpu_dlopen("libOpenCL.so.1");
#endif
    return lib;
}

#include "opencl_dot.h"

static int probe_opencl(SubGpuInfo *info) {
    void *lib = load_opencl();
    if (!lib) return 0;

    pfn_clGetPlatformIDs clPlats = (pfn_clGetPlatformIDs)gpu_dlsym(lib, "clGetPlatformIDs");
    pfn_clGetDeviceIDs   clDevs  = (pfn_clGetDeviceIDs)gpu_dlsym(lib, "clGetDeviceIDs");
    pfn_clGetDeviceInfo  clInfo  = (pfn_clGetDeviceInfo)gpu_dlsym(lib, "clGetDeviceInfo");
    if (!clPlats || !clDevs || !clInfo) {
        gpu_dlclose(lib);
        return 0;
    }

    uint32_t nplat = 0;
    void *plats[8] = {0};
    if (clPlats(8, plats, &nplat) != 0 || nplat == 0) {
        gpu_dlclose(lib);
        return 0;
    }
    for (uint32_t i = 0; i < nplat && i < 8; i++) {
        uint32_t ndev = 0;
        void *devs[8] = {0};
        /* CL_DEVICE_TYPE_GPU = 4 */
        if (clDevs(plats[i], 4, 8, devs, &ndev) == 0 && ndev > 0 && devs[0]) {
            char name[256] = "";
            /* CL_DEVICE_NAME = 0x102B */
            clInfo(devs[0], 0x102B, sizeof(name), name, NULL);
            info->available = 1;
            info->device_count = (int)ndev;
            snprintf(info->backend, sizeof(info->backend), "%s", "opencl");
            snprintf(info->device_name, sizeof(info->device_name), "%s",
                     name[0] ? name : "OpenCL GPU");
            gpu_dlclose(lib);
            return 1;
        }
    }
    gpu_dlclose(lib);
    return 0;
}

typedef int (GPU_CALL *pfn_cuInit)(unsigned int);
typedef int (GPU_CALL *pfn_cuDeviceGetCount)(int *);
typedef int (GPU_CALL *pfn_cuDeviceGet)(int *, int);
typedef int (GPU_CALL *pfn_cuDeviceGetName)(char *, int, int);

static int probe_cuda(SubGpuInfo *info) {
#ifdef _WIN32
    void *lib = gpu_dlopen("nvcuda.dll");
#else
    void *lib = gpu_dlopen("libcuda.so.1");
#endif
    if (!lib) return 0;

    pfn_cuInit           cuInitFn  = (pfn_cuInit)gpu_dlsym(lib, "cuInit");
    pfn_cuDeviceGetCount cuCountFn = (pfn_cuDeviceGetCount)gpu_dlsym(lib, "cuDeviceGetCount");
    pfn_cuDeviceGet      cuGetFn   = (pfn_cuDeviceGet)gpu_dlsym(lib, "cuDeviceGet");
    pfn_cuDeviceGetName  cuNameFn  = (pfn_cuDeviceGetName)gpu_dlsym(lib, "cuDeviceGetName");
    if (!cuInitFn || !cuCountFn || !cuGetFn || !cuNameFn) {
        gpu_dlclose(lib);
        return 0;
    }

    int count = 0, dev = 0;
    char name[256] = "";
    if (cuInitFn(0) != 0 || cuCountFn(&count) != 0 || count <= 0 || cuGetFn(&dev, 0) != 0) {
        gpu_dlclose(lib);
        return 0;
    }
    cuNameFn(name, (int)sizeof(name), dev);
    info->available = 1;
    info->device_count = count;
    snprintf(info->backend, sizeof(info->backend), "%s", "cuda");
    snprintf(info->device_name, sizeof(info->device_name), "%s",
             name[0] ? name : "CUDA GPU");
    gpu_dlclose(lib);
    return 1;
}

const SubGpuInfo *sub_gpu_probe(void) {
    if (!g_gpu_probed) {
        memset(&g_gpu_info, 0, sizeof(g_gpu_info));
        if (!probe_vulkan(&g_gpu_info) &&
            !probe_opencl(&g_gpu_info) &&
            !probe_cuda(&g_gpu_info)) {
            g_gpu_info.available = 0;
            g_gpu_info.device_count = 0;
            snprintf(g_gpu_info.backend, sizeof(g_gpu_info.backend), "%s", "cpu");
            snprintf(g_gpu_info.device_name, sizeof(g_gpu_info.device_name), "%s", "CPU fallback");
        }
        g_gpu_probed = 1;
    }
    return &g_gpu_info;
}

void sub_gpu_vec_add(const double *a, const double *b, double *out, size_t n) {
    for (size_t i = 0; i < n; i++) out[i] = a[i] + b[i];
}

void sub_gpu_vec_mul(const double *a, const double *b, double *out, size_t n) {
    for (size_t i = 0; i < n; i++) out[i] = a[i] * b[i];
}

void sub_gpu_vec_scale(const double *a, double s, double *out, size_t n) {
    for (size_t i = 0; i < n; i++) out[i] = a[i] * s;
}

double sub_gpu_vec_dot(const double *a, const double *b, size_t n) {
    if (!a || !b || !n || n > SIZE_MAX / sizeof(double)) return 0.0;
    double result;
    int accelerated = opencl_dot(a, b, n, &result);
    if (getenv("SUB_GPU_TRACE"))
        fprintf(stderr, "gpu_vec_dot: %s\n", accelerated ? "opencl" : "cpu");
    return accelerated ? result : sub_fast_vec_dot(a, b, n);
}

void sub_gpu_relu(const double *a, double *out, size_t n) {
    for (size_t i = 0; i < n; i++) out[i] = a[i] > 0.0 ? a[i] : 0.0;
}

void sub_gpu_matmul(const double *a, const double *b, double *c,
                    size_t m, size_t k, size_t n) {
    memset(c, 0, m * n * sizeof(double));
    for (size_t i = 0; i < m; i++) {
        for (size_t p = 0; p < k; p++) {
            double aik = a[i * k + p];
            const double *brow = b + p * n;
            double *crow = c + i * n;
            for (size_t j = 0; j < n; j++) {
                crow[j] += aik * brow[j];
            }
        }
    }
}
