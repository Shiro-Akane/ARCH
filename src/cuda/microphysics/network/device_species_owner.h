/**
 * @file device_species_owner.h
 * @brief Own immutable device species arrays and expose borrowed shared views.
 *
 * The constructor borrows a stream and retains host staging for uploads.
 * Consumers must obey the stream/lifetime contract below; view() does not
 * transfer ownership or introduce a separate mixture model.
 * Workflow:
 * 1. Receive a registered reaction network and species order.
 * 2. Own immutable device network and species metadata.
 * 3. Publish stable device views to burn kernels.
 */

#pragma once

#include "cuda/microphysics/eos/device_eos_owner_utils.h"
#include "physics/eos/IdealGas.h"

#include <cuda_runtime_api.h>

#include <array>

namespace arch::cuda
{

// Lifetime contract for every immutable device owner: construction completes
// uploads onto DeviceAllocation buffers without retaining host staging copies.
// Destruction restores the allocating device and synchronizes the stream unless
// the owning runtime already established stream quiescence.
class DeviceSpeciesOwner
{
public:
    DeviceSpeciesOwner(const SpeciesManager &species, cudaStream_t stream);
    DeviceSpeciesOwner(SpeciesHostView species, cudaStream_t stream);
    ~DeviceSpeciesOwner();

    DeviceSpeciesOwner(const DeviceSpeciesOwner &) = delete;
    DeviceSpeciesOwner &operator=(const DeviceSpeciesOwner &) = delete;
    DeviceSpeciesOwner(DeviceSpeciesOwner &&other) noexcept;
    DeviceSpeciesOwner &operator=(DeviceSpeciesOwner &&other) noexcept;

    SpeciesPODView view() const noexcept;
    IdealGasView ideal_gas_view(double global_gamma) const noexcept;
    bool empty() const noexcept;
    void mark_stream_quiesced() noexcept { stream_quiesced_ = true; }

private:
    void release_after_sync() noexcept;

    int device_ordinal_ = -1;
    cudaStream_t stream_ = nullptr;
    int count_ = 0;
    bool stream_quiesced_ = false;
    std::array<owner_detail::DeviceTableBuffer, 4> device_{};
};

} // namespace arch::cuda
