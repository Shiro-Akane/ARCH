/**
 * @file CudaBackendGravity.cpp
 * @brief Connect the CUDA backend state and published patch fields to the gravity service.
 *
 * Workflow:
 * 1. Use the selected CUDA device, stream and backend state lease.
 * 2. Connect the CUDA backend state and published patch fields to the gravity service.
 * 3. Publish or retire resident results only after the required stream ordering.
 */

#include "cuda/runtime/control/CudaBackendInternal.h"
#include "cuda/runtime/gravity/CudaGravityExecution.h"

namespace arch::cuda {
/** Provide one stream-bound CUDA execution owner for composite gravity. */
std::shared_ptr<Physical::Gravity::GravityExecution> CudaBackend::gravity_execution() {
    auto execution=impl_->gravity_execution.lock();
    if(!execution){execution=make_cuda_gravity_execution(impl_->stream.get(),impl_->device_ordinal,impl_);impl_->gravity_execution=execution;}
    return execution;
}
/** Borrow the device-resident density of the requested state generation. */
const double* CudaBackend::gravity_density(backend::BackendStateAccess access) {
    return impl_->require_block(access).require_access(access).rho;
}
/** Publish resident face acceleration to CUDA hydro kernels. */
void CudaBackend::publish_gravity(backend::BackendStateAccess access,Physical::Gravity::GravityPatchView view) {
    auto& block=impl_->require_block(access);
    if(view.density!=block.require_access(access).rho||!view.faces[0])throw std::logic_error("Gravity publication has stale device density");
    block.self_gravity=view;block.gravity_generation=gravity_generation_;gravity_ready_=true;
    gravity_receipt_={};
}
/** Clear stale device gravity publication before a new solve or regrid. */
void CudaBackend::invalidate_gravity() {
    // A new solve publishes every active block before any consumer is called.
    // Stamps are cleared through the accessed active store, including regrids.
    gravity_ready_=false;
    gravity_receipt_={};
    if(++gravity_generation_==0)throw std::overflow_error("CUDA gravity generation exhausted");
}
void CudaBackend::require_device_gravity_stage_consumption(
    std::span<const backend::BackendStateAccess> accesses,
    state::StateSlot input_slot,
    int stage,
    double expected_dt) const {
    if (!impl_->launch.self_gravity || accesses.empty())
        throw std::logic_error("CUDA self-gravity consumption receipt requested without active self-gravity");
    validate_hydro_batch_accesses(accesses, input_slot);
    if (!gravity_ready_ || !gravity_receipt_.completed
        || gravity_receipt_.gravity_generation != gravity_generation_
        || gravity_receipt_.block_count != accesses.size()
        || gravity_receipt_.epoch != accesses.front().block.epoch
        || gravity_receipt_.input_slot != input_slot
        || gravity_receipt_.stage != stage
        || !std::isfinite(expected_dt) || !(expected_dt > 0.0)
        || gravity_receipt_.dt != expected_dt) {
        throw std::logic_error("CUDA self-gravity stage consumption receipt is missing or mismatched");
    }
    for (const auto access : accesses) {
        const auto& block = impl_->require_block(access);
        const auto view = block.require_access(access);
        if (block.gravity_generation != gravity_generation_
            || block.self_gravity.density != view.rho
            || !block.self_gravity.faces[0]) {
            throw std::logic_error("CUDA self-gravity consumed block view drifted before stage acceptance");
        }
    }
}
}
