// SPDX-License-Identifier: MIT
#include "cuda_api.h"
#include <type_traits>
#ifdef _WIN32
#include <windows.h>
static void *open_driver() { return (void *) LoadLibraryW(L"nvcuda.dll"); }
static void *sym(void *lib, const char *name) { return (void *) GetProcAddress((HMODULE) lib, name); }
#else
#include <dlfcn.h>
static void *open_driver() { return dlopen("libcuda.so.1", RTLD_NOW); }
static void *sym(void *lib, const char *name) { return dlsym(lib, name); }
#endif

const CudaApi *cuda_api() {
    static const CudaApi *api = []() -> const CudaApi * {
        static CudaApi f{};
        void *lib = open_driver();
        if (!lib) return nullptr;
        bool ok = true;
        auto load = [&](auto &fn, const char *name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(sym(lib, name));
            ok &= fn != nullptr;
        };
        load(f.Init, "cuInit");
        load(f.DeviceGet, "cuDeviceGet");
        load(f.DeviceGetUuid, "cuDeviceGetUuid");
        load(f.CtxGetCurrent, "cuCtxGetCurrent");
        load(f.CtxPushCurrent, "cuCtxPushCurrent_v2");
        load(f.CtxPopCurrent, "cuCtxPopCurrent_v2");
        load(f.Memcpy2DAsync, "cuMemcpy2DAsync_v2");
        load(f.EventCreate, "cuEventCreate");
        load(f.EventDestroy, "cuEventDestroy_v2");
        load(f.EventRecord, "cuEventRecord");
        load(f.EventQuery, "cuEventQuery");
        load(f.EventSynchronize, "cuEventSynchronize");
        load(f.ImportExternalMemory, "cuImportExternalMemory");
        load(f.DestroyExternalMemory, "cuDestroyExternalMemory");
        load(f.GetMappedBuffer, "cuExternalMemoryGetMappedBuffer");
        load(f.MemFree, "cuMemFree_v2");
        load(f.GetErrorName, "cuGetErrorName");
        load(f.ModuleLoadData, "cuModuleLoadData");
        load(f.ModuleUnload, "cuModuleUnload");
        load(f.ModuleGetFunction, "cuModuleGetFunction");
        load(f.LaunchKernel, "cuLaunchKernel");
        load(f.SurfObjectCreate, "cuSurfObjectCreate");
        load(f.SurfObjectDestroy, "cuSurfObjectDestroy");
        return ok && f.Init(0) == CUDA_SUCCESS ? &f : nullptr;
    }();
    return api;
}
