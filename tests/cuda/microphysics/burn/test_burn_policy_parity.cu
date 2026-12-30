/**
 * @file test_burn_policy_parity.cu
 * @brief Exercise built-in burn policies on CPU and CUDA.
 *
 * Compare selected network/ODE routes and verify controller status, EOS
 * ownership, workspace layout and the handoff to shared burn mathematics.
 */
#include "cuda/microphysics/eos/owners/helm_eos_device_owner.h"
#include "cuda/microphysics/microphysics_api.h"
#include "core/files/FileFingerprint.h"
#include "driver/stages/DriverBurn.h"
#include "numerics/burnsolver/Networks.h"
#include "numerics/burnsolver/ode/ode_bd.h"
#include "numerics/burnsolver/ode/ode_be-nr.h"
#include "numerics/burnsolver/ode/ode_ros4.h"
#include "physics/eos/HelmEos.h"
#include "fixtures/burn/BurnMainlineReference.h"

#include <cuda_runtime.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace {
constexpr double kRho = 1.0e6;
constexpr double kDt = 1.0e-16;
int numerical_mismatches = 0;

struct RouteAuthority {
    const char* name;
    std::array<double, BurnLimits::MAX_ODE_NEQ> state_budgets;
    double old_eint_budget;
    double new_eint_budget;
};

template<class... Values>
constexpr std::array<double, BurnLimits::MAX_ODE_NEQ>
make_state_budgets(Values... values)
{
    static_assert(sizeof...(values) <= BurnLimits::MAX_ODE_NEQ);
    return {static_cast<double>(values)...};
}

constexpr RouteAuthority kAuthorities[]{
    {"aprox13.be_nr",
        make_state_budgets(), 1.1e-15, 6.0e-15},
    {"aprox13.bd",
        make_state_budgets(), 1.1e-15, 1.7e-14},
    {"aprox13.ros4",
        make_state_budgets(), 1.1e-15, 1.6e-14},
    {"aprox19.be_nr",
        make_state_budgets(
            1.20e-14, 1.33e-16, 1.96e-16, 2.56e-16, 3.21e-16,
            3.91e-16, 4.43e-16, 5.12e-16, 5.73e-16, 6.42e-16,
            7.03e-16, 7.81e-16, 8.33e-16, 8.85e-16, 9.72e-16,
            1.02e-15, 1.09e-15, 1.15e-15, 1.23e-15, 0.0),
        3.9e-15, 1.6e-14},
    {"aprox19.bd",
        make_state_budgets(
            1.09e-14, 1.37e-16, 1.74e-16, 2.35e-16, 2.95e-16,
            3.47e-16, 4.17e-16, 4.69e-16, 5.21e-16, 5.90e-16,
            6.42e-16, 6.94e-16, 7.46e-16, 8.33e-16, 8.85e-16,
            9.37e-16, 9.89e-16, 1.04e-15, 1.11e-15, 0.0),
        3.9e-15, 2.4e-14},
    {"aprox19.ros4",
        make_state_budgets(
            1.53e-14, 1.70e-16, 2.45e-16, 3.26e-16, 4.00e-16,
            4.87e-16, 5.65e-16, 6.52e-16, 7.20e-16, 8.00e-16,
            8.86e-16, 9.73e-16, 1.05e-15, 1.13e-15, 1.20e-15,
            1.31e-15, 1.38e-15, 1.45e-15, 1.53e-15, 0.0),
        3.9e-15, 1.43e-14},
    {"aprox21.be_nr",
        make_state_budgets(
            5.28e-14, 4.28e-16, 6.90e-16, 9.16e-16, 1.15e-15,
            1.38e-15, 1.61e-15, 1.84e-15, 2.07e-15, 2.30e-15,
            2.53e-15, 2.76e-15, 2.99e-15, 3.21e-15, 3.44e-15,
            3.67e-15, 3.89e-15, 4.13e-15, 4.36e-15, 4.60e-15,
            4.83e-15, 0.0),
        1.2e-15, 6.2e-14},
    {"aprox21.bd",
        make_state_budgets(
            5.26e-15, 1.89e-16, 6.51e-17, 8.68e-17, 1.09e-16,
            1.31e-16, 1.52e-16, 1.74e-16, 2.00e-16, 2.17e-16,
            2.35e-16, 2.61e-16, 2.87e-16, 3.04e-16, 3.30e-16,
            3.47e-16, 3.47e-16, 3.99e-16, 4.17e-16, 4.34e-16,
            4.52e-16, 0.0),
        1.2e-15, 1.7e-14},
    {"aprox21.ros4",
        make_state_budgets(
            9.08e-14, 8.94e-16, 1.18e-15, 1.58e-15, 1.97e-15,
            2.37e-15, 2.76e-15, 3.16e-15, 3.55e-15, 3.94e-15,
            4.33e-15, 4.73e-15, 5.12e-15, 5.52e-15, 5.92e-15,
            6.32e-15, 6.74e-15, 7.10e-15, 7.48e-15, 7.88e-15,
            8.28e-15, 0.0),
        1.2e-15, 9.1e-14},
    {"iso7.be_nr",
        make_state_budgets(), 5.7e-15, 8.0e-15},
    {"iso7.bd",
        make_state_budgets(), 5.7e-15, 1.5e-14},
    {"iso7.ros4",
        make_state_budgets(), 5.7e-15, 1.55e-14},
};

void cuda_check(cudaError_t error, const char* operation)
{
    if (error != cudaSuccess)
        throw std::runtime_error(std::string(operation) + ": "
                                 + cudaGetErrorString(error));
}
void require_close(double actual, double expected, double relative,
                   const std::string& label)
{
    if (std::isnan(expected)) {
        if (!std::isnan(actual)) {
            std::cerr << label << " NaN mismatch\n";
            ++numerical_mismatches;
        }
        return;
    }
    if (std::isnan(actual)) {
        std::cerr << label << " unexpected NaN\n";
        ++numerical_mismatches;
        return;
    }
    if (std::isinf(expected) || std::isinf(actual)) {
        if (std::bit_cast<std::uint64_t>(actual)
            != std::bit_cast<std::uint64_t>(expected))
        {
            std::cerr << label << " infinity mismatch\n";
            ++numerical_mismatches;
        }
        return;
    }
    if (expected == 0.0 && actual == 0.0) {
        if (std::signbit(actual) != std::signbit(expected))
        {
            std::cerr << label << " signed-zero mismatch\n";
            ++numerical_mismatches;
        }
        return;
    }
    const double error = std::abs(actual - expected)
        / std::max(1.0, std::abs(expected));
    if (error > relative) {
        std::cerr << label << " expected=" << std::hexfloat << expected
                  << " actual=" << actual << std::defaultfloat
                  << " relative=" << error << '\n';
        ++numerical_mismatches;
    }
}

using BurnMainlineReference::make_config;
using BurnMainlineReference::make_state;

template<class Net, template<class, class, class> class Solver,
         int MatrixExtent = BurnLimits::MAX_ODE_NEQ>
__global__ void policy_kernel(arch::cuda::BurnPolicyCell* result,
                              arch::cuda::BurnOdeMatrixWorkspaceFor<MatrixExtent>* workspace,
                              HelmEosView eos, BurnConfigView config)
{
    if (threadIdx.x == 0 && blockIdx.x == 0)
        arch::cuda::execute_ode_policy<Net, Solver>(
            *result, *workspace, eos, config);
}

template<class Net, template<class, class, class> class Solver>
void check_route(const RouteAuthority& authority, int variant,
                 const HelmEos& eos, HelmEosView device_eos,
                 cudaStream_t stream)
{
    BurnConfig config = make_config();
    auto initial = make_state<Net>(variant);
    auto host = initial;
    double host_dt = kDt;
    const double host_old_eint = eos.get_eint_from_T(
        kRho, host[Net::ODE_NEQ - 1], host.data());
    const bool host_success =
        Solver<Net, DenseMatrixData<Net::ODE_NEQ>, DenseLUSolver>::integrate(
        host.data(), kRho, kDt, eos, config, host_dt);
    const double host_new_eint = eos.get_eint_from_T(
        kRho, host[Net::ODE_NEQ - 1], host.data());
    if (!host_success)
        throw std::runtime_error(std::string(authority.name)
                                 + " host reference integration failed");
    int changed = 0;
    for (int i = 0; i < Net::ODE_NEQ; ++i)
        changed += std::bit_cast<std::uint64_t>(host[i])
                != std::bit_cast<std::uint64_t>(initial[i]);
    // Bit-change counts depend on compiler rounding, not on physical accuracy.
    // The separate burn_mainline_reference CTest checks the longer independent
    // time-integration endpoints. This test owns strict short-step BACKEND
    // parity, not scientific accuracy against an approximate main snapshot.
    if (changed == 0)
        throw std::runtime_error(std::string(authority.name)
                                 + " is not a discriminating route fixture");

    arch::cuda::BurnPolicyCell result{};
    result.fluid.rho = kRho;
    std::copy(initial.begin(), initial.end(), result.state);
    result.burn_dt = kDt;
    arch::cuda::BurnPolicyCell* device = nullptr;
    arch::cuda::BurnOdeMatrixWorkspace* device_workspace = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(result)), "cudaMalloc route result");
    cuda_check(cudaMalloc(&device_workspace, sizeof(*device_workspace)),
               "cudaMalloc route workspace");
    if (!arch::cuda::burn_ode_workspace_preflight(
            device_workspace, 1, 1))
        throw std::runtime_error("route workspace preflight failed");
    cudaPointerAttributes workspace_attributes{};
    cuda_check(cudaPointerGetAttributes(&workspace_attributes, device_workspace),
               "inspect route workspace allocation");
    if (workspace_attributes.type != cudaMemoryTypeDevice)
        throw std::runtime_error("route workspace is not device-global storage");
    cuda_check(cudaMemcpyAsync(device, &result, sizeof(result),
                               cudaMemcpyHostToDevice, stream), "upload route result");
    policy_kernel<Net, Solver><<<1, 1, 0, stream>>>(
        device, device_workspace, device_eos, make_burn_config_view(config));
    cuda_check(cudaGetLastError(), "launch route kernel");
    cuda_check(cudaMemcpyAsync(&result, device, sizeof(result),
                               cudaMemcpyDeviceToHost, stream), "download route result");
    cuda_check(cudaStreamSynchronize(stream), "synchronize route kernel");
    cuda_check(cudaFree(device_workspace), "cudaFree route workspace");
    cuda_check(cudaFree(device), "cudaFree route result");

    if (!result.ode.success() || result.ode.status != BurnOdeStatus::OdeSuccess
        || result.ode.attempted_substeps != 1 || result.ode.nse_attempts != 0
        || result.ode.nse_failures != 0)
        throw std::runtime_error(std::string(authority.name)
                                 + " status/retry identity mismatch");
    for (int i = 0; i < Net::ODE_NEQ; ++i)
        require_close(result.state[i], host[i], authority.state_budgets[i],
                      std::string(authority.name) + ".state." + std::to_string(i));
    require_close(result.dt_recommended, host_dt, 0.0,
                  std::string(authority.name) + ".dt");
    require_close(result.eint_old, host_old_eint, authority.old_eint_budget,
                  std::string(authority.name) + ".eint_old");
    require_close(result.eint_new, host_new_eint, authority.new_eint_budget,
                  std::string(authority.name) + ".eint_new");
}

template<class Net>
void check_network(int offset, int variant, const HelmEos& eos,
                   HelmEosView device_eos, cudaStream_t stream)
{
    check_route<Net, Solver_BE_NR>(kAuthorities[offset], variant, eos, device_eos, stream);
    check_route<Net, Solver_BD>(kAuthorities[offset + 1], variant, eos, device_eos, stream);
    check_route<Net, Solver_ROS4>(kAuthorities[offset + 2], variant, eos, device_eos, stream);
}

struct LeafEos {
    ARCH_INLINE double get_temperature(double, double eint, const double* x) const
    { return eint / (10.0 + x[0]); }
    ARCH_INLINE double get_eint_from_T(double, double temperature, const double* x) const
    { return temperature * (10.0 + x[0]); }
};

struct LeafNet { static constexpr int NUM_SPECIES = 2; static constexpr int ODE_NEQ = 3; };

struct StatusEos {
    ARCH_INLINE double get_eint_from_T(double, double temperature, const double*) const
    { return temperature; }
    ARCH_INLINE double get_cv(double, double, const double*) const { return 1.0; }
    ARCH_INLINE double get_eta(double, double, const double*) const { return 0.0; }
};

struct NseRejectNet {
    static constexpr int NUM_SPECIES = 1;
    static constexpr int ODE_NEQ = 2;
    static constexpr bool SUPPORTS_NSE = true;
    static constexpr double ENERGY_CONVERSION = 1.0;
    ARCH_INLINE static constexpr double aion(int) { return 1.0; }
    ARCH_INLINE static constexpr double zion(int) { return 0.5; }
    ARCH_INLINE static constexpr double binding_energy(int) { return 0.0; }
    ARCH_INLINE static constexpr double spin_weight(int) { return 0.0; }
    ARCH_INLINE static constexpr double energy_weight(int) { return 0.0; }
    ARCH_INLINE static void eval_rhs(
        const double*, double, double, double* rhs, double& enuc)
    {
        rhs[0] = 0.0;
        enuc = 0.0;
    }
    template<class Matrix>
    ARCH_INLINE static void eval_jacobian(
        const double*, double, double, Matrix&, double* denuc)
    { denuc[0] = 0.0; }
    ARCH_INLINE static void eval_temperature_derivative(
        const double*, double, double, double* rhs, double& denuc)
    {
        rhs[0] = 0.0;
        denuc = 0.0;
    }
};

struct RejectingNet : NseRejectNet {
    ARCH_INLINE static void eval_rhs(
        const double*, double, double, double* rhs, double& enuc)
    {
        rhs[0] = std::numeric_limits<double>::quiet_NaN();
        enuc = 0.0;
    }
};

struct NseAcceptNet : NseRejectNet {
    ARCH_INLINE static constexpr double spin_weight(int) { return 1.0; }
};

template<class Net, class MatrixType, class>
struct RhoSensitiveSolver {
    template<class Eos>
    ARCH_INLINE static BurnOdeReport integrate_report(
        double* state, double rho, double, const Eos& eos,
        const BurnConfigView&, OdeMatrixWorkspace<MatrixType>& workspace,
        double& dt_rec, const Net& = {})
    {
        // This scripted test solver prescribes a thermodynamic endpoint, not
        // a reaction RHS. Report its prescribed energy explicitly so the
        // driver oracle keeps testing the same signed energy/limiter values.
        const double initial_energy = eos.get_eint_from_T(rho, state[Net::NUM_SPECIES], state);
        state[0] -= 0.125;
        state[1] += 0.125;
        state[2] *= rho < 3.0 ? 1.25 : 0.75;
        dt_rec = rho < 3.0 ? 0.125 : 0.25;
        workspace.jacobian.data[0][0] = rho;
        workspace.system.data[0][0] = dt_rec;
        BurnOdeReport report{};
        report.status = BurnOdeStatus::OdeSuccess;
        report.attempted_substeps = 1;
        report.dt_recommended = dt_rec;
        report.energy_change = eos.get_eint_from_T(rho, state[Net::NUM_SPECIES], state) - initial_energy;
        return report;
    }
};

__global__ void driver_leaf_kernel(
    arch::cuda::BurnPolicyCell* cells,
    arch::cuda::BurnOdeMatrixWorkspace* workspaces,
    int count, bool alias_workspaces, BurnConfigView config)
{
    const int cell = blockIdx.x * blockDim.x + threadIdx.x;
    if (cell < count)
        arch::cuda::execute_burn_policy_cell<LeafNet, RhoSensitiveSolver>(
            cells[cell], workspaces[alias_workspaces ? 0 : cell],
            LeafEos{}, config);
}

arch::cuda::BurnPolicyCell leaf_cell(double rho, double temperature,
                                     double mx, double my, double mz)
{
    arch::cuda::BurnPolicyCell cell{};
    cell.fluid = {rho, mx, my, mz, 0.0};
    cell.state[0] = 0.75;
    cell.state[1] = 0.25;
    const double kinetic = 0.5 * (mx * mx + my * my + mz * mz) / rho;
    cell.fluid.eng = rho * temperature * 10.75 + kinetic;
    cell.burn_dt = 2.0;
    cell.enuc_rate = 1234.5;
    return cell;
}

void check_driver_leaves(cudaStream_t stream, bool alias_workspaces = false)
{
    BurnConfig config = make_config();
    config.nuclearTempMin = 1.0;
    config.nuclearDensMin = 1.0;
    config.smallx = 1.0e-20;
    constexpr int count = 9;
    std::array<arch::cuda::BurnPolicyCell, count> cells{
        leaf_cell(0.5, 2.0, 0.0, 0.0, 0.0),
        leaf_cell(1.5, 0.5, 0.3, -0.2, 0.1),
        leaf_cell(2.0, 2.0, 1.5, -0.5, 0.25),
        leaf_cell(4.0, 2.0, -2.0, 0.75, -0.5),
        leaf_cell(2.0, 2.0, 0.0, 0.0, 0.0),
        leaf_cell(2.0, 2.0, 0.0, 0.0, 0.0),
        leaf_cell(2.0, 2.0, 0.0, 0.0, 0.0),
        leaf_cell(2.0, 2.0, 0.0, 0.0, 0.0),
        leaf_cell(2.0, 2.0, 0.0, 0.0, 0.0)};
    cells[4].state[0] = 0.4;
    cells[4].state[1] = 0.5;
    cells[5].state[0] = -128.0 * std::numeric_limits<double>::epsilon();
    cells[5].state[1] = 1.0 - cells[5].state[0];
    cells[6].state[0] = -10.0 * config.smallx;
    cells[6].state[1] = 1.0 - cells[6].state[0];
    cells[7].state[0] = 0.5;
    cells[7].state[1] = (1.0 + 1.0e-6) - cells[7].state[0];
    cells[8].state[0] = 0.5;
    cells[8].state[1] = std::nextafter(
        1.0 + 1.0e-6, std::numeric_limits<double>::infinity())
        - cells[8].state[0];

    arch::cuda::BurnPolicyCell* device = nullptr;
    arch::cuda::BurnOdeMatrixWorkspace* device_workspaces = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(cells)), "cudaMalloc driver leaves");
    cuda_check(cudaMalloc(&device_workspaces,
                          count * sizeof(*device_workspaces)),
               "cudaMalloc driver leaf workspaces");
    cuda_check(cudaMemsetAsync(device_workspaces, 0,
                               count * sizeof(*device_workspaces), stream),
               "clear driver leaf workspaces");
    cuda_check(cudaMemcpyAsync(device, cells.data(), sizeof(cells),
                               cudaMemcpyHostToDevice, stream), "upload driver leaves");
    driver_leaf_kernel<<<1, 32, 0, stream>>>(
        device, device_workspaces, count, alias_workspaces,
        make_burn_config_view(config));
    cuda_check(cudaGetLastError(), "launch driver leaf kernel");
    std::array<arch::cuda::BurnOdeMatrixWorkspace, count> workspaces{};
    cuda_check(cudaMemcpyAsync(cells.data(), device, sizeof(cells),
                               cudaMemcpyDeviceToHost, stream), "download driver leaves");
    cuda_check(cudaMemcpyAsync(workspaces.data(), device_workspaces,
                               sizeof(workspaces), cudaMemcpyDeviceToHost, stream),
               "download driver leaf workspaces");
    cuda_check(cudaStreamSynchronize(stream), "synchronize driver leaves");
    cuda_check(cudaFree(device_workspaces), "cudaFree driver leaf workspaces");
    cuda_check(cudaFree(device), "cudaFree driver leaves");

    using D = DriverBurn::BurnCellDisposition;
    const D expected[]{D::BelowDensity, D::BelowTemperature, D::Ready, D::Ready,
                       D::InvalidComposition, D::InvalidComposition, D::Ready,
                       D::Ready, D::InvalidComposition};
    for (int i = 0; i < count; ++i) {
        if (cells[i].disposition != expected[i])
            throw std::runtime_error("DriverBurn disposition mismatch");
        if ((i == 2 || i == 3 || i == 6 || i == 7)
            != cells[i].interior_effect.interior_written)
            throw std::runtime_error("burn interior-written seam mismatch");
        if (i != 2 && i != 3 && i != 6 && i != 7
            && cells[i].enuc_rate != 0.0)
            throw std::runtime_error("skipped/invalid ENUC was not cleared");
        const bool active = i == 2 || i == 3 || i == 6 || i == 7;
        const double workspace_rho = workspaces[i].jacobian.data[0][0];
        if ((active && workspace_rho != cells[i].fluid.rho)
            || (!active && workspace_rho != 0.0))
            throw std::runtime_error("caller workspace binding/alias contract drifted");
    }
    require_close(cells[2].fluid.eng, std::bit_cast<double>(0x404ae20000000000ULL), 0.0,
                  "positive handoff energy");
    require_close(cells[2].enuc_rate, std::bit_cast<double>(0x4004400000000000ULL), 0.0,
                  "positive signed ENUC");
    require_close(cells[3].fluid.eng, std::bit_cast<double>(0x4050168000000000ULL), 0.0,
                  "negative handoff energy");
    require_close(cells[3].enuc_rate, std::bit_cast<double>(0xc006400000000000ULL), 0.0,
                  "negative signed ENUC");
    require_close(std::min(cells[2].limiter_candidate, cells[3].limiter_candidate),
                  std::bit_cast<double>(0x4006ebdd7baf75efULL), 0.0,
                  "global limiter candidate");

    config.use_burn = false;
    for (auto& cell : cells) {
        cell.enuc_rate = 99.0;
        cell.interior_effect.interior_written = true;
    }
    cuda_check(cudaMalloc(&device, sizeof(cells)), "cudaMalloc disabled leaves");
    cuda_check(cudaMalloc(&device_workspaces,
                          count * sizeof(*device_workspaces)),
               "cudaMalloc disabled leaf workspaces");
    cuda_check(cudaMemcpyAsync(device, cells.data(), sizeof(cells),
                               cudaMemcpyHostToDevice, stream), "upload disabled leaves");
    driver_leaf_kernel<<<1, 32, 0, stream>>>(
        device, device_workspaces, count, false, make_burn_config_view(config));
    cuda_check(cudaGetLastError(), "launch disabled driver leaves");
    cuda_check(cudaMemcpyAsync(cells.data(), device, sizeof(cells),
                               cudaMemcpyDeviceToHost, stream), "download disabled leaves");
    cuda_check(cudaStreamSynchronize(stream), "sync disabled driver leaves");
    cuda_check(cudaFree(device_workspaces), "cudaFree disabled leaf workspaces");
    cuda_check(cudaFree(device), "cudaFree disabled leaves");
    for (const auto& cell : cells)
        if (cell.enuc_rate != 0.0 || cell.interior_effect.interior_written)
            throw std::runtime_error("whole-stage disabled ENUC clear drifted");
}

struct HandoffEos {
    ARCH_INLINE double get_eint_from_T(double, double temperature,
                                       const double*) const
    { return temperature; }
};

__global__ void handoff_threshold_kernel(
    DriverBurn::BurnEnergyHandoff* output, BurnConfigView config)
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;
    FluidVector fluid{1.0, 0.0, 0.0, 0.0, 0.0};
    double state[BurnLimits::MAX_ODE_NEQ]{};
    state[0] = 1.0;
    state[1] = 5.0e-21;
    output[0] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, 4.0e-21, 0.0, 1.0,
        HandoffEos{}, config, 5.0e-21 - 4.0e-21);
    state[1] = 1.0;
    output[1] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, 0.0, 0.0, 1.0e31,
        HandoffEos{}, config, 1.0);
    state[1] = 0x1p80;
    output[2] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, state[1], 0.0, 0.5, HandoffEos{}, config, 1.0);
    output[3] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, state[1], 0.0, 0.5, HandoffEos{}, config, -1.0);
    output[4] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, state[1], 0.0, 0.5, HandoffEos{}, config,
        std::numeric_limits<double>::infinity());
    state[1] = 4.0e-21;
    output[5] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, 5.0e-21, 0.0, 1.0,
        HandoffEos{}, config, 4.0e-21 - 5.0e-21);
    state[1] = 11.0e17;
    output[6] = DriverBurn::compute_burn_energy_handoff(
        fluid, state, 1, 1.0e17, 0.0, 1.0e-8,
        HandoffEos{}, config, 10.0e17);
}

void check_handoff_thresholds(cudaStream_t stream)
{
    BurnConfig config = make_config();
    config.enucDtFactor = 0.2;
    std::array<DriverBurn::BurnEnergyHandoff, 7> values{};
    DriverBurn::BurnEnergyHandoff* device = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(values)), "cudaMalloc handoff thresholds");
    handoff_threshold_kernel<<<1, 1, 0, stream>>>(
        device, make_burn_config_view(config));
    cuda_check(cudaGetLastError(), "launch handoff thresholds");
    cuda_check(cudaMemcpyAsync(values.data(), device, sizeof(values),
                               cudaMemcpyDeviceToHost, stream), "download handoff thresholds");
    cuda_check(cudaStreamSynchronize(stream), "sync handoff thresholds");
    cuda_check(cudaFree(device), "cudaFree handoff thresholds");

    if (!values[2].valid || !values[3].valid || values[4].valid
        || values[2].new_internal_energy != 0x1p80
        || values[3].new_internal_energy != 0x1p80
        || values[2].enuc_rate != 2.0 || values[3].enuc_rate != -2.0
        || values[2].limiter_candidate != config.enucDtFactor * 0x1p79
        || values[3].limiter_candidate != values[2].limiter_candidate)
        throw std::runtime_error("accepted sub-ULP source energy was lost or invalid heat accepted");

    const double frozen_delta = std::abs(5.0e-21 - 4.0e-21);
    const double expected_floor_limiter = config.enucDtFactor / (frozen_delta / 4.0e-21);
    require_close(values[0].limiter_candidate, expected_floor_limiter, 0.0,
                  "ENUC uses symmetric lower positive internal energy");
    require_close(values[5].limiter_candidate, expected_floor_limiter, 0.0,
                  "ENUC endothermic and exothermic symmetry");
    require_close(values[6].limiter_candidate, 0.02 * 1.0e-8, 1.0e-15,
                  "ENUC strong exothermic release does not saturate");
    if (values[1].limiter_candidate
        != config.enucDtFactor * 1.0e31)
        throw std::runtime_error("ENUC small source was silently disabled");
}

template<template<class, class, class> class Solver>
__global__ void status_kernel(arch::cuda::BurnPolicyCell* cells,
                              arch::cuda::BurnOdeMatrixWorkspace* workspaces,
                              BurnConfigView config)
{
    if (threadIdx.x != 0 || blockIdx.x != 0) return;

    config.use_nse = true;
    config.nseTempThreshold = 1.0;
    config.nseDensThreshold = 1.0;
    config.nuclearTempMin = 1.0;
    config.nuclearDensMin = 1.0;
    config.smallt = 0.5;
    config.odeconfig.initial_dt_frac = 1.0;
    arch::cuda::execute_ode_policy<NseRejectNet, Solver>(
        cells[0], workspaces[0], StatusEos{}, config);

    config.use_nse = false;
    config.odeconfig.max_substeps = 0;
    arch::cuda::execute_ode_policy<NseRejectNet, Solver>(
        cells[1], workspaces[1], StatusEos{}, config);

    config.odeconfig.max_substeps = 10;
    arch::cuda::execute_ode_policy<RejectingNet, Solver>(
        cells[2], workspaces[2], StatusEos{}, config);

    config.use_nse = true;
    arch::cuda::execute_ode_policy<NseAcceptNet, Solver>(
        cells[3], workspaces[3], StatusEos{}, config);

    arch::cuda::execute_ode_policy<RejectingNet, Solver>(
        cells[4], workspaces[4], StatusEos{}, config);

    config.use_nse = false;
    arch::cuda::execute_ode_policy<RejectingNet, Solver>(
        cells[5], workspaces[5], StatusEos{}, config);
    config.use_nse = true;
    arch::cuda::execute_ode_policy<RejectingNet, Solver>(
        cells[6], workspaces[6], StatusEos{}, config);
}

template<template<class, class, class> class Solver,
         std::uint64_t ExpectedRetryNseAttempts>
void check_status_contract(const char* solver_name, cudaStream_t stream)
{
    BurnConfig config = make_config();
    std::array<arch::cuda::BurnPolicyCell, 7> cells{};
    for (auto& cell : cells) {
        cell.fluid.rho = 2.0;
        cell.state[0] = 1.0;
        cell.state[1] = 2.0;
        cell.burn_dt = kDt;
    }
    // Four rejected quarter-steps reach a genuinely unrepresentable increment.
    // A merely small physical interval must instead exhaust its work budget.
    cells[2].burn_dt = 64.0 * std::numeric_limits<double>::denorm_min();
    cells[4].burn_dt = cells[2].burn_dt;
    cells[5].burn_dt = 1.0e-20;
    cells[6].burn_dt = 1.0e-20;

    arch::cuda::BurnPolicyCell* device = nullptr;
    arch::cuda::BurnOdeMatrixWorkspace* device_workspaces = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(cells)), "cudaMalloc status contract");
    cuda_check(cudaMalloc(&device_workspaces,
                          cells.size() * sizeof(*device_workspaces)),
               "cudaMalloc status workspaces");
    cuda_check(cudaMemcpyAsync(device, cells.data(), sizeof(cells),
                               cudaMemcpyHostToDevice, stream), "upload status contract");
    status_kernel<Solver><<<1, 1, 0, stream>>>(
        device, device_workspaces, make_burn_config_view(config));
    cuda_check(cudaGetLastError(), "launch status contract");
    cuda_check(cudaMemcpyAsync(cells.data(), device, sizeof(cells),
                               cudaMemcpyDeviceToHost, stream), "download status contract");
    cuda_check(cudaStreamSynchronize(stream), "sync status contract");
    cuda_check(cudaFree(device_workspaces), "cudaFree status workspaces");
    cuda_check(cudaFree(device), "cudaFree status contract");

    if (cells[0].ode.status != BurnOdeStatus::OdeSuccess
        || cells[0].ode.nse_attempts != 1 || cells[0].ode.nse_failures != 1
        || cells[0].ode.attempted_substeps != 1
        || cells[0].ode.rejected_substeps != 0 || !cells[0].ode.success())
        throw std::runtime_error(std::string(solver_name)
                                 + " failed-NSE continuation status drifted");
    if (cells[1].ode.status != BurnOdeStatus::MaxSubsteps
        || cells[1].ode.attempted_substeps != 1
        || cells[1].ode.rejected_substeps != 0
        || cells[1].ode.nse_attempts != 0 || cells[1].ode.nse_failures != 0
        || cells[1].ode.success())
        throw std::runtime_error(std::string(solver_name)
                                 + " max-substeps status drifted");
    if (cells[2].ode.status != BurnOdeStatus::Stalled
        || cells[2].ode.attempted_substeps != 4
        || cells[2].ode.rejected_substeps != 4
        || cells[2].ode.nse_attempts != 0 || cells[2].ode.nse_failures != 0
        || cells[2].ode.success())
        throw std::runtime_error(std::string(solver_name)
                                 + " stall/retry status drifted");
    if (cells[3].ode.status != BurnOdeStatus::NseSuccess
        || cells[3].ode.nse_attempts != 1 || cells[3].ode.nse_failures != 0
        || cells[3].ode.attempted_substeps != 0
        || cells[3].ode.rejected_substeps != 0 || !cells[3].ode.success())
        throw std::runtime_error(std::string(solver_name)
                                 + " NSE-success status drifted");
    if (cells[4].ode.status != BurnOdeStatus::Stalled
        || cells[4].ode.attempted_substeps != 4
        || cells[4].ode.rejected_substeps != 4
        || cells[4].ode.nse_attempts != ExpectedRetryNseAttempts
        || cells[4].ode.nse_failures != ExpectedRetryNseAttempts
        || cells[4].ode.success())
        throw std::runtime_error(std::string(solver_name)
                                 + " failed-NSE retry/reset status drifted");

    for (int i : {5, 6}) {
        const std::uint64_t attempts = i == 5 ? 0
            : (ExpectedRetryNseAttempts == 1 ? 1 : 11);
        if (cells[i].ode.status != BurnOdeStatus::MaxSubsteps
            || cells[i].ode.attempted_substeps != 11
            || cells[i].ode.rejected_substeps != 10
            || cells[i].ode.nse_attempts != attempts || cells[i].ode.nse_failures != attempts
            || cells[i].ode.success())
            throw std::runtime_error(std::string(solver_name) + " small-interval work budget contract");
    }
    const std::uint64_t expected_report_dt_bits[]{
        0x3ca9f0d3ef0faf29ULL, 0x3c9cd2b297d889bcULL,
        64ULL, 0x3c9cd2b297d889bcULL, 64ULL,
        0x3bc79ca10c924223ULL, 0x3bc79ca10c924223ULL};
    const std::uint64_t expected_input_dt_bits[]{
        0x3c9cd2b297d889bcULL, 0x3c9cd2b297d889bcULL,
        64ULL, 0x3c9cd2b297d889bcULL, 64ULL,
        0x3bc79ca10c924223ULL, 0x3bc79ca10c924223ULL};
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (std::bit_cast<std::uint64_t>(cells[i].ode.dt_recommended)
                != expected_report_dt_bits[i]
            || std::bit_cast<std::uint64_t>(cells[i].dt_recommended)
                != expected_report_dt_bits[i]
            || std::bit_cast<std::uint64_t>(cells[i].burn_dt)
                != expected_input_dt_bits[i])
            throw std::runtime_error(std::string(solver_name)
                                     + " status/dt contract drifted at cell "
                                     + std::to_string(i));
    }
}

__global__ void helper_threshold_kernel(double* output)
{
    if (threadIdx.x == 0 && blockIdx.x == 0) {
        const double below = std::nextafter(1.0e-10, 0.0);
        output[0] = OdeMath::pi_uses_small_error_branch(below) ? 1.0 : 0.0;
        output[1] = OdeMath::pi_uses_small_error_branch(1.0e-10) ? 1.0 : 0.0;
        output[2] = OdeMath::require_positive_cv(std::nextafter(1.0e-10, 0.0));
        output[3] = OdeMath::require_positive_cv(1.0e-10);
    }
}

void check_helper_thresholds(cudaStream_t stream)
{
    std::array<double, 4> values{};
    double* device = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(values)), "cudaMalloc helper thresholds");
    helper_threshold_kernel<<<1, 1, 0, stream>>>(device);
    cuda_check(cudaGetLastError(), "launch helper thresholds");
    cuda_check(cudaMemcpyAsync(values.data(), device, sizeof(values),
                               cudaMemcpyDeviceToHost, stream), "download helper thresholds");
    cuda_check(cudaStreamSynchronize(stream), "sync helper thresholds");
    cuda_check(cudaFree(device), "cudaFree helper thresholds");
    if (values[0] != 1.0 || values[1] != 0.0
        || values[2] != std::nextafter(1.0e-10, 0.0) || values[3] != 1.0e-10)
        throw std::runtime_error("PI threshold / positive Cv preservation contract drifted");
}

struct ShockTestEos {
    ARCH_HOST_DEVICE double get_pressure(const FluidVector& u, const double*) const
    {
        const auto kin = arch::state::recover(u);
        return (5.0 / 3.0 - 1.0) * u.rho * kin.internal;
    }
    ARCH_HOST_DEVICE double get_temperature(double, double eint, const double*) const
    {
        return eint;
    }
    ARCH_HOST_DEVICE double get_eint_from_T(double, double t, const double*) const
    {
        return t;
    }
    ARCH_HOST_DEVICE double get_cv(double, double, const double*) const { return 1.0; }
    ARCH_HOST_DEVICE double get_eta(double, double, const double*) const { return 0.0; }
};

struct ShockTestNet {
    static constexpr int NUM_SPECIES = 2, ODE_NEQ = 3;
    static constexpr bool SUPPORTS_NSE = false;
    static constexpr double ENERGY_CONVERSION = 1.0;
    ARCH_HOST_DEVICE static double aion(int) { return 1.0; }
    ARCH_HOST_DEVICE static double energy_weight(int idx) { return idx == 1 ? 10.0 : 0.0; }
    ARCH_HOST_DEVICE static void eval_rhs(
        const double* x, double, double, double* rhs, double& enuc)
    {
        rhs[0] = -x[0];
        rhs[1] = x[0];
        enuc = 10.0 * x[0];
    }
    template <class Matrix>
    ARCH_HOST_DEVICE static void eval_jacobian(
        const double*, double, double, Matrix& matrix, double* energy)
    {
        matrix.set(1, 1, -1.0);
        matrix.set(2, 1, 1.0);
        energy[0] = 10.0;
        energy[1] = 0.0;
    }
    ARCH_HOST_DEVICE static void eval_temperature_derivative(
        const double*, double, double, double* rhs, double& energy)
    {
        rhs[0] = rhs[1] = 0.0;
        energy = 0.0;
    }
};

ARCH_HOST_DEVICE bool evaluate_shock_suppression_cases(const BurnConfigView& base_cfg)
{
    using DriverBurn::ShockAxisStencilSample;
    // 1. Compressive shock: div(v) < 0 and |P+ - P-| / min(P+, P-) = 0.5 > 1/3 -> suppressed.
    ShockAxisStencilSample shock_axis{2.0, 0.5, -1.0, 1.5, 1.0, 1.0, 1.0, true};
    if (!DriverBurn::is_shock_burning_suppressed(1, 1.0, &shock_axis)) return false;

    // 2. Expanding rarefaction: div(v) > 0 with strong pressure jump -> NOT suppressed.
    ShockAxisStencilSample rarefaction_axis{-1.0, 0.5, 2.0, 2.0, 1.0, 1.0, 1.0, true};
    if (DriverBurn::is_shock_burning_suppressed(1, 1.0, &rarefaction_axis)) return false;

    // 3. Smooth compression: div(v) < 0 but |P+ - P-| / min(P+, P-) = 0.25 <= 1/3 -> NOT suppressed.
    ShockAxisStencilSample smooth_axis{2.0, 0.5, -1.0, 1.25, 1.0, 1.0, 1.0, true};
    if (DriverBurn::is_shock_burning_suppressed(1, 1.0, &smooth_axis)) return false;

    // 4. Exact 1/3 boundary is strict (> 1/3).
    ShockAxisStencilSample exact_third{2.0, 0.5, -1.0, 4.0 / 3.0, 1.0, 1.0, 1.0, true};
    if (DriverBurn::is_shock_burning_suppressed(1, 1.0, &exact_third)) return false;
    ShockAxisStencilSample above_third{
        2.0, 0.5, -1.0, std::nextafter(4.0 / 3.0, 2.0), 1.0, 1.0, 1.0, true};
    if (!DriverBurn::is_shock_burning_suppressed(1, 1.0, &above_third)) return false;

    // 5. Stencil helper with real FluidVector & composition check.
    const FluidVector stencil_fluid[3]{
        {1.0, 2.0, 0.0, 0.0, 10.0 + 0.5 * 4.0}, // P = 2/3 * 10 = 6.667
        {1.0, 0.0, 0.0, 0.0, 5.0},
        {1.0, -1.0, 0.0, 0.0, 2.0 + 0.5 * 1.0}  // P = 2/3 * 2 = 1.333
    };
    const double stencil_x[3][2]{{0.8, 0.2}, {0.8, 0.2}, {0.8, 0.2}};
    double scratch[2]{};
    const int strides[3]{1, 0, 0};
    const bool stencil_suppressed = DriverBurn::evaluate_cell_shock_suppression(
        1, 2, 1, strides, 1.0,
        [&](int idx) { return stencil_fluid[idx]; },
        [&](int idx, double* out) {
            out[0] = stencil_x[idx][0];
            out[1] = stencil_x[idx][1];
        },
        scratch, ShockTestEos{},
        [](int, bool) { return 1.0; });
    if (!stencil_suppressed) return false;

    // 6. execute_burn_policy_cell disposition & non-mutation when shock_suppressed == true,
    //    while still catching invalid composition before suppression.
    BurnConfigView cfg = base_cfg;
    cfg.use_burn = true;
    cfg.use_nse = false;
    cfg.nuclearDensMin = 0.5;
    cfg.nuclearTempMin = 2.0;
    cfg.smallt = 0.1;
    cfg.smallx = 1.0e-20;
    cfg.enucDtFactor = 1.0;
    arch::cuda::BurnOdeMatrixWorkspaceFor<ShockTestNet::ODE_NEQ> ws{};

    arch::cuda::BurnPolicyCell valid_cell{};
    valid_cell.fluid = {1.0, 0.0, 0.0, 0.0, 10.0};
    valid_cell.state[0] = 0.8;
    valid_cell.state[1] = 0.2;
    valid_cell.burn_dt = 0.05;
    arch::cuda::execute_burn_policy_cell<ShockTestNet, Solver_BE_NR>(
        valid_cell, ws, ShockTestEos{}, cfg, ShockTestNet{}, true);
    if (valid_cell.disposition != DriverBurn::BurnCellDisposition::ShockSuppressed
        || valid_cell.interior_effect.interior_written
        || valid_cell.enuc_rate != 0.0
        || valid_cell.limiter_candidate != DriverBurn::INACTIVE_LIMITER_CANDIDATE
        || valid_cell.fluid.eng != 10.0
        || valid_cell.state[0] != 0.8
        || valid_cell.state[1] != 0.2) {
        return false;
    }

    arch::cuda::BurnPolicyCell bad_comp = valid_cell;
    bad_comp.state[0] = 0.2;
    bad_comp.state[1] = 0.2; // sum = 0.4 -> must fail InvalidComposition, not hide as ShockSuppressed!
    arch::cuda::execute_burn_policy_cell<ShockTestNet, Solver_BE_NR>(
        bad_comp, ws, ShockTestEos{}, cfg, ShockTestNet{}, true);
    if (bad_comp.disposition != DriverBurn::BurnCellDisposition::InvalidComposition)
        return false;

    return true;
}

__global__ void shock_suppression_kernel(int* ok, BurnConfigView cfg)
{
    if (threadIdx.x == 0 && blockIdx.x == 0)
        *ok = evaluate_shock_suppression_cases(cfg) ? 1 : 0;
}

void check_shock_suppression_contract(cudaStream_t stream)
{
    const auto cfg = make_burn_config_view(make_config());
    if (!evaluate_shock_suppression_cases(cfg))
        throw std::runtime_error("Host shock burn limiter contract failed");
    int* device_ok = nullptr;
    int host_ok = 0;
    cuda_check(cudaMalloc(&device_ok, sizeof(int)), "cudaMalloc shock suppression");
    shock_suppression_kernel<<<1, 1, 0, stream>>>(device_ok, cfg);
    cuda_check(cudaGetLastError(), "launch shock suppression");
    cuda_check(cudaMemcpyAsync(&host_ok, device_ok, sizeof(int),
                               cudaMemcpyDeviceToHost, stream), "download shock suppression");
    cuda_check(cudaStreamSynchronize(stream), "sync shock suppression");
    cuda_check(cudaFree(device_ok), "cudaFree shock suppression");
    if (host_ok != 1)
        throw std::runtime_error("CUDA shock burn limiter contract failed");
}

void check_workspace_contract()
{
    const auto sizes = arch::cuda::burn_workspace_size_table(
        std::make_index_sequence<BurnLimits::MAX_ODE_NEQ>{});
    for (int equations = 1; equations <= BurnLimits::MAX_ODE_NEQ; ++equations)
        if (arch::cuda::compact_burn_workspace_bytes_per_cell(equations) != sizes[equations - 1])
            throw std::runtime_error("runtime compact workspace extent drifted");
    if (arch::cuda::compact_burn_workspace_bytes_per_cell(0) != 0
        || arch::cuda::compact_burn_workspace_bytes_per_cell(BurnLimits::MAX_ODE_NEQ + 1) != 0)
        throw std::runtime_error("unsupported compact workspace extent accepted");
    alignas(arch::cuda::BurnOdeMatrixWorkspace)
        std::array<std::byte,
                   sizeof(arch::cuda::BurnOdeMatrixWorkspace) * 2 + 1> storage{};
    auto* aligned = reinterpret_cast<arch::cuda::BurnOdeMatrixWorkspace*>(
        storage.data());
    auto* misaligned = reinterpret_cast<arch::cuda::BurnOdeMatrixWorkspace*>(
        storage.data() + 1);
    if (!arch::cuda::burn_ode_workspace_preflight(aligned, 2, 2)
        || !arch::cuda::burn_ode_workspace_preflight<
            BurnLimits::MAX_ODE_NEQ>(nullptr, 0, 0)
        || arch::cuda::burn_ode_workspace_preflight<
            BurnLimits::MAX_ODE_NEQ>(nullptr, 1, 1)
        || arch::cuda::burn_ode_workspace_preflight(aligned, 1, 2)
        || arch::cuda::burn_ode_workspace_preflight(misaligned, 2, 2))
        throw std::runtime_error("burn ODE workspace preflight contract drifted");
}

// Prepared Aprox19 X/T inputs, in canonical species order plus temperature.
// These two real near-equilibrium states exposed log cancellation and capped
// Newton-direction roundoff. The hex words freeze INPUTS, not expected solver
// output; independent Saha-reference accuracy remains in network_nse_device.
// A tiny accepted energy needs the original 5e-9 source parity, even when
// bulk energy and composition already satisfy their ordinary NSE budgets.
void check_near_equilibrium_sources(const HelmEos& eos, HelmEosView device_eos,
                                    cudaStream_t stream)
{
    struct Input {
        const char* label;
        double rho, interval;
        std::array<double, NetAprox19::ODE_NEQ> state;
    };
    const Input inputs[]{
        {"logarithmic cancellation", 0x1.49be0dcd93147p+25, 0x1.cd2b297d889bcp-55, {
            0x0p+0, 0x1.920f8e1316815p-29, 0x1.554331c7e826cp-2, 0x1.1fd490bb5c131p-16,
            0x1.2dde623299fa5p-29, 0x1.21d87337e474ap-15, 0x1.9eb3d111095b3p-21, 0x1.d3399a1d18f0bp-15,
            0x1.958ef2ded9524p-7, 0x1.7b989124c049dp-7, 0x1.8b01e71375aedp-8, 0x1.9613944edb9ep-8,
            0x1.a9f50dd38b137p-13, 0x1.50c0f32cf6113p-11, 0x1.96c00cb8ac7bbp-9, 0x1.2d33f1fad9d94p-1,
            0x1.0b796cbc7df2cp-6, 0x1.89317befe79a6p-15, 0x1.65bfc972efb3p-6, 0x1.837e6ed332cd1p+32
        }},
        {"capped chemical-potential step", 0x1.49be0986629fap+25, 0x1.598c0bae480e1p-56, {
            0x0p+0, 0x1.920f7d175afbcp-29, 0x1.55432bf7efd72p-2, 0x1.1fd485b8a002fp-16,
            0x1.2dde4f89c2177p-29, 0x1.21d86a6df7ee7p-15, 0x1.9eb3c27a28836p-21, 0x1.d33992ac18da6p-15,
            0x1.958ef5a631529p-7, 0x1.7b9896543c5cap-7, 0x1.8b01ee861bf86p-8, 0x1.96139eed16f8p-8,
            0x1.a9f517c6d205ap-13, 0x1.50c0fea8ae9b5p-11, 0x1.96c01f7d33854p-9, 0x1.2d33f3f9bf02fp-1,
            0x1.0b797c6088229p-6, 0x1.8931604811b05p-15, 0x1.65bfcbc29d2c5p-6, 0x1.837e6e3db78f1p+32
        }}
    };
    BurnConfig controls = make_config();
    controls.use_burn = true;
    controls.nuclearTempMin = 1.0e9;
    controls.nuclearDensMin = 1.0e-10;
    controls.smallt = 1.0e5;
    controls.smallx = 1.0e-20;
    controls.enucDtFactor = 0.05;
    controls.use_nse = true;
    controls.nseTempThreshold = 4.5e9;
    controls.nseDensThreshold = 1.0e6;
    controls.odeconfig.rtol = 1.0e-4;
    controls.odeconfig.atol = 1.0e-8;
    controls.odeconfig.max_newton_iter = 50;
    controls.odeconfig.max_substeps = 10000;
    controls.odeconfig.dt_safe_factor = 0.9;
    controls.odeconfig.dt_fac_max = 2.0;
    controls.odeconfig.dt_fac_min = 0.1;
    controls.odeconfig.initial_dt_frac = 1.0;
    const auto config = make_burn_config_view(controls);
    using Workspace = arch::cuda::BurnOdeMatrixWorkspaceFor<NetAprox19::ODE_NEQ>;
    arch::cuda::BurnPolicyCell* device = nullptr;
    Workspace* device_workspace = nullptr;
    cuda_check(cudaMalloc(&device, sizeof(*device)), "allocate near-NSE result");
    cuda_check(cudaMalloc(&device_workspace, sizeof(*device_workspace)),
               "allocate near-NSE compact workspace");
    for (const auto& input : inputs) {
        arch::cuda::BurnPolicyCell initial{};
        initial.fluid.rho = input.rho;
        initial.burn_dt = input.interval;
        std::copy(input.state.begin(), input.state.end(), initial.state);
        auto host = initial;
        Workspace host_workspace{};
        arch::cuda::execute_ode_policy<NetAprox19, Solver_BD>(
            host, host_workspace, eos.get_view(), config);
        cuda_check(cudaMemcpyAsync(device, &initial, sizeof(initial),
                                   cudaMemcpyHostToDevice, stream), "upload near-NSE input");
        policy_kernel<NetAprox19, Solver_BD, NetAprox19::ODE_NEQ><<<1, 1, 0, stream>>>(
            device, device_workspace, device_eos, config);
        cuda_check(cudaGetLastError(), "launch near-NSE policy");
        arch::cuda::BurnPolicyCell result{};
        cuda_check(cudaMemcpyAsync(&result, device, sizeof(result),
                                   cudaMemcpyDeviceToHost, stream), "read near-NSE output");
        cuda_check(cudaStreamSynchronize(stream), "complete near-NSE policy");
        for (const auto* value : {&host, &result}) {
            if (value->ode.status != BurnOdeStatus::NseSuccess
                || value->ode.nse_attempts != 1 || value->ode.nse_failures != 0
                || value->ode.attempted_substeps != 0
                || !std::isfinite(value->ode.energy_change)
                || !(value->ode.energy_change > 0.0))
                throw std::runtime_error(std::string(input.label) + " lost accepted NSE identity");
        }
        // Both intervals are exactly the same positive value. Comparing the
        // integral therefore enforces the original ENUC rate budget without
        // subtracting two EOS energies or introducing a small-source cutoff.
        constexpr double source_rtol = 5.0e-9, source_atol = 5.0e-12;
        if (std::abs(result.ode.energy_change - host.ode.energy_change)
            > source_atol + source_rtol * std::abs(host.ode.energy_change))
            throw std::runtime_error(std::string(input.label) + " violates original small-source parity");
        for (int i = 0; i < NetAprox19::ODE_NEQ; ++i)
            require_close(result.state[i], host.state[i], 2.0e-12,
                          std::string(input.label) + ".NSE.state." + std::to_string(i));
    }
    cuda_check(cudaFree(device_workspace), "free near-NSE workspace");
    cuda_check(cudaFree(device), "free near-NSE result");
}

template<class Net, template<class, class, class> class Solver>
void run_route(const RouteAuthority& authority, int variant,
               cudaStream_t stream)
{
    SpeciesManager species;
    Net::RegisterSpecies(species);
    const std::string path = std::string(ARCH_SOURCE_DIR)
        + "/EOS_toolkit/tables/helmholtz/helm_table.dat";
    if (arch::core::file_sha256(path) != BurnMainlineReference::kTableSha256)
        throw std::runtime_error("frozen-main Helmholtz table SHA-256 mismatch");
    HelmEos eos(path, &species);
    // Shared scientific acceptance is run once by burn_mainline_reference;
    // do not repeat its expensive first-order accuracy integration per GPU route.
    arch::cuda::HelmEosDeviceOwner owner(eos, stream);
    check_route<Net, Solver>(authority, variant, eos, owner.view(), stream);
    if constexpr (std::is_same_v<Net, NetAprox19>) {
        if (std::string(authority.name) == "aprox19.bd")
            check_near_equilibrium_sources(eos, owner.view(), stream);
    }
    std::cout << authority.name << " passed\n";
}

template<class Action>
void run_in_fresh_context(Action action)
{
    cudaStream_t stream = nullptr;
    cuda_check(cudaStreamCreate(&stream), "cudaStreamCreate");
    try {
        action(stream);
        cuda_check(cudaStreamDestroy(stream), "cudaStreamDestroy");
        stream = nullptr;
        cuda_check(cudaDeviceReset(), "cudaDeviceReset");
    } catch (...) {
        if (stream != nullptr) cudaStreamDestroy(stream);
        cudaDeviceReset();
        throw;
    }
}
} // namespace

int main(int argc, char** argv)
{
    static_assert(std::is_standard_layout_v<BurnConfigView>);
    static_assert(std::is_trivially_copyable_v<BurnConfigView>);
    static_assert(std::is_standard_layout_v<BurnOdeReport>);
    static_assert(std::is_trivially_copyable_v<BurnOdeReport>);
    static_assert(std::is_standard_layout_v<arch::cuda::BurnPolicyCell>);
    static_assert(std::is_trivially_copyable_v<arch::cuda::BurnPolicyCell>);
    static_assert(std::is_standard_layout_v<arch::cuda::BurnOdeMatrixWorkspace>);
    static_assert(std::is_trivially_copyable_v<arch::cuda::BurnOdeMatrixWorkspace>);
    static_assert(sizeof(arch::cuda::BurnOdeMatrixWorkspace)
                  == 2 * sizeof(DenseMatrixData<BurnLimits::MAX_ODE_NEQ>));
    static_assert(alignof(arch::cuda::BurnOdeMatrixWorkspace)
                  == alignof(DenseMatrixData<BurnLimits::MAX_ODE_NEQ>));
    static_assert(offsetof(arch::cuda::BurnOdeMatrixWorkspace, system)
                  == sizeof(DenseMatrixData<BurnLimits::MAX_ODE_NEQ>));
    // One named route in its own fresh CUDA context. Both the single-route
    // CLI and the grouped matrices use this dispatch, so grouping never
    // changes which checks run or how their results are compared.
    auto run_named_route = [](const std::string& route) {
        if (route == "helpers") {
            run_in_fresh_context([](cudaStream_t stream) {
                check_workspace_contract();
                check_driver_leaves(stream);
                check_handoff_thresholds(stream);
                check_helper_thresholds(stream);
                check_shock_suppression_contract(stream);
            });
        }
        else if (route == "status.be_nr") {
            run_in_fresh_context([](cudaStream_t stream) {
                check_status_contract<Solver_BE_NR, 1>("be_nr", stream);
            });
        }
        else if (route == "status.bd") {
            run_in_fresh_context([](cudaStream_t stream) {
                check_status_contract<Solver_BD, 4>("bd", stream);
            });
        }
        else if (route == "status.ros4") {
            run_in_fresh_context([](cudaStream_t stream) {
                check_status_contract<Solver_ROS4, 4>("ros4", stream);
            });
        }
        else if (route == "workspace_alias") {
            run_in_fresh_context([](cudaStream_t stream) {
                check_driver_leaves(stream, true);
            });
        }
#define RUN_ROUTE(NET, SOLVER, INDEX, VARIANT)                              \
        else if (route == kAuthorities[INDEX].name) {                       \
            run_in_fresh_context([](cudaStream_t stream) {                 \
                run_route<NET, SOLVER>(kAuthorities[INDEX], VARIANT,       \
                                       stream);                            \
            });                                                            \
        }
        RUN_ROUTE(NetAprox13, Solver_BE_NR, 0, 0)
        RUN_ROUTE(NetAprox13, Solver_BD,    1, 0)
        RUN_ROUTE(NetAprox13, Solver_ROS4,  2, 0)
        RUN_ROUTE(NetAprox19, Solver_BE_NR, 3, 1)
        RUN_ROUTE(NetAprox19, Solver_BD,    4, 1)
        RUN_ROUTE(NetAprox19, Solver_ROS4,  5, 1)
        RUN_ROUTE(NetAprox21, Solver_BE_NR, 6, 2)
        RUN_ROUTE(NetAprox21, Solver_BD,    7, 2)
        RUN_ROUTE(NetAprox21, Solver_ROS4,  8, 2)
        RUN_ROUTE(NetIso7,    Solver_BE_NR, 9, 3)
        RUN_ROUTE(NetIso7,    Solver_BD,   10, 3)
        RUN_ROUTE(NetIso7,    Solver_ROS4, 11, 3)
        else {
            throw std::runtime_error("unknown burn policy parity route: " + route);
        }
#undef RUN_ROUTE
    };

    // A matrix runs every listed route, each in its own fresh CUDA context so
    // no EOS, controller or workspace state is reused between routes. A
    // failing subcase is named and the remaining routes still run; the matrix
    // then fails as a whole so no route is silently omitted.
    auto run_matrix = [&run_named_route](const char* const* subcases,
                                         std::size_t count,
                                         const std::string& matrix) {
        std::size_t failures = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const std::string subcase = subcases[index];
            const int mismatches_before = numerical_mismatches;
            try {
                run_named_route(subcase);
            } catch (const std::exception& error) {
                std::cerr << "burn policy parity " << matrix << " subcase "
                          << subcase << " failed: " << error.what() << '\n';
                ++failures;
                continue;
            }
            if (numerical_mismatches != mismatches_before) {
                std::cerr << "burn policy parity " << matrix << " subcase "
                          << subcase << " produced numerical mismatches\n";
                ++failures;
            }
        }
        if (failures != 0)
            throw std::runtime_error(
                matrix + " burn policy matrix failed "
                + std::to_string(failures) + " of " + std::to_string(count)
                + " subcases");
    };

    try {
        if (argc != 2)
            throw std::runtime_error("usage: arch_cuda_burn_policy_parity ROUTE");
        const std::string route = argv[1];
        static constexpr const char* kAprox13Matrix[] = {
            "aprox13.be_nr", "aprox13.bd", "aprox13.ros4"};
        static constexpr const char* kAprox19Matrix[] = {
            "aprox19.be_nr", "aprox19.bd", "aprox19.ros4"};
        static constexpr const char* kAprox21Matrix[] = {
            "aprox21.be_nr", "aprox21.bd", "aprox21.ros4"};
        static constexpr const char* kIso7Matrix[] = {
            "iso7.be_nr", "iso7.bd", "iso7.ros4"};
        static constexpr const char* kStatusMatrix[] = {
            "status.be_nr", "status.bd", "status.ros4"};
        if (route == "matrix.aprox13")
            run_matrix(kAprox13Matrix, 3, "aprox13");
        else if (route == "matrix.aprox19")
            run_matrix(kAprox19Matrix, 3, "aprox19");
        else if (route == "matrix.aprox21")
            run_matrix(kAprox21Matrix, 3, "aprox21");
        else if (route == "matrix.iso7")
            run_matrix(kIso7Matrix, 3, "iso7");
        else if (route == "matrix.status")
            run_matrix(kStatusMatrix, 3, "status");
        else
            run_named_route(route);
        if (numerical_mismatches != 0)
            throw std::runtime_error("burn policy numerical mismatches: "
                                     + std::to_string(numerical_mismatches));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
