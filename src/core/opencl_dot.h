/* Private OpenCL 1.2 ABI for sub_gpu.c. No SDK or link-time dependency.
   A single cached context owns the queue and kernel. Contending callers
   take the CPU path instead of modifying kernel arguments concurrently. */
#include <stdatomic.h>

typedef struct {
    void *lib, *context, *queue, *program, *kernel;
    pfn_clGetPlatformIDs platforms;
    pfn_clGetDeviceIDs devices;
    pfn_clGetDeviceInfo info;
    void *(CL_CALL *context_new)(const intptr_t *, uint32_t, void **,
        void (CL_CALL *)(const char *, const void *, size_t, void *), void *, int32_t *);
    void *(CL_CALL *queue_new)(void *, void *, uint64_t, int32_t *);
    void *(CL_CALL *program_new)(void *, uint32_t, const char **, const size_t *, int32_t *);
    int32_t (CL_CALL *build)(void *, uint32_t, void **, const char *,
                             void (CL_CALL *)(void *, void *), void *);
    void *(CL_CALL *kernel_new)(void *, const char *, int32_t *);
    void *(CL_CALL *buffer)(void *, uint64_t, size_t, void *, int32_t *);
    int32_t (CL_CALL *arg)(void *, uint32_t, size_t, const void *);
    int32_t (CL_CALL *run)(void *, void *, uint32_t, const size_t *, const size_t *,
                           const size_t *, uint32_t, void **, void **);
    int32_t (CL_CALL *read)(void *, void *, uint32_t, size_t, size_t, void *,
                            uint32_t, void **, void **);
    int32_t (CL_CALL *free_mem)(void *);
    int32_t (CL_CALL *free_kernel)(void *);
    int32_t (CL_CALL *free_program)(void *);
    int32_t (CL_CALL *free_queue)(void *);
    int32_t (CL_CALL *free_context)(void *);
} DotCL;

static DotCL dot_cl;
static atomic_flag dot_busy = ATOMIC_FLAG_INIT;

static void release_device(DotCL *c) {
    if (c->kernel) c->free_kernel(c->kernel);
    if (c->program) c->free_program(c->program);
    if (c->queue) c->free_queue(c->queue);
    if (c->context) c->free_context(c->context);
    c->kernel = c->program = c->queue = c->context = NULL;
}

static void close_dot(void) {
    if (atomic_flag_test_and_set(&dot_busy)) return;
    release_device(&dot_cl);
    if (dot_cl.lib) gpu_dlclose(dot_cl.lib);
}

static int init_dot(DotCL *c, uint64_t device_type) {
    /* Reduce in parallel inside each group, then sum at most 256 partials
       on the host. No work item can leave before the final barrier. */
    const char *source =
        "#ifdef cl_khr_fp64\n#pragma OPENCL EXTENSION cl_khr_fp64 : enable\n"
        "#elif defined(cl_amd_fp64)\n#pragma OPENCL EXTENSION cl_amd_fp64 : enable\n#endif\n"
        "#pragma OPENCL FP_CONTRACT OFF\n"
        "__kernel void score(__global const double *a, __global const double *b,"
        "                    ulong n, __global double *result) {"
        "  __local double part[64];"
        "  uint id = get_local_id(0);"
        "  double sum = 0.0;"
        "  for (ulong i = get_global_id(0); i < n; i += get_global_size(0))"
        "    sum += a[i] * b[i];"
        "  part[id] = sum;"
        "  for (uint step = 32; step; step >>= 1) {"
        "    barrier(CLK_LOCAL_MEM_FENCE);"
        "    if (id < step) part[id] += part[id + step];"
        "  }"
        "  if (id == 0) result[get_group_id(0)] = part[0];"
        "}";
    c->lib = load_opencl();
    if (!c->lib) return 0;
#define LOAD(field, name) do { \
    c->field = (__typeof__(c->field))gpu_dlsym(c->lib, "cl" #name); \
    if (!c->field) goto fail; \
} while (0)
    LOAD(platforms, GetPlatformIDs);
    LOAD(devices, GetDeviceIDs);
    LOAD(info, GetDeviceInfo);
    LOAD(context_new, CreateContext);
    LOAD(queue_new, CreateCommandQueue);
    LOAD(program_new, CreateProgramWithSource);
    LOAD(build, BuildProgram);
    LOAD(kernel_new, CreateKernel);
    LOAD(buffer, CreateBuffer);
    LOAD(arg, SetKernelArg);
    LOAD(run, EnqueueNDRangeKernel);
    LOAD(read, EnqueueReadBuffer);
    LOAD(free_mem, ReleaseMemObject);
    LOAD(free_kernel, ReleaseKernel);
    LOAD(free_program, ReleaseProgram);
    LOAD(free_queue, ReleaseCommandQueue);
    LOAD(free_context, ReleaseContext);
#undef LOAD
    void *platforms[16], *devices[16];
    uint32_t np = 0, nd = 0;
    if (c->platforms(16, platforms, &np)) goto fail;
    for (uint32_t i = 0; i < np && i < 16; i++) {
        if (c->devices(platforms[i], device_type, 16, devices, &nd)) continue;
        for (uint32_t j = 0; j < nd && j < 16; j++) {
            uint64_t fp64 = 0;
            /* CL_DEVICE_DOUBLE_FP_CONFIG */
            if (c->info(devices[j], 0x1032, sizeof(fp64), &fp64, NULL) || !fp64) continue;
            c->context = c->context_new(NULL, 1, devices + j, NULL, NULL, NULL);
            if (!c->context) continue;
            c->queue = c->queue_new(c->context, devices[j], 0, NULL);
            c->program = c->program_new(c->context, 1, &source, NULL, NULL);
            if (c->queue && c->program && !c->build(c->program, 1, devices + j, NULL, NULL, NULL))
                c->kernel = c->kernel_new(c->program, "score", NULL);
            if (c->kernel && !atexit(close_dot)) return 1;
            release_device(c);
        }
    }
fail:
    gpu_dlclose(c->lib);
    c->lib = NULL;
    return 0;
}

static int opencl_dot(const double *a, const double *b, size_t n, double *result) {
    static int attempted;
    DotCL *c = &dot_cl;
    const char *mode = getenv("SUB_DOT_DEVICE");
    if (!n || n > SIZE_MAX / sizeof(double) || (mode && !strcmp(mode, "cpu"))) return 0;
    if (atomic_flag_test_and_set(&dot_busy)) return 0;
    int ok = 0;
    void *mem[3] = {NULL};
    /* CPU OpenCL is only requested explicitly for conformance testing. */
    if (!attempted) {
        attempted = 1;
        init_dot(c, mode && !strcmp(mode, "opencl-cpu") ? 2 : 4);
    }
    if (!c->kernel) goto done;
    const size_t local = 64;
    size_t groups = 1 + (n - 1) / local;
    if (groups > 256) groups = 256;
    size_t global = groups * local, bytes = n * sizeof(double);
    uint64_t count = n;
    double sums[256];
    /* READ_ONLY | COPY_HOST_PTR makes the input lifetime independent of
       asynchronous execution. WRITE_ONLY applies to device access only. */
    mem[0] = c->buffer(c->context, 4 | 32, bytes, (void *)a, NULL);
    mem[1] = c->buffer(c->context, 4 | 32, bytes, (void *)b, NULL);
    mem[2] = c->buffer(c->context, 2, groups * sizeof(double), NULL, NULL);
    if (!mem[0] || !mem[1] || !mem[2] ||
        c->arg(c->kernel, 0, sizeof(void *), &mem[0]) ||
        c->arg(c->kernel, 1, sizeof(void *), &mem[1]) ||
        c->arg(c->kernel, 2, sizeof(count), &count) ||
        c->arg(c->kernel, 3, sizeof(void *), &mem[2]) ||
        c->run(c->queue, c->kernel, 1, NULL, &global, &local, 0, NULL, NULL) ||
        c->read(c->queue, mem[2], 1, 0, groups * sizeof(double), sums, 0, NULL, NULL))
        goto done;
    *result = 0;
    for (size_t i = 0; i < groups; i++) *result += sums[i];
    ok = 1;
done:
    for (int i = 0; i < 3; i++) if (mem[i]) c->free_mem(mem[i]);
    atomic_flag_clear(&dot_busy);
    return ok;
}
