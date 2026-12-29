// SPDX-License-Identifier: MIT
// The few CUDA driver functions used here, loaded from the installed NVIDIA
// driver at run time. No CUDA toolkit is needed to build or run.
#pragma once
#include <ffnvcodec/dynlink_cuda.h>

typedef CUresult CUDAAPI tcuCtxGetCurrent(CUcontext *pctx);

typedef CUresult CUDAAPI tcuSurfObjectCreate(unsigned long long *surf, const CUDA_RESOURCE_DESC *desc);
typedef CUresult CUDAAPI tcuSurfObjectDestroy(unsigned long long surf);

struct CudaApi {
    tcuInit *Init;
    tcuDeviceGet *DeviceGet;
    tcuDeviceGetUuid *DeviceGetUuid;
    tcuCtxGetCurrent *CtxGetCurrent;
    tcuCtxPushCurrent_v2 *CtxPushCurrent;
    tcuCtxPopCurrent_v2 *CtxPopCurrent;
    tcuMemcpy2DAsync_v2 *Memcpy2DAsync;
    tcuEventCreate *EventCreate;
    tcuEventDestroy_v2 *EventDestroy;
    tcuEventRecord *EventRecord;
    tcuEventQuery *EventQuery;
    tcuEventSynchronize *EventSynchronize;
    tcuImportExternalMemory *ImportExternalMemory;
    tcuDestroyExternalMemory *DestroyExternalMemory;
    tcuExternalMemoryGetMappedBuffer *GetMappedBuffer;
    tcuMemFree_v2 *MemFree;
    tcuGetErrorName *GetErrorName;
    tcuModuleLoadData *ModuleLoadData;
    tcuModuleUnload *ModuleUnload;
    tcuModuleGetFunction *ModuleGetFunction;
    tcuLaunchKernel *LaunchKernel;
    tcuSurfObjectCreate *SurfObjectCreate;
    tcuSurfObjectDestroy *SurfObjectDestroy;
};

// Null when there is no usable NVIDIA driver. Never unloaded.
const CudaApi *cuda_api();
