// SPDX-License-Identifier: MIT
// Test stand-in for the CUDA driver. "Device" memory is ordinary memory, and
// imported buffers are mapped from the shared file descriptor, so tests can
// check the real handoff without an NVIDIA GPU.
#include <ffnvcodec/dynlink_cuda.h>
#include "convert.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#ifdef _WIN32
#define API extern "C" __declspec(dllexport)
#else
#include <sys/mman.h>
#include <unistd.h>
#define API extern "C" __attribute__((visibility("default")))
#endif

struct FakeArray { size_t row; size_t rows; unsigned char *data; };
struct Mem { void *p; size_t size; int uses; };
static std::map<CUdeviceptr, Mem *> buffers;
static std::mutex buffers_lock;
static std::atomic<int> live_memory, live_events, copies;
static std::atomic<long long> mapped_bytes;

API CUresult cuInit(unsigned) { return CUDA_SUCCESS; }
API CUresult cuDeviceGet(CUdevice *d, int i) { *d = i; return i ? ((CUresult) 1) : CUDA_SUCCESS; }
API CUresult cuDeviceGetUuid(CUuuid *u, CUdevice) {
    const char *hex = getenv("FAKE_CUDA_UUID");
    memset(u, 0, sizeof *u);
    for (int i = 0; hex && i < 16 && hex[2 * i]; ++i) {
        unsigned v = 0;
        sscanf(hex + 2 * i, "%2x", &v);
        reinterpret_cast<unsigned char *>(u)[i] = (unsigned char) v;
    }
    return CUDA_SUCCESS;
}
API CUresult cuCtxGetCurrent(CUcontext *c) { *c = (CUcontext) 1; return CUDA_SUCCESS; }
API CUresult cuCtxPushCurrent_v2(CUcontext) { return CUDA_SUCCESS; }
API CUresult cuCtxPopCurrent_v2(CUcontext *c) { *c = (CUcontext) 1; return CUDA_SUCCESS; }
API CUresult cuEventCreate(CUevent *e, unsigned) { ++live_events; *e = (CUevent) malloc(1); return CUDA_SUCCESS; }
API CUresult cuEventDestroy_v2(CUevent e) { --live_events; free(e); return CUDA_SUCCESS; }
API CUresult cuEventRecord(CUevent, CUstream) { return CUDA_SUCCESS; }
API CUresult cuEventQuery(CUevent) { static int n; return ++n % 3 ? CUDA_SUCCESS : CUDA_ERROR_NOT_READY; }
API CUresult cuEventSynchronize(CUevent) { return CUDA_SUCCESS; }
API CUresult cuGetErrorName(CUresult, const char **s) { *s = "FAKE_ERROR"; return CUDA_SUCCESS; }
API CUresult cuImportExternalMemory(CUexternalMemory *m, const CUDA_EXTERNAL_MEMORY_HANDLE_DESC *d) {
    if (getenv("FAKE_CUDA_REFUSE")) return ((CUresult) 1);
#ifdef _WIN32
    (void) m, (void) d;
    return ((CUresult) 1);
#else
    // Mesa's software Vulkan puts a private 4 KiB header in front of the
    // memory it shares. A real driver hides such details behind the handle.
    void *p = mmap(nullptr, d->size, PROT_READ, MAP_SHARED, d->handle.fd, 4096);
    if (p == MAP_FAILED) return ((CUresult) 1);
    mapped_bytes += (long long) d->size;
    close(d->handle.fd);
    *m = (CUexternalMemory) new Mem{p, d->size, 1};
    ++live_memory;
    return CUDA_SUCCESS;
#endif
}
// Like the real driver, keeps the memory until every buffer mapped from it has
// been given to cuMemFree.
static void drop(Mem *m) {
    if (--m->uses) return;
#ifndef _WIN32
    munmap(m->p, m->size);
    mapped_bytes -= (long long) m->size;
#endif
    delete m;
    --live_memory;
}
API CUresult cuDestroyExternalMemory(CUexternalMemory m) {
    std::lock_guard<std::mutex> lock(buffers_lock);
    drop((Mem *) m);
    return CUDA_SUCCESS;
}
API CUresult cuMemFree_v2(CUdeviceptr p) {
    std::lock_guard<std::mutex> lock(buffers_lock);
    auto i = buffers.find(p);
    if (i == buffers.end()) return ((CUresult) 1);
    Mem *m = i->second;
    buffers.erase(i);
    drop(m);
    return CUDA_SUCCESS;
}
API CUresult cuExternalMemoryGetMappedBuffer(CUdeviceptr *p, CUexternalMemory m, const CUDA_EXTERNAL_MEMORY_BUFFER_DESC *d) {
    if (d->offset + d->size > ((Mem *) m)->size) return ((CUresult) 1);
    *p = (CUdeviceptr) (size_t) ((char *) ((Mem *) m)->p + d->offset);
    std::lock_guard<std::mutex> lock(buffers_lock);
    buffers[*p] = (Mem *) m, ++((Mem *) m)->uses;
    return CUDA_SUCCESS;
}
API CUresult cuMemcpy2DAsync_v2(const CUDA_MEMCPY2D *c, CUstream) {
    auto *a = (FakeArray *) c->dstArray;
    if (c->WidthInBytes != a->row || c->Height != a->rows) return ((CUresult) 1);
    auto *s = c->srcMemoryType == CU_MEMORYTYPE_HOST ? (const char *) c->srcHost : (const char *) (size_t) c->srcDevice;
    for (size_t y = 0; y < c->Height; ++y) memcpy(a->data + y * a->row, s + y * c->srcPitch, a->row);
    ++copies;
    return CUDA_SUCCESS;
}
// The conversion kernel, run on the processor from the same source as the PTX.
static std::atomic<int> live_surfaces, live_modules, launches;
API CUresult cuModuleLoadData(CUmodule *m, const void *image) {
    if (getenv("FAKE_CUDA_NO_KERNEL") || !strstr((const char *) image, ".visible .entry az_to_surface(")) return ((CUresult) 1);
    ++live_modules, *m = (CUmodule) 1;
    return CUDA_SUCCESS;
}
API CUresult cuModuleUnload(CUmodule) { --live_modules; return CUDA_SUCCESS; }
API CUresult cuModuleGetFunction(CUfunction *f, CUmodule, const char *) { *f = (CUfunction) 1; return CUDA_SUCCESS; }
API CUresult cuSurfObjectCreate(unsigned long long *s, const CUDA_RESOURCE_DESC *d) { ++live_surfaces, *s = (unsigned long long) d->res.array.hArray; return CUDA_SUCCESS; }
API CUresult cuSurfObjectDestroy(unsigned long long) { --live_surfaces; return CUDA_SUCCESS; }
static unsigned short to_half(float f) {
#ifdef __FLT16_MANT_DIG__
    const _Float16 h = (_Float16) f; unsigned short u; memcpy(&u, &h, 2); return u;
#else
    (void) f; return 0;
#endif
}
API CUresult cuLaunchKernel(CUfunction, unsigned gx, unsigned gy, unsigned, unsigned bx, unsigned by, unsigned, unsigned, CUstream, void **params, void **) {
    const az_convert p = *(const az_convert *) params[0];
    auto *a = (FakeArray *) (size_t) p.surface;
    const size_t bpp = p.format == 2 ? 4 : 8;
    if (gx * bx < (unsigned) p.width || gy * by < (unsigned) p.height || a->row != p.width * bpp || a->rows != (size_t) p.height) return ((CUresult) 1);
    for (int y = 0; y < p.height; ++y) for (int x = 0; x < p.width; ++x) {
        float c[4];
        az_convert_pixel(&p, x, y, c);
        unsigned char *q = a->data + (p.flip ? p.height - 1 - y : y) * a->row + x * bpp;
        for (int i = 0; i < 4; ++i) {
            if (p.format == 0) ((unsigned short *) q)[i] = (unsigned short) (unsigned) (az_clamp(c[i]) * 65535.f + .5f);
            else if (p.format == 1) ((unsigned short *) q)[i] = to_half(c[i]);
            else q[i < 3 ? 2 - i : 3] = (unsigned char) (az_clamp(c[i]) * 255.f + .5f);
        }
    }
    ++launches;
    return CUDA_SUCCESS;
}
API int fakeLaunches() { return launches; }
API int fake_cuda_leaks(void) { return live_memory + live_events + live_surfaces + live_modules; }

// What CUDA has mapped now. A real driver counts it against the GPU's memory.
API long long fakeMappedBytes() { return mapped_bytes; }

// Only the benchmark uses these.
API CUresult cuDeviceGetName(char *s, int n, CUdevice) { snprintf(s, (size_t) n, "stand-in"); return CUDA_SUCCESS; }
API CUresult cuCtxCreate_v2(CUcontext *c, unsigned, CUdevice) { *c = (CUcontext) 1; return CUDA_SUCCESS; }
API CUresult cuCtxSetCurrent(CUcontext) { return CUDA_SUCCESS; }
API CUresult cuCtxSynchronize(void) { return CUDA_SUCCESS; }
API CUresult cuArray3DCreate_v2(CUarray *a, const CUDA_ARRAY3D_DESCRIPTOR *d) {
    const size_t bpp = d->Format == CU_AD_FORMAT_UNSIGNED_INT8 ? 4 : 8;
    *a = (CUarray) new FakeArray{d->Width * bpp, d->Height, (unsigned char *) malloc(d->Width * bpp * d->Height)};
    return CUDA_SUCCESS;
}
API CUresult cuArrayDestroy(CUarray a) { free(((FakeArray *) a)->data); delete (FakeArray *) a; return CUDA_SUCCESS; }
API CUresult cuMemcpy2D_v2(const CUDA_MEMCPY2D *c) { memcpy(c->dstHost, ((FakeArray *) c->srcArray)->data, c->WidthInBytes * c->Height); return CUDA_SUCCESS; }
