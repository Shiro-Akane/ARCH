/**
 * @file tabular3_eos_device_owner.cpp
 * @brief Stage and upload Tabular3D tables without changing EOS mathematics.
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

#include "cuda/microphysics/eos/owners/tabular3_eos_device_owner.h"

#include "cuda/microphysics/eos/device_eos_owner_utils.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace arch::cuda
{
namespace
{

SpeciesHostView validate_tabular3_upload(const Tabular3DEOSHostView &host)
{
    const std::size_t expected = owner_detail::checked_extent(
        {host.n_rho, host.n_T, host.n_X});
    const double *source[6]{
        host.table_P, host.table_E, host.table_cs, host.table_cv,
        host.table_dP_drho, host.table_dP_dT};
    if (!host.native_direct) {
        for (int index = 0; index < 6; ++index)
            owner_detail::validate_absent_upload(
                source[index], host.table_extents[index],
                "Tabular3 direct table");
        for (int field = 0; field < tabular_eos::FieldCount; ++field)
            owner_detail::validate_required_upload(
                host.free_energy_fields[field],
                host.free_energy_extents[field], expected,
                "Tabular3 free-energy derivative field");
    } else {
        for (int index = 0; index < 4; ++index)
            owner_detail::validate_required_upload(
                source[index], host.table_extents[index], expected,
                "Tabular3 required direct table");
        for (int index = 4; index < 6; ++index)
            owner_detail::validate_optional_upload(
                source[index], host.table_extents[index], expected,
                "Tabular3 optional direct table");
        for (int field = 0; field < tabular_eos::FieldCount; ++field)
            owner_detail::validate_absent_upload(
                host.free_energy_fields[field],
                host.free_energy_extents[field],
                "Tabular3 free-energy derivative field");
    }
    const std::size_t axis_counts[]{static_cast<std::size_t>(host.n_rho),
        static_cast<std::size_t>(host.n_T), static_cast<std::size_t>(host.n_X)};
    for (int axis = 0; axis < 3; ++axis) {
        if (host.native_direct)
            owner_detail::validate_required_upload(host.axis_nodes[axis],
                host.axis_extents[axis], axis_counts[axis], "Tabular3 native axis");
        else
            owner_detail::validate_optional_upload(host.axis_nodes[axis],
                host.axis_extents[axis], axis_counts[axis], "Tabular3 explicit axis");
    }
    if (host.native_direct) {
        owner_detail::validate_required_upload(host.table_dP_de,
            host.dp_de_extent, expected, "Tabular3 source dp/de field");
        owner_detail::validate_required_upload(host.table_valid,
            host.valid_extent, expected, "Tabular3 native valid-node mask");
    } else {
        owner_detail::validate_absent_upload(host.table_dP_de,
            host.dp_de_extent, "Tabular3 source dp/de field");
            owner_detail::validate_required_upload(host.table_valid,
                host.valid_extent, expected, "Tabular3 derivative valid-node mask");
    }
    owner_detail::validate_species_upload(host.specs);
    return host.specs;
}

} // namespace

Tabular3DEOSDeviceOwner::Tabular3DEOSDeviceOwner(
    const Tabular3DEOSHostView &host, cudaStream_t stream)
    : stream_(stream), species_(validate_tabular3_upload(host), stream)
{
    device_ordinal_ =
        owner_detail::current_device_ordinal("query Tabular3 EOS owner device");
    const std::size_t extent = owner_detail::checked_extent(
        {host.n_rho, host.n_T, host.n_X});
    device_view_.n_rho = host.n_rho;
    device_view_.n_T = host.n_T;
    device_view_.n_X = host.n_X;
    device_view_.log_rho_min = host.log_rho_min;
    device_view_.log_rho_max = host.log_rho_max;
    device_view_.dlog_rho = host.dlog_rho;
    device_view_.log_T_min = host.log_T_min;
    device_view_.log_T_max = host.log_T_max;
    device_view_.dlog_T = host.dlog_T;
    device_view_.X_min = host.X_min;
    device_view_.X_max = host.X_max;
    device_view_.dX = host.dX;
    device_view_.target_species_id = host.target_species_id;
    device_view_.native_direct = host.native_direct;
    device_view_.energy_reference_shift = host.energy_reference_shift;
    device_view_.pressure_transform = host.pressure_transform;
    device_view_.energy_transform = host.energy_transform;
    device_view_.source_energy_shift = host.source_energy_shift;
    const double *source[6]{
        host.table_P, host.table_E, host.table_cs, host.table_cv,
        host.table_dP_drho, host.table_dP_dT};
    try {
        if (!host.native_direct) {
            for (int field = 0; field < tabular_eos::FieldCount; ++field) {
                device_free_energy_[field].upload(
                    host.free_energy_fields[field], extent, stream_,
                    "upload Tabular3 free-energy field");
                device_view_.free_energy_fields[field] =
                    device_free_energy_[field].get();
            }
        } else {
            for (int index = 0; index < 6; ++index) {
                device_[index].upload(
                    source[index], host.table_extents[index], stream_,
                    "upload Tabular3 direct table");
            }
            device_view_.table_P = device_[0].get();
            device_view_.table_E = device_[1].get();
            device_view_.table_cs = device_[2].get();
            device_view_.table_cv = device_[3].get();
            device_view_.table_dP_drho = device_[4].get();
            device_view_.table_dP_dT = device_[5].get();
        }
        {
            const double *native_source[]{host.axis_nodes[0], host.axis_nodes[1],
                host.axis_nodes[2], host.table_dP_de, host.table_valid};
            const std::size_t native_extent[]{host.axis_extents[0],
                host.axis_extents[1], host.axis_extents[2],
                host.dp_de_extent, host.valid_extent};
            for (int field = 0; field < 5; ++field) {
                device_native_[field].upload(
                    native_source[field], native_extent[field], stream_,
                    "upload Tabular3 native metadata");
            }
            for (int axis = 0; axis < 3; ++axis)
                device_view_.axis_nodes[axis] = device_native_[axis].get();
            device_view_.table_dP_de = device_native_[3].get();
            device_view_.table_valid = device_native_[4].get();
        }
        owner_detail::check_cuda(
            cudaStreamSynchronize(stream_), "complete Tabular3 EOS table upload");
        device_view_.specs = species_.view();
    } catch (...) {
        release_after_sync();
        throw;
    }
}

Tabular3DEOSDeviceOwner::~Tabular3DEOSDeviceOwner()
{
    release_after_sync();
}

Tabular3DEOSDeviceOwner::Tabular3DEOSDeviceOwner(
    Tabular3DEOSDeviceOwner &&other) noexcept
    : device_ordinal_(std::exchange(other.device_ordinal_, -1)),
      stream_(std::exchange(other.stream_, nullptr)),
      stream_quiesced_(std::exchange(other.stream_quiesced_, false)),
      species_(std::move(other.species_)),
      device_view_(std::exchange(other.device_view_, {})),
      device_(std::move(other.device_)),
      device_free_energy_(std::move(other.device_free_energy_)),
      device_native_(std::move(other.device_native_))
{
}

Tabular3DEOSDeviceOwner &Tabular3DEOSDeviceOwner::operator=(
    Tabular3DEOSDeviceOwner &&other) noexcept
{
    if (this == &other) return *this;
    release_after_sync();
    species_ = std::move(other.species_);
    device_ordinal_ = std::exchange(other.device_ordinal_, -1);
    stream_ = std::exchange(other.stream_, nullptr);
    stream_quiesced_ = std::exchange(other.stream_quiesced_, false);
    device_view_ = std::exchange(other.device_view_, {});
    device_ = std::move(other.device_);
    device_free_energy_ = std::move(other.device_free_energy_);
    device_native_ = std::move(other.device_native_);
    return *this;
}

void Tabular3DEOSDeviceOwner::release_after_sync() noexcept
{
    const bool has_storage = owner_detail::any_allocated(device_)
        || owner_detail::any_allocated(device_free_energy_)
        || owner_detail::any_allocated(device_native_);
    owner_detail::prepare_release_device(
        device_ordinal_, stream_, has_storage, stream_quiesced_);
    if (has_storage && !stream_quiesced_) {
        species_.mark_stream_quiesced();
    }
    owner_detail::reset_all(device_);
    owner_detail::reset_all(device_free_energy_);
    owner_detail::reset_all(device_native_);
    device_view_ = {};
    device_ordinal_ = -1;
    stream_quiesced_ = false;
}

bool Tabular3DEOSDeviceOwner::empty() const noexcept
{
    return !owner_detail::any_allocated(device_)
        && !owner_detail::any_allocated(device_native_)
        && !owner_detail::any_allocated(device_free_energy_)
        && species_.empty();
}

} // namespace arch::cuda
