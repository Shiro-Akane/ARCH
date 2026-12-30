/**
 * @file device_species_owner.cpp
 * @brief Upload species metadata and manage its device-array lifetime.
 *
 * Host values are copied into retained staging, then uploaded on the borrowed
 * stream. Shared SpeciesPODView and IdealGasView use the resulting arrays;
 * move/release operations preserve the owner boundary.
 * Workflow:
 * 1. Receive a registered reaction network and species order.
 * 2. Own immutable device network and species metadata.
 * 3. Publish stable device views to burn kernels.
 */

#include "cuda/microphysics/network/device_species_owner.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>
#include <vector>

namespace arch::cuda
{

DeviceSpeciesOwner::DeviceSpeciesOwner(const SpeciesManager &species,
                                       cudaStream_t stream)
    : DeviceSpeciesOwner(species.get_host_view(), stream)
{
}

DeviceSpeciesOwner::DeviceSpeciesOwner(SpeciesHostView species,
                                       cudaStream_t stream)
    : stream_(stream), count_(species.count)
{
    owner_detail::validate_species_upload(species);
    if (count_ == 0) return;
    device_ordinal_ =
        owner_detail::current_device_ordinal("query species owner device");
    std::array<std::vector<double>, 4> host_columns;
    for (auto &values : host_columns)
        values.reserve(static_cast<std::size_t>(count_));
    for (int index = 0; index < count_; ++index) {
        host_columns[0].push_back(species.get_A(index));
        host_columns[1].push_back(species.get_Z(index));
        host_columns[2].push_back(species.get_gamma_ref(index));
        host_columns[3].push_back(species.get_Cv_ref(index));
    }
    const auto extent = static_cast<std::size_t>(count_);
    try {
        device_[0].upload(host_columns[0].data(), extent, stream_, "upload species A");
        device_[1].upload(host_columns[1].data(), extent, stream_, "upload species Z");
        device_[2].upload(host_columns[2].data(), extent, stream_, "upload species gamma");
        device_[3].upload(host_columns[3].data(), extent, stream_, "upload species Cv");
        owner_detail::check_cuda(
            cudaStreamSynchronize(stream_), "complete species metadata upload");
    } catch (...) {
        release_after_sync();
        throw;
    }
}

DeviceSpeciesOwner::~DeviceSpeciesOwner()
{
    release_after_sync();
}

DeviceSpeciesOwner::DeviceSpeciesOwner(DeviceSpeciesOwner &&other) noexcept
    : device_ordinal_(std::exchange(other.device_ordinal_, -1)),
      stream_(std::exchange(other.stream_, nullptr)),
      count_(std::exchange(other.count_, 0)),
      stream_quiesced_(std::exchange(other.stream_quiesced_, false)),
      device_(std::move(other.device_))
{
}

DeviceSpeciesOwner &DeviceSpeciesOwner::operator=(
    DeviceSpeciesOwner &&other) noexcept
{
    if (this == &other) return *this;
    release_after_sync();
    device_ordinal_ = std::exchange(other.device_ordinal_, -1);
    stream_ = std::exchange(other.stream_, nullptr);
    count_ = std::exchange(other.count_, 0);
    stream_quiesced_ = std::exchange(other.stream_quiesced_, false);
    device_ = std::move(other.device_);
    return *this;
}

void DeviceSpeciesOwner::release_after_sync() noexcept
{
    const bool has_storage = owner_detail::any_allocated(device_);
    owner_detail::prepare_release_device(
        device_ordinal_, stream_, has_storage, stream_quiesced_);
    owner_detail::reset_all(device_);
    count_ = 0;
    device_ordinal_ = -1;
    stream_quiesced_ = false;
}

SpeciesPODView DeviceSpeciesOwner::view() const noexcept
{
    return {device_[0].get(), device_[1].get(), device_[2].get(),
            device_[3].get(), count_};
}

IdealGasView DeviceSpeciesOwner::ideal_gas_view(
    double global_gamma) const noexcept
{
    return {view(), global_gamma};
}

bool DeviceSpeciesOwner::empty() const noexcept
{
    return count_ == 0 && !owner_detail::any_allocated(device_);
}

} // namespace arch::cuda
