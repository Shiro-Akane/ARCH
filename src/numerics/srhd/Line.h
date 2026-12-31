/** Borrowed views of a 1D finite-volume stage. The first and last cells
 * are ghosts. Interior i reads faces i-1 and i, including a 2:1 join.
 * Only active channels supply non-null storage.
 */
#pragma once

#include "numerics/srhd/Reconstruction.h"
#include "numerics/srhd/HeatFlux.h"

namespace arch::srhd {

struct Cell {
    FaceState center;
    double dx, enuc;
};

struct Traces { FaceState lower, upper; };

struct LineOptions {
    dispatch::BoundaryFeature left, right;
    dispatch::LimiterId limiter;
    bool linear;
    double diffusion_cfl;
};

struct Line {
    LineOptions options;
    int count;
    Cell* cells;
    Traces* edges;
    SrConserved* faces;

    struct Composition {
        Fractions *cells{}, *lower{}, *upper{}, *flux{};
    } mix;
    struct Heat {
        HeatSample* cells{};
        HeatFace* faces{};
        PartialFace* mass{};
    } heat;

    ARCH_INLINE Stencil stencil(int i) const
    {
        return {cells[i-1].dx,cells[i].dx,cells[i+1].dx,options.limiter};
    }

    ARCH_INLINE int ghost_source(bool right) const
    {
        const auto side=right ? options.right : options.left;
        const bool periodic=side==dispatch::BoundaryFeature::Periodic;
        return right ? (periodic ? 1 : count) : (periodic ? count : 1);
    }

    ARCH_INLINE void fill_ghost(bool right) const
    {
        using enum dispatch::BoundaryFeature;
        const int g=right ? count+1 : 0;
        const auto side=right ? options.right : options.left;
        const int i=ghost_source(right);
        cells[g]=cells[i];
        if (side==Reflecting) cells[g].center=reflect(cells[i].center);
        if (mix.cells) mix.cells[g]=mix.cells[i];
        if (heat.cells) heat.cells[g].Q=(side==Reflecting ? -1 : 1)*heat.cells[i].Q;
    }

    ARCH_INLINE double time_limit(int i, double cfl, double fastest) const
    {
        const auto& entry=cells[i];
        return heat.cells
            ? heat.cells[i].point.time_limit(entry.dx,fastest,cfl,options.diffusion_cfl)
            : cfl*entry.dx/signal(waves(entry.center.v));
    }
};

} // namespace arch::srhd
