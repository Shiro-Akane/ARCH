/**
 * @file helm_eos_device_owner.cpp
 * @brief Stage and upload Helmholtz tables without changing EOS mathematics.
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

#include "cuda/microphysics/eos/owners/helm_eos_device_owner.h"

#include "cuda/microphysics/eos/device_eos_owner_utils.h"

#include <cstddef>
#include <stdexcept>
#include <utility>

namespace arch::cuda
{
namespace
{

SpeciesHostView validate_helm_upload(const HelmEosHostView &host)
{
    constexpr std::size_t expected =
        static_cast<std::size_t>(HelmEosView::imax) * HelmEosView::jmax;
    for (int index = 0; index < 9; ++index)
        owner_detail::validate_required_upload(
            host.f[index], host.f_extents[index], expected, "Helm f table");
    for (int index = 0; index < 4; ++index)
        owner_detail::validate_required_upload(
            host.ef_table[index], host.ef_extents[index], expected,
            "Helm ef table");
    owner_detail::validate_required_upload(host.density_nodes, host.node_extents[0],
                                           HelmEosView::imax, "Helm density nodes");
    owner_detail::validate_required_upload(host.temperature_nodes, host.node_extents[1],
                                           HelmEosView::jmax, "Helm temperature nodes");
    if (host.specs.host_owner == nullptr)
        throw std::invalid_argument(
            "Helm upload requires species metadata ownership.");
    if (!std::isfinite(host.coulomb_mult) || host.coulomb_mult < 0.0 || host.coulomb_mult > 1.0)
        throw std::invalid_argument("Helm upload requires a Coulomb fraction in [0,1]");
    owner_detail::validate_species_upload(host.specs);
    return host.specs;
}

} // namespace

HelmEosDeviceOwner::HelmEosDeviceOwner(const HelmEos &host,
                                       cudaStream_t stream)
    : HelmEosDeviceOwner(host.get_view(), stream)
{
}

HelmEosDeviceOwner::HelmEosDeviceOwner(const HelmEosHostView &source,
                                       cudaStream_t stream)
    : stream_(stream), species_(validate_helm_upload(source), stream)
{
    device_ordinal_ =
        owner_detail::current_device_ordinal("query Helm EOS owner device");
    constexpr std::size_t extent =
        static_cast<std::size_t>(HelmEosView::imax) * HelmEosView::jmax;
    try {
        for (int index = 0; index < 9; ++index) {
            device_f_[index].upload(
                source.f[index], extent, stream_, "upload Helm f");
            device_view_.f[index] = device_f_[index].get();
        }
        for (int index = 0; index < 4; ++index) {
            device_ef_[index].upload(
                source.ef_table[index], extent, stream_, "upload Helm ef");
            device_view_.ef_table[index] = device_ef_[index].get();
        }
        const double *nodes[]{source.density_nodes, source.temperature_nodes};
        for (int axis = 0; axis < 2; ++axis) {
            device_nodes_[axis].upload(
                nodes[axis], source.node_extents[axis], stream_,
                "upload Helm axis nodes");
        }
        owner_detail::check_cuda(
            cudaStreamSynchronize(stream_), "complete Helm EOS table upload");
        device_view_.density_nodes = device_nodes_[0].get();
        device_view_.temperature_nodes = device_nodes_[1].get();
        device_view_.specs = species_.view();
        device_view_.coulomb_mult = source.coulomb_mult;
    } catch (...) {
        release_after_sync();
        throw;
    }
}

HelmEosDeviceOwner::~HelmEosDeviceOwner()
{
    release_after_sync();
}

HelmEosDeviceOwner::HelmEosDeviceOwner(HelmEosDeviceOwner &&other) noexcept
    : device_ordinal_(std::exchange(other.device_ordinal_, -1)),
      stream_(std::exchange(other.stream_, nullptr)),
      stream_quiesced_(std::exchange(other.stream_quiesced_, false)),
      species_(std::move(other.species_)),
      device_view_(std::exchange(other.device_view_, {})),
      device_f_(std::move(other.device_f_)),
      device_ef_(std::move(other.device_ef_)),
      device_nodes_(std::move(other.device_nodes_))
{
}

HelmEosDeviceOwner &HelmEosDeviceOwner::operator=(
    HelmEosDeviceOwner &&other) noexcept
{
    if (this == &other) return *this;
    release_after_sync();
    species_ = std::move(other.species_);
    device_ordinal_ = std::exchange(other.device_ordinal_, -1);
    stream_ = std::exchange(other.stream_, nullptr);
    stream_quiesced_ = std::exchange(other.stream_quiesced_, false);
    device_view_ = std::exchange(other.device_view_, {});
    device_f_ = std::move(other.device_f_);
    device_ef_ = std::move(other.device_ef_);
    device_nodes_ = std::move(other.device_nodes_);
    return *this;
}

void HelmEosDeviceOwner::release_after_sync() noexcept
{
    const bool has_storage = owner_detail::any_allocated(device_f_)
        || owner_detail::any_allocated(device_ef_)
        || owner_detail::any_allocated(device_nodes_);
    owner_detail::prepare_release_device(
        device_ordinal_, stream_, has_storage, stream_quiesced_);
    if (has_storage && !stream_quiesced_) {
        species_.mark_stream_quiesced();
    }
    owner_detail::reset_all(device_f_);
    owner_detail::reset_all(device_ef_);
    owner_detail::reset_all(device_nodes_);
    device_view_ = {};
    device_ordinal_ = -1;
    stream_quiesced_ = false;
}

bool HelmEosDeviceOwner::empty() const noexcept
{
    return !owner_detail::any_allocated(device_f_)
        && !owner_detail::any_allocated(device_ef_)
        && !owner_detail::any_allocated(device_nodes_) && species_.empty();
}

} // namespace arch::cuda
