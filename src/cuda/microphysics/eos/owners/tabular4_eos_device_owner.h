/**
 * @file tabular4_eos_device_owner.h
 * @brief Own immutable Tabular4D device tables and expose the shared EOS view.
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
#include "physics/eos/tabular/Tabular4DEOS.h"

#include <cuda_runtime_api.h>

#include <array>

namespace arch::cuda
{

class Tabular4DEOSDeviceOwner
{
public:
    Tabular4DEOSDeviceOwner(const Tabular4DEOSHostView &host,
                            cudaStream_t stream);
    ~Tabular4DEOSDeviceOwner();

    Tabular4DEOSDeviceOwner(const Tabular4DEOSDeviceOwner &) = delete;
    Tabular4DEOSDeviceOwner &operator=(const Tabular4DEOSDeviceOwner &) = delete;
    Tabular4DEOSDeviceOwner(Tabular4DEOSDeviceOwner &&other) noexcept;
    Tabular4DEOSDeviceOwner &operator=(Tabular4DEOSDeviceOwner &&other) noexcept;

    Tabular4DEOSView view() const noexcept { return device_view_; }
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
    Tabular4DEOSView device_view_{};
    std::array<owner_detail::DeviceTableBuffer, tabular_eos::FieldCount>
        device_free_energy_{};
    owner_detail::DeviceTableBuffer device_valid_{};
};

} // namespace arch::cuda
