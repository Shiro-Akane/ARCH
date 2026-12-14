/**
 * @file tabular3_eos_device_owner.h
 * @brief Own immutable Tabular3D device tables and expose the shared EOS view.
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
#include "physics/eos/tabular/Tabular3DEOS.h"

#include <cuda_runtime_api.h>

#include <array>

namespace arch::cuda
{

class Tabular3DEOSDeviceOwner
{
public:
    Tabular3DEOSDeviceOwner(const Tabular3DEOSHostView &host,
                            cudaStream_t stream);
    ~Tabular3DEOSDeviceOwner();

    Tabular3DEOSDeviceOwner(const Tabular3DEOSDeviceOwner &) = delete;
    Tabular3DEOSDeviceOwner &operator=(const Tabular3DEOSDeviceOwner &) = delete;
    Tabular3DEOSDeviceOwner(Tabular3DEOSDeviceOwner &&other) noexcept;
    Tabular3DEOSDeviceOwner &operator=(Tabular3DEOSDeviceOwner &&other) noexcept;

    Tabular3DEOSView view() const noexcept { return device_view_; }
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
    Tabular3DEOSView device_view_{};
    std::array<owner_detail::DeviceTableBuffer, 6> device_{};
    std::array<owner_detail::DeviceTableBuffer, tabular_eos::FieldCount>
        device_free_energy_{};
    // Native axes, source pressure-energy derivative and valid-node mask.
    std::array<owner_detail::DeviceTableBuffer, 5> device_native_{};
};

} // namespace arch::cuda
