/**
 * @file tabular4_eos_device_owner.cpp
 * @brief Stage and upload Tabular4D tables without changing EOS mathematics.
 *
 * Validate the host table layout, retain copy sources, bind device pointers into
 * the shared view and synchronize before releasing storage. Construction queues
 * uploads on the borrowed stream; runtime control establishes their completion
 * before publishing the owner to numerical consumers.
 * Workflow:
 * 1. Receive immutable EOS source data and one device lease.
 * 2. Upload and own the selected tabular or Helmholtz EOS data.
 * 3. Release the device owner only after dependent work completes.
 */

#include "cuda/microphysics/eos/owners/tabular4_eos_device_owner.h"

#include "cuda/microphysics/eos/device_eos_owner_utils.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace arch::cuda
{
namespace
{

SpeciesHostView validate_tabular4_upload(const Tabular4DEOSHostView &host)
{
    const std::size_t expected = owner_detail::checked_extent(
        {host.n_rho, host.n_T, host.n_A, host.n_Z});
    for (int field = 0; field < tabular_eos::FieldCount; ++field)
        owner_detail::validate_required_upload(host.free_energy_fields[field],
            host.free_energy_extents[field], expected, "Tabular4 free-energy derivative field");
    owner_detail::validate_required_upload(host.table_valid,host.valid_extent,
        expected,"Tabular4 derivative valid-node mask");
    owner_detail::validate_species_upload(host.specs);
    return host.specs;
}

} // namespace

Tabular4DEOSDeviceOwner::Tabular4DEOSDeviceOwner(
    const Tabular4DEOSHostView &host, cudaStream_t stream)
    : stream_(stream), species_(validate_tabular4_upload(host), stream)
{
    device_ordinal_ =
        owner_detail::current_device_ordinal("query Tabular4 EOS owner device");
    const std::size_t extent = owner_detail::checked_extent(
        {host.n_rho, host.n_T, host.n_A, host.n_Z});
    device_view_.n_rho = host.n_rho;
    device_view_.n_T = host.n_T;
    device_view_.n_A = host.n_A;
    device_view_.n_Z = host.n_Z;
    device_view_.log_rho_min = host.log_rho_min;
    device_view_.log_rho_max = host.log_rho_max;
    device_view_.dlog_rho = host.dlog_rho;
    device_view_.log_T_min = host.log_T_min;
    device_view_.log_T_max = host.log_T_max;
    device_view_.dlog_T = host.dlog_T;
    device_view_.A_min = host.A_min;
    device_view_.A_max = host.A_max;
    device_view_.dA = host.dA;
    device_view_.Z_min = host.Z_min;
    device_view_.Z_max = host.Z_max;
    device_view_.dZ = host.dZ;
    device_view_.energy_reference_shift = host.energy_reference_shift;
    try {
        for (int field = 0; field < tabular_eos::FieldCount; ++field) {
            device_free_energy_[field].upload(
                host.free_energy_fields[field], extent, stream_,
                "upload Tabular4 free-energy field");
            device_view_.free_energy_fields[field] =
                device_free_energy_[field].get();
        }
        device_valid_.upload(
            host.table_valid, extent, stream_,
            "upload Tabular4 derivative validity");
        owner_detail::check_cuda(
            cudaStreamSynchronize(stream_), "complete Tabular4 EOS table upload");
        device_view_.table_valid = device_valid_.get();
        device_view_.specs = species_.view();
    } catch (...) {
        release_after_sync();
        throw;
    }
}

Tabular4DEOSDeviceOwner::~Tabular4DEOSDeviceOwner()
{
    release_after_sync();
}

Tabular4DEOSDeviceOwner::Tabular4DEOSDeviceOwner(
    Tabular4DEOSDeviceOwner &&other) noexcept
    : device_ordinal_(std::exchange(other.device_ordinal_, -1)),
      stream_(std::exchange(other.stream_, nullptr)),
      stream_quiesced_(std::exchange(other.stream_quiesced_, false)),
      species_(std::move(other.species_)),
      device_view_(std::exchange(other.device_view_, {})),
      device_free_energy_(std::move(other.device_free_energy_)),
      device_valid_(std::move(other.device_valid_))
{
}

Tabular4DEOSDeviceOwner &Tabular4DEOSDeviceOwner::operator=(
    Tabular4DEOSDeviceOwner &&other) noexcept
{
    if (this == &other) return *this;
    release_after_sync();
    species_ = std::move(other.species_);
    device_ordinal_ = std::exchange(other.device_ordinal_, -1);
    stream_ = std::exchange(other.stream_, nullptr);
    stream_quiesced_ = std::exchange(other.stream_quiesced_, false);
    device_view_ = std::exchange(other.device_view_, {});
    device_free_energy_ = std::move(other.device_free_energy_);
    device_valid_ = std::move(other.device_valid_);
    return *this;
}

void Tabular4DEOSDeviceOwner::release_after_sync() noexcept
{
    const bool has_storage = !device_valid_.empty()
        || owner_detail::any_allocated(device_free_energy_);
    owner_detail::prepare_release_device(
        device_ordinal_, stream_, has_storage, stream_quiesced_);
    if (has_storage && !stream_quiesced_) {
        species_.mark_stream_quiesced();
    }
    device_valid_.reset();
    owner_detail::reset_all(device_free_energy_);
    device_view_ = {};
    device_ordinal_ = -1;
    stream_quiesced_ = false;
}

bool Tabular4DEOSDeviceOwner::empty() const noexcept
{
    return !owner_detail::any_allocated(device_free_energy_)
        && device_valid_.empty() && species_.empty();
}

} // namespace arch::cuda
