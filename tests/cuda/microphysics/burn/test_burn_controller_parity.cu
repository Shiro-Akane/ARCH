// Focused end-to-end burn-cell witness, including temperature recovery and the
// Strang-half-step controller. The full-program matrix remains authoritative
// for hydro, block reduction and persistence; this test localizes its first
// divergence without introducing another mathematical implementation.
#include "fixtures/config/burn_controller_input.h"
#include "cuda/microphysics/eos/owners/helm_eos_device_owner.h"
#include "cuda/microphysics/microphysics_api.h"
#include "numerics/burnsolver/ode/ode_bd.h"
#include "numerics/linalg/CsrMatrixView.h"
#include "numerics/linalg/DenseWrap.h"
#include "numerics/linalg/LinearEquilibration.h"
#include "physics/network/aprox13/NetAprox13.h"
#include "math/DenseLuCases.h"

#include <cuda_runtime.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Net = NetAprox13;
using Cell = arch::cuda::BurnPolicyCell;
using Workspace = arch::cuda::BurnOdeMatrixWorkspaceFor<Net::ODE_NEQ>;
struct Trace {
    Cell cell{};
    double prepared_temperature = 0.0;
};
struct BdStageFailureNet {
    static constexpr int NUM_SPECIES = 2, ODE_NEQ = 3;
    static constexpr bool SUPPORTS_NSE = false;
    static constexpr double ENERGY_CONVERSION = 0.0;
    ARCH_HOST_DEVICE static double aion(int) { return 1.0; }
    ARCH_HOST_DEVICE static double energy_weight(int) { return 0.0; }
    ARCH_HOST_DEVICE static void eval_rhs(
        const double* x, double, double, double* rhs, double& enuc)
    {
        rhs[0] = -x[0];
        rhs[1] = x[0];
        enuc = 0.0;
    }
    template <class Matrix>
    ARCH_HOST_DEVICE static void eval_jacobian(
        const double*, double, double, Matrix& matrix, double* energy)
    {
        matrix.set(1, 1, -1.0);
        matrix.set(2, 1, 1.0);
        energy[0] = 0.0;
        energy[1] = 0.0;
    }
    ARCH_HOST_DEVICE static void eval_temperature_derivative(
        const double*, double, double, double* rhs, double& energy)
    {
        rhs[0] = rhs[1] = 0.0;
        energy = 0.0;
    }
};

struct BdStageFailureEos {
    ARCH_HOST_DEVICE double get_eta(double, double, const double*) const { return 0.0; }
    ARCH_HOST_DEVICE double get_cv(double, double, const double*) const { return 1.0; }
    ARCH_HOST_DEVICE double get_eint_from_T(double, double t, const double*) const { return t; }
};

ARCH_HOST_DEVICE bool vector_equilibration_controls() {
    double scaled = -1.0;
    const double subnormal = std::numeric_limits<double>::denorm_min();
    // Matrix entries still reject underflow-to-zero, whereas vector entries
    // permit legitimate subnormal underflow to 0.0 while rejecting NaN/Inf.
    if (arch::linalg::equilibrated_value(subnormal, 4.0, scaled)) return false;
    if (!arch::linalg::equilibrated_vector_value(subnormal, 4.0, scaled) || scaled != 0.0)
        return false;
    if (arch::linalg::equilibrated_vector_value(
            std::numeric_limits<double>::quiet_NaN(), 4.0, scaled))
        return false;
    if (arch::linalg::equilibrated_vector_value(1.0, 0.0, scaled))
        return false;
    return true;
}

ARCH_HOST_DEVICE bool bd_nonfinite_stage_controls() {
    using BdSolver = Solver_BD<BdStageFailureNet, DenseMatrixData<3>, DenseLUSolver>;
    BurnConfigView cfg{};
    cfg.nuclearDensMin = 0.0;
    cfg.nuclearTempMin = 0.0;
    cfg.smallt = 1.0;
    cfg.smallx = 1.0e-30;
    cfg.odeconfig.rtol = 1.0e-4;
    cfg.odeconfig.atol = 1.0e-8;
    cfg.odeconfig.dt_safe_factor = 0.9;
    cfg.odeconfig.dt_fac_min = 0.1;
    cfg.odeconfig.dt_fac_max = 4.0;
    cfg.odeconfig.initial_dt_frac = 1.0;
    cfg.odeconfig.max_substeps = 16;
    const BdStageFailureEos eos{};
    for (int poison_solve = 0; poison_solve < 3; ++poison_solve) {
        double state[3]{0.75, 0.25, 100.0};
        DenseMatrixData<3> jacobian{}, system{};
        int pivots[3]{};
        BdSolver::Continuation ctx{};
        BdSolver::begin(ctx, state, 1.0, 0.01, cfg, 0.01);
        int solves_in_first_macro = 0;
        bool poisoned = false;
        for (int guard = 0; guard < 256; ++guard) {
            const auto req = BdSolver::advance(ctx, jacobian, system, state, eos, cfg);
            if (req == OdeLinearRequest::Complete) break;
            bool ok = true;
            if (req == OdeLinearRequest::Factorize) {
                ok = DenseLUSolver::factorize<3, 3>(system, pivots);
            } else {
                DenseLUSolver::solve_with_factors<3, 3>(system, pivots, ctx.b);
                if (!poisoned && solves_in_first_macro == poison_solve) {
                    ctx.b[0] = std::numeric_limits<double>::quiet_NaN();
                    poisoned = true;
                    // For stage 0/1/2 of k=0 (m=2), rejection must fire immediately
                    // on the poisoned solve without spinning higher extrapolation levels.
                }
                if (ctx.report.rejected_substeps == 0) ++solves_in_first_macro;
            }
            if (!BdSolver::complete_linear_solve(ctx, ok)) return false;
        }
        // k=0 has m=2: solve 0 is stage 0, solve 1 is stage 1, solve 2 is stage 2.
        // Immediate FinishMacro rejection prevents spinning all 7 extrapolation levels.
        if (!poisoned || !ctx.report.success() || ctx.report.rejected_substeps != 1
            || solves_in_first_macro != poison_solve + 1) {
            return false;
        }
    }
    return true;
}

__global__ void linear_kernel(bool* success) {
    *success = DenseLuCases::mixed_units() && DenseLuCases::failure_controls()
        && vector_equilibration_controls() && bd_nonfinite_stage_controls();
}

void check(cudaError_t result) {
    if (result != cudaSuccess) throw std::runtime_error(cudaGetErrorString(result));
}

template<class Eos>
ARCH_HOST_DEVICE void burn(Trace& trace, Workspace& workspace,
                           const Eos& eos, const BurnConfigView& config) {
    double prepared[Net::ODE_NEQ];
    for (int i = 0; i < Net::ODE_NEQ; ++i) prepared[i] = trace.cell.state[i];
    DriverBurn::prepare_burn_cell(trace.cell.fluid, prepared,
                                 Net::NUM_SPECIES, eos, config);
    trace.prepared_temperature = prepared[Net::NUM_SPECIES];
    arch::cuda::execute_burn_policy_cell<Net, Solver_BD>(
        trace.cell, workspace, eos, config);
}

__global__ void burn_kernel(Trace* traces, Workspace* workspaces,
                            HelmEosView eos, BurnConfigView config) {
    const int lane = threadIdx.x;
    if (lane < 2) burn(traces[lane], workspaces[lane], eos, config);
}

void print(int step, int half, const char* lane, const Trace& trace,
           const HelmEos& host_eos) {
    const auto& c = trace.cell;
    std::cout << step << ',' << half << ',' << lane << ',' << c.burn_dt << ','
              << trace.prepared_temperature << ',' << c.state[Net::NUM_SPECIES]
              << ',' << c.eint_old << ',' << c.eint_new << ',' << c.enuc_rate
              << ',' << c.limiter_candidate << ','
              << host_eos.get_eint_from_T(c.fluid.rho,
                     c.state[Net::NUM_SPECIES], c.state) << ','
              << c.ode.success() << '\n';
}

}

int main() {
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count == 0) return 77;
    try {
        const std::string root = ARCH_SOURCE_DIR;
        auto cfg = burn_controller_fixture::load(root);
        if (cfg.numerics.tstep_change_factor != 2.0)
            throw std::runtime_error("canonical BD timestep progression changed");
        const auto config = make_burn_config_view(cfg.physics.burn);
        SpeciesManager species;
        Net::RegisterSpecies(species);
        HelmEos eos(root + "/" + cfg.physics.eos_table_path, &species);
        arch::cuda::HelmEosDeviceOwner owner(eos, nullptr);
        Trace cpu{}, gpu{};
        cpu.cell.fluid.rho = cfg.Get<double>("rho0", 1.0e7);
        std::vector<double> fractions;
        Net::SetupInitialFractions(cfg, species, fractions);
        for (int i = 0; i < Net::NUM_SPECIES; ++i)
            cpu.cell.state[i] = fractions[i];
        cpu.cell.state[Net::NUM_SPECIES] = cfg.Get<double>("temperature0", 3.0e9);
        cpu.cell.fluid.eng = cpu.cell.fluid.rho * eos.get_eint_from_T(
            cpu.cell.fluid.rho, cpu.cell.state[Net::NUM_SPECIES], cpu.cell.state);
        gpu = cpu;
        Workspace host_workspace{};
        Trace* device = nullptr;
        Workspace* workspaces = nullptr;
        check(cudaMalloc(&device, 2 * sizeof(Trace)));
        check(cudaMalloc(&workspaces, 2 * sizeof(Workspace)));
        bool* device_linear = nullptr;
        check(cudaMalloc(&device_linear, sizeof(bool)));
        linear_kernel<<<1, 1>>>(device_linear);
        check(cudaGetLastError());
        bool success = false;
        check(cudaMemcpy(&success, device_linear, sizeof(bool), cudaMemcpyDeviceToHost));
        check(cudaFree(device_linear));
        success = success && DenseLuCases::mixed_units() && DenseLuCases::failure_controls()
            && vector_equilibration_controls() && bd_nonfinite_stage_controls();
        std::cout << std::setprecision(17)
                  << "step,half,lane,burn_dt,T_in,T_out,e_old,e_new,enuc,limiter,host_e_at_output,success\n";
        for (int step = 1; step <= 10; ++step) {
            double cpu_min = DriverBurn::INACTIVE_LIMITER_CANDIDATE;
            double gpu_min = cpu_min;
            for (int half = 0; half < 2; ++half) {
                // The canonical ten-step case doubles its initial timestep.
                cpu.cell.burn_dt = std::ldexp(cfg.numerics.dt_init, step - 2);
                gpu.cell.burn_dt = cpu.cell.burn_dt;
                Trace lanes[2]{gpu, cpu}; // lane 1: independent same-input replay
                check(cudaMemcpy(device, lanes, sizeof(lanes), cudaMemcpyHostToDevice));
                burn(cpu, host_workspace, eos, config);
                burn_kernel<<<1, 2>>>(device, workspaces, owner.view(), config);
                check(cudaGetLastError());
                check(cudaMemcpy(lanes, device, sizeof(lanes), cudaMemcpyDeviceToHost));
                gpu = lanes[0];
                print(step, half, "cpu", cpu, eos);
                print(step, half, "gpu", gpu, eos);
                print(step, half, "gpu_cpu_input", lanes[1], eos);
                success = success && cpu.cell.ode.success() && gpu.cell.ode.success()
                    && lanes[1].cell.ode.success();
                cpu_min = DriverBurn::combine_burn_minimum(cpu_min, cpu.cell.limiter_candidate);
                gpu_min = DriverBurn::combine_burn_minimum(gpu_min, gpu.cell.limiter_candidate);
            }
            const double relative = std::abs(cpu_min - gpu_min) / std::abs(cpu_min);
            std::cout << "minimum," << step << ',' << cpu_min << ',' << gpu_min
                      << ',' << relative << '\n';
            success = success && relative <= 2.0e-8;
        }
        check(cudaFree(workspaces));
        check(cudaFree(device));
        return success ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
