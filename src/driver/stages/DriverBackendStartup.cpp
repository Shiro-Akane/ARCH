/**
 * @file DriverBackendStartup.cpp
 * @brief Instantiate and bind the selected compute backend without exposing CudaBackend.h in DriverStages.h.
 */

#include "driver/stages/DriverStages.h"

#include <stdexcept>

#if ARCH_CUDA_BUILD_ENABLED
#include "cuda/common/CudaLaunchConfig.h"
#include "cuda/runtime/CudaBackend.h"
#endif
#include "physics/eos/HelmEos.h"
#include "physics/eos/IdealGas.h"
#include "physics/eos/tabular/Tabular3DEOS.h"
#include "physics/eos/tabular/Tabular4DEOS.h"

namespace arch::driver {
namespace {

template <class EosPolicy>
void start_compute_backend_impl(
    DriverRuntime& runtime, const EosPolicy& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution,
    dispatch::StartupOrder& order)
{
    if (resolution.resolved_backend == dispatch::ComputeBackend::Cuda) {
#if ARCH_CUDA_BUILD_ENABLED
        const auto bindings = runtime.prepare_backend_bindings();
        runtime.install_backend(cuda::make_cuda_backend(
            bindings, resolution.device.ordinal,
            cuda::make_cuda_launch_config(plan, runtime.configuration()),
            runtime.species(), eos));
        order.record(dispatch::StartupEvent::Constructed);
        order.record(dispatch::StartupEvent::Allocated);
        runtime.upload_initial_state();
#else
        (void)runtime;
        (void)eos;
        (void)plan;
        throw std::logic_error("CUDA backend is unavailable");
#endif
    } else {
        order.record(dispatch::StartupEvent::Constructed);
        order.record(dispatch::StartupEvent::Allocated);
    }
    order.record(dispatch::StartupEvent::Running);
}

} // namespace

void start_compute_backend(
    DriverRuntime& runtime, const IdealGas& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution,
    dispatch::StartupOrder& order)
{
    start_compute_backend_impl(runtime, eos, plan, resolution, order);
}

void start_compute_backend(
    DriverRuntime& runtime, const HelmEos& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution,
    dispatch::StartupOrder& order)
{
    start_compute_backend_impl(runtime, eos, plan, resolution, order);
}

void start_compute_backend(
    DriverRuntime& runtime, const Tabular3DEOSHostView& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution,
    dispatch::StartupOrder& order)
{
    start_compute_backend_impl(runtime, eos, plan, resolution, order);
}

void start_compute_backend(
    DriverRuntime& runtime, const Tabular4DEOSHostView& eos,
    const dispatch::ResolvedExecutionPlan& plan,
    const dispatch::BackendResolution& resolution,
    dispatch::StartupOrder& order)
{
    start_compute_backend_impl(runtime, eos, plan, resolution, order);
}

} // namespace arch::driver
