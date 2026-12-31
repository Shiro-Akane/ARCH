/** Failure reporting and extrema for the single-stream SRHD executor.
 * All extrema have nonnegative finite values (or the positive initial
 * sentinel). The bit order is therefore the binary64 numerical order.
 */
#pragma once

#include "cuda/common/DeviceAllocation.h"
#include "cuda/srhd/Launch.h"

namespace arch::srhd::device {

inline int grid(int count, int width)
{
    return (count-1)/width+1;
}

__device__ inline bool stopped(Feedback* f)
{
    return atomicAdd(&f->fault,0)!=0;
}

// The host reads the report only after the stream has completed. Other
// threads consult only the atomic code, never the diagnostic payload.
__device__ inline void reject(Feedback* f, Fault fault, int i, const Recovery& r={},
                              BurnOdeStatus burn=BurnOdeStatus::OdeSuccess)
{
    if (atomicCAS(&f->fault,0,static_cast<int>(fault))==0) {
        f->index=i;
        f->reason=r.failure;
        f->attempts=r.iterations;
        f->residual=r.residual;
        f->reaction=burn;
    }
}

__device__ inline void minimum(double& x, double value)
{
    atomicMin(reinterpret_cast<unsigned long long*>(&x),
              static_cast<unsigned long long>(__double_as_longlong(value)));
}
__device__ inline void maximum(double& x, double value)
{
    atomicMax(reinterpret_cast<unsigned long long*>(&x),
              static_cast<unsigned long long>(__double_as_longlong(value)));
}
__device__ inline void count(long long& x, int amount=1)
{
    if (amount!=0) atomicAdd(reinterpret_cast<unsigned long long*>(&x),
                              static_cast<unsigned long long>(amount));
}

template<class Kernel>
KernelInfo resources(Kernel kernel, int threads)
{
    cudaFuncAttributes a{};
    int device, blocks, width, capacity;
    cuda::check_cuda(cudaFuncGetAttributes(&a,kernel),"SRHD kernel resources");
    cuda::check_cuda(cudaGetDevice(&device),"SRHD current device");
    cuda::check_cuda(cudaDeviceGetAttribute(&width,cudaDevAttrWarpSize,device),"SRHD warp width");
    cuda::check_cuda(cudaDeviceGetAttribute(&capacity,cudaDevAttrMaxThreadsPerMultiProcessor,device),
                     "SRHD thread capacity");
    cuda::check_cuda(cudaOccupancyMaxActiveBlocksPerMultiprocessor(&blocks,kernel,threads,0),
                     "SRHD occupancy");
    return {a.numRegs,static_cast<int>(a.localSizeBytes),threads*blocks/width,capacity/width};
}

} // namespace arch::srhd::device
