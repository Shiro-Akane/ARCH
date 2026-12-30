/** Host heat planes. Pool indices are borrowed from the AMR block store.
 * All migrated interiors are written before topology publication.
 */
#pragma once

#include <array>
#include <cstddef>
#include <vector>
#include "amr/storage/Block.h"
#include "numerics/srhd/HeatFlux.h"

namespace arch::srhd {

struct HeatPool {
    struct Planes {
        double q[3][amr::BLOCK_NX]{};
        int accepted{};
        double& at(FluidState amr::Block::*slot, int k)
        {
            const int role = slot==&amr::Block::fluid_state ? accepted
                : slot==&amr::Block::state_next ? 2 : 1-accepted;
            return q[role][k];
        }
        void rotate() noexcept { accepted = 1-accepted; }
    };
    struct Sample {
        HeatPoint point;
        HeatMaterial coefficients;
        double Q{}, lower{}, upper{};
        Waves left{}, right{};
    };
    std::vector<Planes> blocks;
    std::vector<Sample> cells;
    std::vector<HeatFace> faces;
    std::vector<PartialFace> mass;

    explicit HeatPool(std::size_t capacity) : blocks(capacity) {}
};

} // namespace arch::srhd
