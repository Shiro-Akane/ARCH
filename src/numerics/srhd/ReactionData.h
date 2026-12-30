/** Backend-owned linear workspace and value-only feedback from a local burn. */
#pragma once
#include "data/GlobalDefs.h"
#include "numerics/linalg/DenseWrap.h"
#include "numerics/srhd/Composition.h"

namespace arch::srhd {

inline constexpr int reactions = Fractions::count;
struct BurnWorkspace {
    DenseMatrixData<reactions> system;
    double jacobian[reactions*reactions];
    double correction[reactions];
};

struct ReactionResult {
    Fractions composition{};
    BurnOdeStatus status{BurnOdeStatus::Stalled};
    int attempted{}, accepted{}, rejected{}, iterations{};
    double Q{};
    double release{}, dt_limit{1.e99}, proper_time{}, residual{};
    ARCH_INLINE explicit operator bool() const
    {
        return status == BurnOdeStatus::OdeSuccess || status == BurnOdeStatus::ActivationSkipped;
    }
};

} // namespace arch::srhd
