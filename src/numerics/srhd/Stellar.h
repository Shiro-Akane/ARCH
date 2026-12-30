/**
 * @file Stellar.h
 * @brief Moving Helmholtz matter with a fixed baryon reference mass.
 *
 * The table view is borrowed. Its provenance, allocation and residence
 * belong to the backend. No Newtonian burn cache enters this inversion.
 */
#pragma once

#include "numerics/srhd/NuclearMass.h"
#include "numerics/srhd/HeatTensor.h"

namespace arch::srhd {

struct Thermodynamics {
    double p{}, thermal{}, cv{}, dp_drho{}, dp_dt{}, de_dy{}, de_dz{};
};

template<class Table>
struct Stellar {
    const Table& table;

    ARCH_INLINE bool in_density_range(double rho, const Fractions& x) const
    {
        if (!x.valid() || table.specs.count != Fractions::count || !table.density_nodes
            || !table.temperature_nodes) return false;
        typename Table::CompositionState composition{};
        table.prepare_composition(x.x,composition);
        const double axis = rho*composition.ye;
        return axis >= table.density_nodes[0] && axis <= table.density_nodes[Table::imax-1];
    }

    ARCH_HEAVY_INLINE bool evaluate(double rho, double t, const Fractions& x,
                                    Thermodynamics& out) const
    {
        if (!in_density_range(rho,x) || !(t >= table.temperature_nodes[0]
                && t <= table.temperature_nodes[Table::jmax-1])) return false;
        typename Table::ThermodynamicDerivatives jet{};
        table.calc_thermo_with_cv(rho,t,x.x,out.p,out.thermal,&out.cv,&jet,nullptr,
                                  Table::JetRequest::FirstLaw);
        out.dp_drho = jet.pressure_density;
        out.dp_dt = jet.pressure_temperature;
        out.de_dy = jet.energy_y;
        out.de_dz = jet.energy_z;
        return out.p > 0 && out.cv > 0 && out.dp_drho > 0 && out.thermal > 0
            && math::isfinite(out.p) && math::isfinite(out.dp_dt)
            && math::isfinite(out.cv) && math::isfinite(out.thermal);
    }

    ARCH_INLINE Recovery point(double rho, double vx, double vy, double vz, double t,
                               const Thermodynamics& a, double offset) const
    {
        const double b2 = beta2(vx,vy,vz);
        if (!(b2 < 1)) return {{},Failure::superluminal};
        const double e = a.thermal+offset, h = c2+e+a.p/rho;
        const double sound2 = (a.dp_drho + t*(a.dp_dt/rho)*(a.dp_dt/rho)/a.cv)/h;
        SrPrimitive v{rho,vx,vy,vz,a.p,t,e,sound2,1/std::sqrt(1-b2),a.thermal};
        if (!admissible(v)) return {{},Failure::eos};
        return {v,Failure::none};
    }

    ARCH_HEAVY_INLINE Recovery primitive(double rho, double vx, double vy, double vz,
                                         double t, const Fractions& x) const
    {
        Thermodynamics a;
        if (!evaluate(rho,t,x,a)) return {{},Failure::eos};
        return point(rho,vx,vy,vz,t,a,nuclear_offset(x));
    }

    ARCH_HEAVY_INLINE Recovery from_pressure(const SrPrimitive& v, const Fractions& x) const
    {
        if (!in_density_range(v.rho,x)) return {{},Failure::eos};
        const double t = table.invert_temperature_uncached(v.rho,v.pressure,x.x,true);
        return primitive(v.rho,v.vx,v.vy,v.vz,t,x);
    }

    // Try the previous temperature only inside this one inversion. A miss
    // falls back to the EOS's own bracketed inverse, never to a cached answer.
    ARCH_HEAVY_INLINE double temperature(double rho, double e, const Fractions& x, double seed) const
    {
        constexpr double eps = std::numeric_limits<double>::epsilon();
        double t = seed;
        for (int i=0; i<6 && t>=table.temperature_nodes[0]
                         && t<=table.temperature_nodes[Table::jmax-1]; ++i) {
            double p, value, cv;
            table.calc_thermo_with_cv(rho,t,x.x,p,value,&cv);
            if (!(cv > 0)) break;
            const double delta = (value-e)/cv;
            if (std::abs(value-e) <= 64*eps*e && std::abs(delta) <= 4*eps*t) return t;
            t -= delta;
        }
        return table.invert_temperature_uncached(rho,e,x.x,false);
    }

    // z = p/(D c^2), alpha = 1/W, s = S/(D c). The nested solve enforces
    // both energy and momentum at every pressure trial. The pressure residual
    // uses the exact thermal derivative along the energy constraint.
    ARCH_HEAVY_INLINE Recovery recover(SrConserved u, const Fractions& x, double Q = 0) const
    {
        if (!finite(u) || !(u.D > 0) || !x.valid()) return {};
        if (!math::isfinite(Q) || (Q!=0 && (u.sy!=0 || u.sz!=0))) return {};
        const double relative = (u.sx-Q/c)/u.D;
        const double sx = relative/c, sy = (u.sy/u.D)/c, sz = (u.sz/u.D)/c;
        const double s2 = sx*sx+sy*sy+sz*sz;
        const double work = Q == 0 ? s2 : sx*(((u.sx+Q/c)/u.D)/c);
        const double y = (u.tau/u.D)/c2, h0 = 1+y;
        if (!(h0 > std::sqrt(s2)) || !math::isfinite(h0)) return {{},Failure::outside_domain};
        const double offset = nuclear_offset(x);
        double lo = 0, hi = h0;
        double z = 0, last_t = 0;
        // Density grows with trial pressure. The zero-pressure guess may
        // miss the chart even when the physical root is inside. Bound the
        // search in the same arithmetic as the EOS, never clamp an input.
        if (!in_density_range(u.D*std::sqrt(1-(s2/h0)/h0),x)) {
            if (!table.density_nodes || !table.temperature_nodes
                || table.specs.count != Fractions::count) return {};
            typename Table::CompositionState composition{};
            table.prepare_composition(x.x,composition);
            const auto axis = [&](double trial) {
                const double h = h0+trial;
                return (u.D*std::sqrt(1-(s2/h)/h))*composition.ye;
            };
            const double min_axis = table.density_nodes[0];
            if (axis(0)>table.density_nodes[Table::imax-1] || axis(hi)<min_axis)
                return {{},Failure::outside_domain};
            double lower=0, upper=hi;
            for (int i=0; i<64; ++i) {
                const double mid=lower+0.5*(upper-lower);
                if (axis(mid)<min_axis) lower=mid;
                else upper=mid;
            }
            z = lo = upper;
        }
        constexpr double eps = std::numeric_limits<double>::epsilon();
        for (int iteration=1; iteration<=64; ++iteration) {
            const double H = h0+z;
            const double b2 = (s2/H)/H;
            const double alpha = std::sqrt(1-b2);
            const double rho = u.D*alpha;
            if (!in_density_range(rho,x)) {
                if (!(z>lo)) return {{},Failure::outside_domain,iteration};
                hi=z;
                z=lo+0.5*(hi-lo);
                continue;
            }
            // Keep 1-alpha as beta^2/(1+alpha) in nonrelativistic flows.
            const double thermal = (y + (b2/(1+alpha)-work/H))*(c2/alpha) - offset;
            const double t = temperature(rho,thermal,x,last_t);
            Thermodynamics a;
            if (!evaluate(rho,t,x,a)) return {{},Failure::eos,iteration};
            last_t = t;
            const double p = (a.p/u.D)/c2, f = p-z;
            if (std::abs(f) <= 2.e-12*p || H == h0+p) {
                auto out = point(rho,relative/H,(u.sy/u.D)/H,(u.sz/u.D)/H,t,a,offset);
                out.iterations = iteration;
                if (!out) return out;
                out.residual = heat_residual(u,out.point,Q);
                if (!(out.residual <= 2.e-9)) out.failure = Failure::residual;
                return out;
            }
            if (f < 0) hi = z; else lo = z;
            const double da = b2/(alpha*H);
            const double g = da*(1+((a.thermal+offset)+(a.p-t*a.dp_dt)/rho)/c2)-(work/H)/H;
            const double df = da*(a.dp_drho/c2) - (a.dp_dt/(rho*a.cv))*g-1;
            const double proposal = z - f/df;
            z = proposal > lo && proposal < hi && math::isfinite(proposal)
                ? proposal : lo+0.5*(hi-lo);
            if (!(z > lo && z < hi) && hi-lo <= 4*eps*hi) break;
        }
        return {{},Failure::iteration,64,std::numeric_limits<double>::infinity()};
    }
};

} // namespace arch::srhd
