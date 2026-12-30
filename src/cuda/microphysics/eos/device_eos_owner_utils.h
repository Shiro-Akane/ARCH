/**
 * @file device_eos_owner_utils.h
 * @brief Shared upload validation, staging and release helpers for device EOS owners.
 *
 * Concrete owners retain the staging vectors and device arrays. These helpers
 * check extents and presence, enqueue copies and support stream-ordered cleanup;
 * thermodynamic evaluation remains in physics/eos.
 * Workflow:
 * 1. Receive verified EOS tables and species metadata.
 * 2. Prepare or bind EOS views for CUDA microphysics.
 * 3. Expose owned device views without retaining caller buffers.
 */

#pragma once

#include "cuda/common/DeviceAllocation.h"
#include "physics/species/Species.h"

#include <cuda_runtime_api.h>

#include <array>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <utility>

namespace arch::cuda::owner_detail
{

void check_cuda(cudaError_t status, const char *operation);
int current_device_ordinal(const char *operation);

class DeviceTableBuffer
{
public:
    DeviceTableBuffer() = default;
    DeviceTableBuffer(const DeviceTableBuffer &) = delete;
    DeviceTableBuffer &operator=(const DeviceTableBuffer &) = delete;

    DeviceTableBuffer(DeviceTableBuffer &&other) noexcept
        : allocation_(std::move(other.allocation_))
    {
        other.allocation_.reset();
    }

    DeviceTableBuffer &operator=(DeviceTableBuffer &&other) noexcept
    {
        if (this != &other) {
            allocation_.reset();
            if (other.allocation_) {
                allocation_.emplace(std::move(*other.allocation_));
                other.allocation_.reset();
            }
        }
        return *this;
    }

    void upload(const double *host, std::size_t extent, cudaStream_t stream,
                const char *label);
    void reset() noexcept { allocation_.reset(); }
    double *get() const noexcept
    {
        return allocation_ ? allocation_->get() : nullptr;
    }
    std::size_t size() const noexcept
    {
        return allocation_ ? allocation_->size() : 0;
    }
    bool empty() const noexcept { return get() == nullptr; }

private:
    std::optional<DeviceAllocation<double>> allocation_;
};

template <std::size_t N>
bool any_allocated(const std::array<DeviceTableBuffer, N> &buffers) noexcept
{
    for (const auto &buffer : buffers) {
        if (!buffer.empty()) return true;
    }
    return false;
}

inline void prepare_release_device(int device_ordinal, cudaStream_t stream,
                                   bool has_storage,
                                   bool stream_quiesced) noexcept
{
    if (!has_storage || device_ordinal < 0) return;
    if (!stream_quiesced) {
        set_device_and_quiesce_or_terminate(device_ordinal, stream);
    } else {
        require_cuda_success_or_terminate(cudaSetDevice(device_ordinal));
    }
}

template <std::size_t N>
void reset_all(std::array<DeviceTableBuffer, N> &buffers) noexcept
{
    for (auto &buffer : buffers) buffer.reset();
}

std::size_t checked_extent(std::initializer_list<int> dimensions);
void validate_species_upload(SpeciesHostView species);
void validate_required_upload(const double *host, std::size_t actual,
                              std::size_t expected, const char *label);
void validate_optional_upload(const double *host, std::size_t actual,
                              std::size_t expected, const char *label);
void validate_absent_upload(const double *host, std::size_t actual,
                            const char *label);

} // namespace arch::cuda::owner_detail
