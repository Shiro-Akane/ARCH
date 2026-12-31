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

// The first half stores an integrated specific energy. The second half
// publishes energy per baryon mass per coordinate second.
ARCH_INLINE double diagnostic_rate(bool first, double opening, double release, double dt)
{
    return first ? release : (opening+release)/dt;
}

ARCH_INLINE bool accept_reaction(const ReactionResult& result, bool rollback, double dt, double rate)
{
    return (!rollback || result.dt_limit>=0.5*dt) && result.composition.valid()
        && math::isfinite(result.release) && math::isfinite(rate);
}

} // namespace arch::srhd
