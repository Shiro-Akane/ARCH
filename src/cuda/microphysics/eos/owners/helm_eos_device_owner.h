/**
 * @file helm_eos_device_owner.h
 * @brief Own immutable Helmholtz device tables and expose the shared EOS view.
 *
 * The owner retains staging, species metadata and device arrays while borrowing
 * the constructor stream. Queries on that stream observe the preceding uploads;
 * cross-stream use needs explicit ordering. Returned views borrow this owner,
 * and the EOS formulas remain in physics/eos.
 * Workflow:
 * 1. Receive immutable EOS source data and one device lease.
 * 2. Upload and own the selected tabular or Helmholtz EOS data.
 * 3. Release the device owner only after dependent work completes.
 */

#pragma once

#include "cuda/microphysics/network/device_species_owner.h"
#include "physics/eos/HelmEos.h"

#include <cuda_runtime_api.h>

#include <array>

namespace arch::cuda
{

class HelmEosDeviceOwner
{
public:
    HelmEosDeviceOwner(const HelmEos &host, cudaStream_t stream);
    HelmEosDeviceOwner(const HelmEosHostView &host, cudaStream_t stream);
    ~HelmEosDeviceOwner();

    HelmEosDeviceOwner(const HelmEosDeviceOwner &) = delete;
    HelmEosDeviceOwner &operator=(const HelmEosDeviceOwner &) = delete;
    HelmEosDeviceOwner(HelmEosDeviceOwner &&other) noexcept;
    HelmEosDeviceOwner &operator=(HelmEosDeviceOwner &&other) noexcept;

    HelmEosView view() const noexcept { return device_view_; }
    bool empty() const noexcept;
    void mark_stream_quiesced() noexcept
    {
        stream_quiesced_ = true;
        species_.mark_stream_quiesced();
    }

private:
    void release_after_sync() noexcept;

    int device_ordinal_ = -1;
    cudaStream_t stream_ = nullptr;
    bool stream_quiesced_ = false;
    DeviceSpeciesOwner species_;
    HelmEosView device_view_{};
    std::array<owner_detail::DeviceTableBuffer, 9> device_f_{};
    std::array<owner_detail::DeviceTableBuffer, 4> device_ef_{};
    std::array<owner_detail::DeviceTableBuffer, 2> device_nodes_{};
};

} // namespace arch::cuda
