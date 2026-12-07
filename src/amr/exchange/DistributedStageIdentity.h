#pragma once

#if ARCH_MPI_ENABLED
#include <array>
#include <bit>
#include <cstdint>

#include "amr/topology/BlockHandle.h"
#include "core/MpiCollective.h"
#include "data/GlobalDefs.h"
#include "grid/Grid.h"
#include "numerics/curvilinear/GridMetrics.h"

namespace amr {
// Flux, migration and regrid compare the same number of words before moving
// data. Keep the existing operation codes so that mismatched stages disagree.
using DistributedStageWords = std::array<std::uint64_t, 22>;
enum class DistributedStageKind : std::uint64_t {
    FluxRegistration = 1, Reflux = 2, StorageReflux = 3, OwnershipMigration = 4, Regrid = 5
};

inline DistributedStageWords make_distributed_stage_identity(
    const Grid& root, int species, TopologyEpoch epoch, DistributedStageKind kind,
    std::uint64_t sequence, double stage_value, std::uint64_t slot = 0) {
    return {2,
            static_cast<std::uint64_t>(kind),
            static_cast<std::uint64_t>(root.dim),
            static_cast<std::uint64_t>(species),
            epoch.value,
            sequence,
            std::bit_cast<std::uint64_t>(stage_value),
            slot,
            BLOCK_NX,
            BLOCK_NY,
            BLOCK_NZ,
            MAX_NG,
            static_cast<std::uint64_t>(root.nblockx1),
            static_cast<std::uint64_t>(root.nblockx2),
            static_cast<std::uint64_t>(root.nblockx3),
            std::bit_cast<std::uint64_t>(root.x1_min),
            std::bit_cast<std::uint64_t>(root.x1_max),
            std::bit_cast<std::uint64_t>(root.x2_min),
            std::bit_cast<std::uint64_t>(root.x2_max),
            std::bit_cast<std::uint64_t>(root.x3_min),
            std::bit_cast<std::uint64_t>(root.x3_max),
            static_cast<std::uint64_t>(GridMetrics::geometry_from_name(root.geometry))};
}

inline void require_distributed_agreement(const DistributedStageWords& words) {
    DistributedStageWords low{}, high{};
    arch::mpi::check(MPI_Allreduce(words.data(), low.data(), words.size(), MPI_UINT64_T, MPI_MIN, MPI_COMM_WORLD));
    arch::mpi::check(MPI_Allreduce(words.data(), high.data(), words.size(), MPI_UINT64_T, MPI_MAX, MPI_COMM_WORLD));
    if (low != high)
        throw std::invalid_argument("MPI ranks disagree on distributed AMR stage data");
}
} // namespace amr
#endif
