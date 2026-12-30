/**
 * @file State.h
 * @brief Local inertial fluid states and fluxes in CGS.
 *
 * A backend owns the planes and scratch space. These values never own or
 * alias that storage. In particular S/D is not the three-velocity.
 */
#pragma once

#include <cmath>
#include <limits>

#include "core/MathClassification.h"
#include "physics/constant/PhysicalConstants.h"

namespace arch::srhd {

inline constexpr double c = constants::relativity::cgs::speed_of_light;
inline constexpr double c2 = c*c;

struct SrConserved {
    double D, sx, sy, sz, tau;
};

struct SrPrimitive {
    double rho, vx, vy, vz, pressure, temperature;
    double energy;       // specific, excluding the fixed reference rest mass
    double sound2;       // adiabatic sound speed squared divided by c^2
    double W;
    double thermal;      // EOS energy before the mass offset, for thermal controls
};

enum class Failure : unsigned char {
    none, invalid_input, superluminal, outside_domain, eos, iteration, residual, limits, transport
};

inline const char* failure_reason(Failure reason)
{
    switch (reason) {
    case Failure::none: return "valid";
    case Failure::invalid_input: return "invalid or nonfinite state";
    case Failure::superluminal: return "speed reaches the speed of light";
    case Failure::outside_domain: return "outside the recoverable thermodynamic domain";
    case Failure::eos: return "equation of state failure";
    case Failure::iteration: return "iteration limit";
    case Failure::residual: return "conservative round-trip error";
    case Failure::transport: return "invalid longitudinal heat law or signal spectrum";
    case Failure::limits: return "configured density or energy bounds exceeded";
    }
    return "unrecognized failure";
}

struct Recovery {
    SrPrimitive point{};
    Failure failure{Failure::invalid_input};
    int iterations{};
    double residual{};
    double repair{};      // no floor or atmosphere in this implementation
    ARCH_INLINE explicit operator bool() const { return failure == Failure::none; }
};

ARCH_INLINE SrConserved operator+(SrConserved a, SrConserved b)
{
    return {a.D+b.D, a.sx+b.sx, a.sy+b.sy, a.sz+b.sz, a.tau+b.tau};
}

ARCH_INLINE SrConserved operator-(SrConserved a, SrConserved b)
{
    return {a.D-b.D, a.sx-b.sx, a.sy-b.sy, a.sz-b.sz, a.tau-b.tau};
}

ARCH_INLINE SrConserved operator*(double s, SrConserved a)
{
    return {s*a.D, s*a.sx, s*a.sy, s*a.sz, s*a.tau};
}

ARCH_INLINE bool finite(SrConserved u)
{
    return math::isfinite(u.D) && math::isfinite(u.sx) && math::isfinite(u.sy)
        && math::isfinite(u.sz) && math::isfinite(u.tau);
}

ARCH_INLINE double beta2(double vx, double vy, double vz)
{
    const double x = vx/c, y = vy/c, z = vz/c;
    return x*x + y*y + z*z;
}

ARCH_INLINE bool admissible(const SrPrimitive& v)
{
    return v.rho > 0 && v.pressure > 0 && v.temperature > 0 && v.W >= 1
        && math::isfinite(v.rho) && math::isfinite(v.pressure)
        && math::isfinite(v.temperature) && math::isfinite(v.energy) && math::isfinite(v.W)
        && beta2(v.vx, v.vy, v.vz) < 1 && v.sound2 > 0 && v.sound2 < 1
        && c2 + v.energy + v.pressure/v.rho > 0;
}

// Separate rest mass before subtracting the pressure. In the cold limit
// W-1 = beta^2 W^2/(W+1), even when W itself rounds to exactly one.
ARCH_INLINE SrConserved conserved(const SrPrimitive& v)
{
    const double b2 = beta2(v.vx, v.vy, v.vz), w2 = v.W*v.W;
    const double d = v.rho*v.W;
    const double inertia = w2 * (v.rho + (v.rho*v.energy + v.pressure)/c2);
    const double tau = d*c2*(b2*w2/(v.W+1)) + w2*(v.rho*v.energy + v.pressure*b2);
    return {d, inertia*v.vx, inertia*v.vy, inertia*v.vz, tau};
}

// Scale each field by its physical amplitude. No rest-energy floor in the
// reduced energy residual: a large rest mass must not hide a thermal error.
ARCH_INLINE double difference(double x, double y)
{
    if (x == y) return 0;
    return std::abs(x-y) / std::fmax(std::abs(x), std::abs(y));
}

ARCH_INLINE double roundtrip(SrConserved u, SrConserved v)
{
    if (!finite(u) || !finite(v)) return std::numeric_limits<double>::infinity();
    return std::fmax(difference(u.D, v.D),
        std::fmax(std::fmax(difference(u.sx, v.sx), difference(u.sy, v.sy)),
                  std::fmax(difference(u.sz, v.sz), difference(u.tau, v.tau))));
}

// A CGS momentum may carry more representable bits than its primitive
// velocity if that velocity is subnormal. In this one case test the inverse
// image exactly: the nearest representable velocity must be the one returned,
// and the defect must fit the rounding cell of one multiplication/division.
// Never replace the stored momentum or apply a scale floor to other fields.
ARCH_INLINE double momentum_residual(double expected, double actual, double velocity, double inertia)
{
    if (std::abs(velocity) < std::numeric_limits<double>::min()
        && std::abs(expected) < std::numeric_limits<double>::min()
        && inertia > 0 && math::isfinite(inertia) && velocity == expected/inertia
        && std::abs(expected-actual) <= (1+inertia)*std::numeric_limits<double>::denorm_min())
        return 0;
    return difference(expected,actual);
}

ARCH_INLINE double perfect_fluid_residual(SrConserved u, const SrPrimitive& v)
{
    const auto w = conserved(v);
    if (!finite(w)) return std::numeric_limits<double>::infinity();
    const double inertia = v.W*v.W*(v.rho+(v.rho*v.energy+v.pressure)/c2);
    return std::fmax(std::fmax(difference(u.D,w.D),difference(u.tau,w.tau)),
        std::fmax(momentum_residual(u.sx,w.sx,v.vx,inertia),
        std::fmax(momentum_residual(u.sy,w.sy,v.vy,inertia),
                  momentum_residual(u.sz,w.sz,v.vz,inertia))));
}

struct Waves {
    double left, right;  // dimensional face speeds
};

// Eigenvalues normal to a Cartesian x face. Transverse velocities enter
// through W and the denominator, including in a one-dimensional mesh.
ARCH_INLINE Waves waves(const SrPrimitive& v)
{
    const double b = v.vx/c, a2 = v.sound2, inv_w2 = 1/(v.W*v.W);
    const double denom = (1-a2) + a2*inv_w2;
    const double center = b*(1-a2);
    const double delta = std::sqrt(a2*inv_w2*((1-b*b)*(1-a2) + a2*inv_w2));
    return {c*((center-delta)/denom), c*((center+delta)/denom)};
}

ARCH_INLINE SrConserved flux(SrConserved u, const SrPrimitive& v)
{
    return {u.D*v.vx, u.sx*v.vx+v.pressure, u.sy*v.vx, u.sz*v.vx,
            (u.tau+v.pressure)*v.vx};
}

struct Hlle {
    double left, right;

    template<class Value>
    ARCH_INLINE Value solve(Value ul, Value ur, Value fl, Value fr) const
    {
        if (left >= 0) return fl;
        if (right <= 0) return fr;
        // The difference form returns fl bit-for-bit in constant states.
        return fl + (left/(right-left)) * (right*(ur-ul) - (fr-fl));
    }
};

ARCH_INLINE Hlle bounds(Waves a, Waves b)
{
    return {std::fmin(a.left, b.left), std::fmax(a.right, b.right)};
}

} // namespace arch::srhd
