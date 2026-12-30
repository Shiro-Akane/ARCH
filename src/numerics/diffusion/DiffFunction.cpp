/**
 * @file DiffFunction.cpp
 * @brief Computes Runge-Kutta-Legendre (RKL) super-time-stepping stages and coefficients.
 *
 * Workflow:
 * 1. Calculate the required number of stages (s) based on the ratio dt_hydro / dt_diff.
 * 2. Generate the recurrence coefficients (mu, nu, tilde_mu, gamma) for each stage j=1..s.
 */

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "numerics/diffusion/DiffFunction.h"

// RKL stage-count and recurrence-coefficient utilities.

namespace DiffFunction
{
    namespace
    {
        void validate_stage_inputs(double dt_hydro, double dt_diff, double cfl)
        {
            if (!std::isfinite(dt_hydro) || dt_hydro < 0.0)
                throw std::invalid_argument("DiffFunction::compute_stages requires finite non-negative dt_hydro");
            if (!std::isfinite(dt_diff) || !(dt_diff > 0.0))
                throw std::invalid_argument("DiffFunction::compute_stages requires finite positive dt_diff");
            if (!std::isfinite(cfl) || !(cfl > 0.0))
                throw std::invalid_argument("DiffFunction::compute_stages requires finite positive cfl");
        }

        void validate_stable_step_inputs(double dt_forward_euler, double cfl, int stages)
        {
            if (!std::isfinite(dt_forward_euler) || !(dt_forward_euler > 0.0)
                || !std::isfinite(cfl) || !(cfl > 0.0) || stages <= 0)
                throw std::invalid_argument("DiffFunction::stable_step requires finite positive dt/cfl and positive stages");
        }
    }

    // 1. Stage calculations
    int compute_stages_rkl1(double dt_hydro, double dt_diff, double cfl, int max_stages)
    {
        validate_stage_inputs(dt_hydro, dt_diff, cfl);
        const int stage_cap = usable_max_stages_rkl1(max_stages);
        const double scaled_fe = cfl * dt_diff;
        if (dt_hydro <= scaled_fe) return 1;
        // Shifted Legendre stability interval: dt_STS/dt_FE = s(s+1)/2.
        const double ratio = dt_hydro / scaled_fe;
        const double raw_s = std::ceil(0.5 * (std::sqrt(1.0 + 8.0 * ratio) - 1.0));
        if (!std::isfinite(raw_s) || raw_s >= static_cast<double>(stage_cap))
            return stage_cap;
        const int s = std::max(1, static_cast<int>(raw_s));
        return std::min(s, stage_cap);
    }

    int compute_stages_rkl2(double dt_hydro, double dt_diff, double cfl, int max_stages)
    {
        validate_stage_inputs(dt_hydro, dt_diff, cfl);
        const int stage_cap = usable_max_stages_rkl2(max_stages);
        const double scaled_fe = cfl * dt_diff;
        if (dt_hydro <= scaled_fe) return 2;
        // For RKL2, dt_STS \approx (s^2 + s - 2)/4 dt_diff
        // 4 * dt_hydro / (cfl * dt_diff) = s^2 + s - 2
        // s \approx sqrt(4 * ratio + 2.25) - 0.5
        const double ratio = dt_hydro / scaled_fe;
        const double raw_s = std::ceil(std::sqrt(4.0 * ratio + 2.25) - 0.5);
        if (!std::isfinite(raw_s) || raw_s >= static_cast<double>(stage_cap))
            return stage_cap;

        // RKL2 requires at least two stages. Odd stage counts are selected below
        // to match the supported recurrence and stage-cap convention.
        int s = std::max(2, static_cast<int>(raw_s));
        // Use the next odd stage count when it remains within the configured cap.
        if (s % 2 == 0) {
            if (s >= stage_cap) return stage_cap;
            ++s;
        }

        if (s > stage_cap) {
            s = stage_cap;
            if (s % 2 == 0 && s > 2) --s;
        }
        return s;
    }


    int usable_max_stages_rkl1(int max_stages)
    {
        return std::max(1, max_stages);
    }

    int usable_max_stages_rkl2(int max_stages)
    {
        int stages = std::max(2, max_stages);
        if (stages % 2 == 0 && stages > 2) --stages;
        return stages;
    }

    double stable_step_rkl1(double dt_forward_euler, double cfl, int stages)
    {
        validate_stable_step_inputs(dt_forward_euler, cfl, stages);
        const double sd = static_cast<double>(stages);
        return cfl * dt_forward_euler * sd * (sd + 1.0) / 2.0;
    }

    double stable_step_rkl2(double dt_forward_euler, double cfl, int stages)
    {
        validate_stable_step_inputs(dt_forward_euler, cfl, stages);
        const double sd = static_cast<double>(stages);
        return cfl * dt_forward_euler * (sd * sd + sd - 2.0) / 4.0;
    }

    // 2. RKL Coefficients

    RKLCoeffs get_rkl1_coeffs(int j, int s)
    {
        RKLCoeffs c;
        const double sd = static_cast<double>(s);
        const double jd = static_cast<double>(j);
        const double w1 = 2.0 / (sd * (sd + 1.0));
        if (j == 1) {
            c.mu = 0.0;
            c.nu = 0.0;
            c.tilde_mu = w1;
            c.gamma = 0.0;
            return c;
        }

        // Meyer 2012 RKL1
        c.mu = (2.0 * jd - 1.0) / jd;
        c.nu = (1.0 - jd) / jd;
        c.tilde_mu = c.mu * w1;
        c.gamma = 0.0; // Not used in RKL1
        return c;
    }

    // Helper for Meyer 2014 RKL2 / RKL3 b_j
    static double b_j(int j)
    {
        if (j == 0 || j == 1) return 1.0 / 3.0;
        const double jd = static_cast<double>(j);
        return (jd * jd + jd - 2.0) / (2.0 * jd * (jd + 1.0));
    }

    RKLCoeffs get_rkl2_coeffs(int j, int s)
    {
        RKLCoeffs c;
        // w1 is the weighting factor for RKL2
        const double sd = static_cast<double>(s);
        const double jd = static_cast<double>(j);
        const double w1 = 4.0 / (sd * sd + sd - 2.0);

        if (j == 1) {
            c.mu = 0.0;
            c.nu = 0.0;
            c.tilde_mu = b_j(1) * w1;
            c.gamma = 0.0;
            return c;
        }

        double bj = b_j(j);
        double bj_minus_1 = b_j(j - 1);
        double bj_minus_2 = b_j(j - 2);

        c.mu = ((2.0 * jd - 1.0) / jd) * (bj / bj_minus_1);
        c.nu = ((1.0 - jd) / jd) * (bj / bj_minus_2);

        c.tilde_mu = c.mu * w1; // Meyer 2014 definition

        // gamma_j = -(1 - b_{j-1}) * tilde_mu_j
        c.gamma = - (1.0 - bj_minus_1) * c.tilde_mu;

        return c;
    }

    int compute_stages(RKLOrder order, double dt_hydro, double dt_diff, double cfl, int max_stages)
    {
        return order == RKLOrder::First
            ? compute_stages_rkl1(dt_hydro, dt_diff, cfl, max_stages)
            : compute_stages_rkl2(dt_hydro, dt_diff, cfl, max_stages);
    }

    int usable_max_stages(RKLOrder order, int max_stages)
    {
        return order == RKLOrder::First
            ? usable_max_stages_rkl1(max_stages)
            : usable_max_stages_rkl2(max_stages);
    }

    double stable_step(RKLOrder order, double dt_forward_euler, double cfl, int stages)
    {
        return order == RKLOrder::First
            ? stable_step_rkl1(dt_forward_euler, cfl, stages)
            : stable_step_rkl2(dt_forward_euler, cfl, stages);
    }

    RKLCoeffs get_rkl_coeffs(RKLOrder order, int stage, int stages)
    {
        return order == RKLOrder::First
            ? get_rkl1_coeffs(stage, stages)
            : get_rkl2_coeffs(stage, stages);
    }

    // 3. Global repair weights
    //
    // Global mass of a conservative composite operator (closed boundaries) obeys
    //     M_j = mu_j M_(j-1) + nu_j M_(j-2) + (1 - mu_j - nu_j) M_0 + delta_j,
    // with zero initial mass and zero global operator sum. Differentiating the final
    // stage with respect to a unit impulse delta_k yields the adjoint recurrence
    // w_s = 1, w_(s-1) = mu_s, w_j = mu_(j+1) w_(j+1) + nu_(j+2) w_(j+2);
    // w_j is the gain applied to a repair injected at stage j. Indices are 1-based
    // here and map to the returned vector as w_j -> result[j - 1].
    std::vector<double> repair_weights(RKLOrder order, int stages)
    {
        if (stages <= 0) {
            throw std::invalid_argument("DiffFunction::repair_weights: stages must be positive");
        }

        const std::size_t s = static_cast<std::size_t>(stages);
        std::vector<double> gains(s, 0.0);
        gains[s - 1] = 1.0; // w_s
        if (stages == 1) return gains; // documented special case: {1}

        gains[s - 2] = get_rkl_coeffs(order, stages, stages).mu; // w_(s-1) = mu_s
        for (int j = stages - 2; j >= 1; --j) {
            const double mu_next = get_rkl_coeffs(order, j + 1, stages).mu;
            const double nu_next2 = get_rkl_coeffs(order, j + 2, stages).nu;
            gains[static_cast<std::size_t>(j - 1)] =
                mu_next * gains[static_cast<std::size_t>(j)] +
                nu_next2 * gains[static_cast<std::size_t>(j + 1)];
        }
        return gains;
    }
}
