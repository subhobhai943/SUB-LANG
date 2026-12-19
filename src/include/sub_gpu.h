/* ============================================================
   SUB Language - Cross-Platform GPU Compute Subsystem
   Zero mandatory compile-time dependencies: dynamically probes
   Vulkan, OpenCL, and CUDA at runtime, with a portable CPU
   vector fallback so programs run cleanly on every architecture.
   ============================================================ */

#ifndef SUB_GPU_H
#define SUB_GPU_H

#include <stddef.h>

typedef struct {
    int  available;           /* 1 if a hardware GPU backend was detected */
    int  device_count;        /* number of detected GPU devices           */
    char backend[32];         /* "vulkan", "opencl", "cuda", or "cpu"     */
    char device_name[256];    /* human-readable device name               */
} SubGpuInfo;

/* Probe available GPU compute backend (cached after first call). */
const SubGpuInfo *sub_gpu_probe(void);

/* Vector / tensor compute kernels (safe on every OS/CPU). */
void   sub_gpu_vec_add(const double *a, const double *b, double *out, size_t n);
void   sub_gpu_vec_mul(const double *a, const double *b, double *out, size_t n);
void   sub_gpu_vec_scale(const double *a, double s, double *out, size_t n);
double sub_gpu_vec_dot(const double *a, const double *b, size_t n);
void   sub_gpu_relu(const double *a, double *out, size_t n);
/* Row-major matrix multiply: A (m x k) * B (k x n) -> C (m x n). */
void   sub_gpu_matmul(const double *a, const double *b, double *c,
                      size_t m, size_t k, size_t n);

#endif /* SUB_GPU_H */
