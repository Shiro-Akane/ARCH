/**
 * @file DiffusionAMRStages.h
 * @brief Internal conservative AMR stage engine shared by RKL1 and RKL2.
 *
 * Every RKL stage performs a physical-boundary fill, AMR ghost exchange,
 * coarse-fine flux registration, reflux, and a second halo synchronization.
 * The implementation therefore keeps the STS polynomial global to the leaf
 * hierarchy instead of applying independent patch-local RKL updates.
 */

/**
 * Workflow:
 * 1. Evaluate the shared physical diffusion operator on synchronized AMR leaves.
 * 2. Register coarse-fine fluxes, reflux, and refresh halos at every RKL stage.
 * 3. Evaluate the same RKL polynomial in centered conserved increments,
 *    retaining exact stationary identities and original operator dt grouping.
 * 4. Return a conservative composite hierarchy state to the driver.
 */

#pragma once

#include "core/MathClassification.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "amr/flux/AMRFluxRegistering.h"
#include "driver/schedule/StageScheduler.h"
#include "numerics/diffusion/DiffFlux.h"
#include "numerics/diffusion/DiffFluxMath.h"
#include "numerics/diffusion/DiffFunction.h"
#include "numerics/integrator/TimeIntegratorHelper.h"

namespace Numerics::Diffusion {

namespace detail {

template<typename BCPolicy>
inline void validate_geometry(const Grid& grid,const BCPolicy& boundary)
{
    (void)GridMetrics::make_geometry_view(grid);
    if constexpr(requires { boundary.logical_plan(grid); })
        (void)boundary.logical_plan(grid);
}

inline void initialize_amr_rkl_stage_buffers(
    const FluidState& source, FluidState& state_scratch,
    FluidState& state_next)
{
    state_scratch = source;
    state_next = source;
}

template <typename EosType>
inline void evaluate_amr_diffusion_operator(amr::AMRControl& amr_ctrl, int block_id,
                                         const FluidState& state, const EosType& eos,
                                         const Grid& grid, const SimConfig& config,
                                         double flux_weight,
                                         std::vector<FluidVector>& dU,
                                         std::vector<double>& d_species,
                                         bool capture_budget = true)
{
    // Publish L(U), as the single-block and CUDA adapters already do.
    // RKL applies the physical interval in its shared stage formula. The
    // independent flux_weight and ApplyReflux(real_dt) retain time budgets.
    constexpr double operator_interval = 1.0;
    const int n_species = state.GetNumSpecies();
    const int total_size = grid.GetTotalSize();
    dU.assign(total_size, FluidVector{});
    d_species.assign(static_cast<size_t>(n_species) * total_size, 0.0);
    std::vector<FluidVector> flux_buffer(total_size);
    std::vector<double> species_flux_buffer(static_cast<size_t>(n_species) * total_size, 0.0);

    for (int dir = 0; dir < grid.dim; ++dir) {
        std::fill(flux_buffer.begin(), flux_buffer.end(), FluidVector{});
        std::fill(species_flux_buffer.begin(), species_flux_buffer.end(), 0.0);
        DiffFlux::compute_fluxes(state, eos, grid, config, flux_buffer, species_flux_buffer, dir, capture_budget);
        TimeIntegration::accumulate_divergence(dU, d_species, flux_buffer, species_flux_buffer,
                                               grid, operator_interval, dir, n_species);
        amr::RegisterCoarseFineFluxes(amr_ctrl, block_id, grid, dir, flux_buffer,
                                      species_flux_buffer, n_species, flux_weight);
    }

    DiffFlux::add_geometric_sources(dU, state, eos, grid, config, operator_interval);
}

inline void apply_first_rkl_stage(const FluidState& state_n, FluidState& destination,
                                  const std::vector<FluidVector>& dU,
                                  const std::vector<double>& d_species, const Grid& grid,
                                  double coefficient)
{
    const int n_species = state_n.GetNumSpecies();
    const int total_size = grid.GetTotalSize();
    const int ks = grid.Ks(), ke = grid.Ke();
    const int js = grid.Js(), je = grid.Je();

    // One logical row has one independent task: its i cells stay in this
    // thread. Avoid a team whose other workers have no row to publish.
#pragma omp parallel for schedule(static) if ((ke - ks) * (je - js) > 1)
    for (int kj = 0; kj < (ke - ks) * (je - js); ++kj) {
        const int k = ks + kj / (je - js);
        const int j = js + kj % (je - js);
        for (int i = grid.Is(); i < grid.Ie(); ++i) {
            const int idx = grid.GetIndex(i, j, k);
            FluidVector updated;
            apply_first_rkl_stage_cell(
                state_n.get(idx),
                n_species > 0 ? state_n.mass_fractions.data() + idx : nullptr,
                dU[idx],
                n_species > 0 ? d_species.data() + idx : nullptr,
                n_species, total_size, coefficient, updated,
                n_species > 0
                    ? destination.mass_fractions.data() + idx : nullptr);
            destination.set(idx, updated);
        }
    }
}

inline void apply_recursive_rkl_stage(const FluidState& state_n,
                                      const FluidState& state_previous,
                                      const FluidState& state_older,
                                      FluidState& destination,
                                      const std::vector<FluidVector>& d_previous,
                                      const std::vector<double>& d_species_previous,
                                      const std::vector<FluidVector>& d_initial,
                                      const std::vector<double>& d_species_initial,
                                      const Grid& grid, const DiffFunction::RKLCoeffs& coeffs,
                                      bool second_order, double dt)
{
    const int n_species = state_n.GetNumSpecies();
    const int total_size = grid.GetTotalSize();
    const int ks = grid.Ks(), ke = grid.Ke();
    const int js = grid.Js(), je = grid.Je();
    // Match the first-stage row ownership without changing cell arithmetic.
#pragma omp parallel for schedule(static) if ((ke - ks) * (je - js) > 1)
    for (int kj = 0; kj < (ke - ks) * (je - js); ++kj) {
        const int k = ks + kj / (je - js);
        const int j = js + kj % (je - js);
        for (int i = grid.Is(); i < grid.Ie(); ++i) {
            const int idx = grid.GetIndex(i, j, k);
            FluidVector updated;
            // This is the same unscaled RHS/time grouping as single-block
            // and CUDA RKL. Capture all fluid values by value; every old rhoX
            // is read before destination.set can replace an aliased older rho.
            apply_recursive_rkl_stage_cell_impl<false>(
                second_order ? state_n.get(idx) : FluidVector{},
                second_order && n_species > 0 ? state_n.mass_fractions.data() + idx : nullptr,
                state_previous.get(idx),
                n_species > 0 ? state_previous.mass_fractions.data() + idx : nullptr,
                state_older.get(idx),
                n_species > 0 ? state_older.mass_fractions.data() + idx : nullptr,
                d_previous[idx], n_species > 0 ? d_species_previous.data() + idx : nullptr,
                second_order ? d_initial[idx] : FluidVector{},
                second_order && n_species > 0 ? d_species_initial.data() + idx : nullptr,
                n_species, total_size, coeffs, second_order, dt, updated,
                n_species > 0 ? destination.mass_fractions.data() + idx : nullptr);
            destination.set(idx, updated);
        }
    }
}

template <typename BCPolicy>
inline void synchronize(amr::AMRControl& amr_ctrl, BCPolicy& boundary_condition,
                        FluidState amr::Block::* state_ptr,
                        const arch::scheduler::StageBinding& binding)
{
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    if (binding.handles.size() != active_blocks.size())
        throw std::logic_error("RKL exchange handle count mismatch");
    TimeIntegration::synchronize_domain_boundary(amr_ctrl, boundary_condition,
        state_ptr, binding.handles);
}

inline FluidState& state_for(amr::Block& block,
                             arch::state::StateSlot slot)
{
    using arch::state::StateSlot;
    switch (slot) {
    case StateSlot::Current: return block.fluid_state;
    case StateSlot::Next: return block.state_next;
    case StateSlot::Scratch: return block.state_scratch;
    }
    throw std::logic_error("RKL descriptor selected unknown slot");
}

inline FluidState amr::Block::* member_for(arch::state::StateSlot slot)
{
    using arch::state::StateSlot;
    switch (slot) {
    case StateSlot::Current: return &amr::Block::fluid_state;
    case StateSlot::Next: return &amr::Block::state_next;
    case StateSlot::Scratch: return &amr::Block::state_scratch;
    }
    throw std::logic_error("RKL descriptor selected unknown slot member");
}

inline void rotate_single_block(amr::Block& block,
                                arch::state::SlotRotation rotation)
{
    using arch::state::StateSlot;
    if (rotation.current_from == StateSlot::Next
        && rotation.next_from == StateSlot::Current
        && rotation.scratch_from == StateSlot::Scratch) {
        std::swap(block.fluid_state, block.state_next);
        return;
    }
    if (rotation.current_from == StateSlot::Scratch
        && rotation.next_from == StateSlot::Next
        && rotation.scratch_from == StateSlot::Current) {
        std::swap(block.fluid_state, block.state_scratch);
        return;
    }
    throw std::logic_error("RKL physical rotation descriptor mismatch");
}

template <typename EosType, typename BCPolicy>
inline void advance_single_rkl(
    amr::Block& block, const EosType& eos, const Grid& grid,
    const SimConfig& config, double dt, double dt_diff_fe,
    BCPolicy& boundary_condition, arch::scheduler::RklMethod method,
    const arch::scheduler::StageBinding& binding)
{
    validate_geometry(grid,boundary_condition);
    using namespace arch::scheduler;
    using arch::state::StateSlot;
    const DiffFunction::RKLOrder order = order_for(method);
    const int stages = DiffFunction::compute_stages(
        order, dt, dt_diff_fe, config.physics.diffusion.diff_cfl,
        config.physics.diffusion.max_stages);
    if (stages <= 0) return;

    if (binding.handles.size() != 1)
        throw std::logic_error("single RKL requires one scheduler handle");
    /** Synchronize the selected actual slot using the original local fill. */
    const auto synchronize_single=[&](StateSlot slot) {
        boundary_condition.apply(state_for(block,slot),grid);
    };
    const auto current = binding.context.ledger.inspect(
        {binding.handles.front(), StateSlot::Current});
    if (!arch::state::side_can_read(current.ghost.residency,
                                    binding.context.side)
        || current.ghost.version != current.interior.version
        || current.ghost_source_version != current.interior.version) {
        synchronize_single(StateSlot::Current);
        (void)complete_boundary(
            binding.context, binding.handles, StateSlot::Current,
            current.interior.version,
            [](StateSlot, arch::state::StateVersion,
               arch::state::CompletionToken token) { return token; });
    }

    (void)copy_slot(
        binding.context, binding.handles, StateSlot::Current,
        StateSlot::Scratch,
        [&] { block.state_scratch = block.fluid_state; });
    (void)copy_slot(
        binding.context, binding.handles, StateSlot::Current,
        StateSlot::Next,
        [&] { block.state_next = block.fluid_state; });

    FluidState increment_previous;
    FluidState increment_initial;
    for (FluidState* workspace : {&increment_previous, &increment_initial}) {
        workspace->Preallocate(grid.GetTotalSize());
        workspace->InitSpecies(block.fluid_state.GetNumSpecies());
    }

    const auto executor =
            [&](const RklPlan& selected_plan,
                const RklStageDescriptor& descriptor,
                arch::state::CompletionToken token) {
                FluidState& state_n = state_for(block, descriptor.state_n_slot);
                FluidState& previous = state_for(block, descriptor.previous_slot);
                FluidState& older = state_for(block, descriptor.older_slot);
                FluidState& output = state_for(block, descriptor.output_slot);
                output.stage_repairs.reset(output.GetNumSpecies());
                const DiffFunction::RKLCoeffs coefficients =
                    DiffFunction::get_rkl_coeffs(
                        order, descriptor.stage, stages);
                const bool controls_valid = finite_rkl_arithmetic_controls(
                    coefficients, dt,
                    descriptor.stage == 1 ? coefficients.tilde_mu * dt : 0.0,
                    descriptor.stage != 1, selected_plan.second_order, false);

                const int ks = grid.Ks(), ke = grid.Ke();
                const int js = grid.Js(), je = grid.Je();
                const int is = grid.Is(), ie = grid.Ie();
                const int total_size = grid.GetTotalSize();

                if (descriptor.stage == 1) {
                    DiffFlux::compute_diffusion_operator(
                        state_n, increment_initial, eos, grid, config);
#if ARCH_USE_OPENMP
#pragma omp parallel for schedule(static) if ((ke - ks) * (je - js) > 1)
#endif
                    for (int kj = 0; kj < (ke - ks) * (je - js); ++kj) {
                        const int k = ks + kj / (je - js);
                        const int j = js + kj % (je - js);
                        for (int i = is; i < ie; ++i) {
                            const int index = grid.GetIndex(i, j, k);
                            const FluidVector seed = state_n.get(index);
                            output.rho[index] = ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
                                state_n.rho[index], coefficients.tilde_mu * dt,
                                increment_initial.rho[index]);
                            output.mom_u[index] = ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
                                state_n.mom_u[index], coefficients.tilde_mu * dt,
                                increment_initial.mom_u[index]);
                            output.mom_v[index] = ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
                                state_n.mom_v[index], coefficients.tilde_mu * dt,
                                increment_initial.mom_v[index]);
                            output.mom_w[index] = ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
                                state_n.mom_w[index], coefficients.tilde_mu * dt,
                                increment_initial.mom_w[index]);
                            output.eng[index] = ARCH_DIFFUSION_FIRST_RKL_COMPONENT(
                                state_n.eng[index], coefficients.tilde_mu * dt,
                                increment_initial.eng[index]);
                            output.set(index, preserve_stationary_rkl_hydro(
                                output.get(index), seed, seed, seed,
                                increment_initial.get(index), FluidVector{}, false, false,
                                controls_valid));
                            for (int species = 0;
                                 species < state_n.GetNumSpecies(); ++species) {
                                const double rho_x =
                                    ARCH_DIFFUSION_FIRST_RKL_SPECIES_EXPRESSION(
                                        state_n.rho[index],
                                        state_n.X(species, index),
                                        coefficients.tilde_mu * dt,
                                        increment_initial.X(species, index));
                                output.X(species, index) = exact_stationary_rkl_fraction(
                                    output.rho[index], seed.rho,
                                    state_n.X(species, index), seed.rho,
                                    state_n.X(species, index), seed.rho,
                                    state_n.X(species, index),
                                    increment_initial.X(species, index), 0.0, false, false,
                                    controls_valid) ? state_n.X(species, index) : rho_x / output.rho[index];
                            }
                        }
                    }
                    return token;
                }

                DiffFlux::compute_diffusion_operator(
                    previous, increment_previous, eos, grid, config);
                const int species_count = state_n.GetNumSpecies();
#if ARCH_USE_OPENMP
#pragma omp parallel for schedule(static) if ((ke - ks) * (je - js) > 1)
#endif
                for (int kj = 0; kj < (ke - ks) * (je - js); ++kj) {
                    const int k = ks + kj / (je - js);
                    const int j = js + kj % (je - js);
                    for (int i = is; i < ie; ++i) {
                        const int index = grid.GetIndex(i, j, k);
                        FluidVector updated;
                        apply_recursive_rkl_stage_cell_impl<false>(
                            selected_plan.second_order ? state_n.get(index) : FluidVector{},
                            selected_plan.second_order && species_count > 0
                                ? state_n.mass_fractions.data() + index : nullptr,
                            previous.get(index), species_count > 0
                                ? previous.mass_fractions.data() + index : nullptr,
                            older.get(index), species_count > 0
                                ? older.mass_fractions.data() + index : nullptr,
                            increment_previous.get(index), species_count > 0
                                ? increment_previous.mass_fractions.data() + index : nullptr,
                            selected_plan.second_order ? increment_initial.get(index) : FluidVector{},
                            selected_plan.second_order && species_count > 0
                                ? increment_initial.mass_fractions.data() + index : nullptr,
                            species_count, total_size, coefficients,
                            selected_plan.second_order, dt, updated, species_count > 0
                                ? output.mass_fractions.data() + index : nullptr);
                        output.set(index, updated);
                    }
                }
                return token;
            };
    const auto reflux =
            [&](const RklPlan&, const RklStageDescriptor& descriptor,
                arch::state::CompletionToken token) {
                TimeIntegration::accept_stage_state(state_for(block, descriptor.output_slot),
                    grid, config.numerics);
                return token;
            };
    const auto boundary =
            [&](StateSlot output, arch::state::StateVersion,
                arch::state::CompletionToken token) {
                synchronize_single(output);
                return token;
            };
    const auto rotate = [&](arch::state::SlotRotation rotation) {
        rotate_single_block(block, rotation);
    };
    (void)execute_rkl_lane(binding.context, binding.handles, method, stages,
                           executor, reflux, boundary, rotate);
}

} // namespace detail

using detail::advance_single_rkl;

/**
 * Advance all AMR leaves through an RKL polynomial.  RKL2 re-evaluates the
 * initial operator at each recurrence stage so the matching coarse-fine flux
 * residual can be refluxed without an additional hierarchy-sized flux cache.
 */
template <typename EosType, typename BCPolicy>
inline void advance_amr_rkl(amr::AMRControl& amr_ctrl, double dt, double dt_diff_fe,
                            BCPolicy& boundary_condition, const EosType& eos,
                            const SimConfig& config,
                            arch::scheduler::RklMethod method,
                            const arch::scheduler::StageBinding& binding)
{
    for(int id:amr_ctrl.tree->GetActiveBlocks())
        detail::validate_geometry(amr_ctrl.pool->GetBlock(id).grid,
            boundary_condition);
    using namespace arch::scheduler;
    using arch::state::StateSlot;
    const DiffFunction::RKLOrder order = detail::order_for(method);
    const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
    if (active_blocks.empty()) return;

    const int max_stages = config.physics.diffusion.max_stages;
    const double diff_cfl = config.physics.diffusion.diff_cfl;
    const int stages = DiffFunction::compute_stages(order, dt, dt_diff_fe, diff_cfl, max_stages);
    if (stages <= 0) return;

    if (binding.handles.size() != active_blocks.size())
        throw std::logic_error("AMR RKL scheduler handle count mismatch");
    amr_ctrl.flux_register.EnsureSpecies(
        amr_ctrl.pool->GetBlock(active_blocks.front()).fluid_state.GetNumSpecies());
    detail::synchronize(amr_ctrl, boundary_condition, &amr::Block::fluid_state, binding);
    const arch::state::StateVersion current_version =
        binding.context.ledger.inspect(
            {binding.handles.front(), StateSlot::Current}).interior.version;
    (void)complete_boundary(
        binding.context, binding.handles, StateSlot::Current,
        current_version,
        [](StateSlot, arch::state::StateVersion,
           arch::state::CompletionToken token) { return token; });

    (void)copy_slot(
        binding.context, binding.handles, StateSlot::Current,
        StateSlot::Scratch, [&] {
#pragma omp parallel for schedule(static)
            for (size_t index = 0; index < active_blocks.size(); ++index) {
                amr::Block& block =
                    amr_ctrl.pool->GetBlock(active_blocks[index]);
                block.state_scratch = block.fluid_state;
            }
        });
    (void)copy_slot(
        binding.context, binding.handles, StateSlot::Current,
        StateSlot::Next, [&] {
#pragma omp parallel for schedule(static)
            for (size_t index = 0; index < active_blocks.size(); ++index) {
                amr::Block& block =
                    amr_ctrl.pool->GetBlock(active_blocks[index]);
                block.state_next = block.fluid_state;
            }
        });

    const auto executor =
            [&](const RklPlan& selected_plan,
                const RklStageDescriptor& descriptor,
                arch::state::CompletionToken token) {
                const DiffFunction::RKLCoeffs coefficients =
                    DiffFunction::get_rkl_coeffs(
                        order, descriptor.stage, stages);
                amr_ctrl.flux_register.Clear();
                for (const int block_id : active_blocks) {
                    amr::Block& block = amr_ctrl.pool->GetBlock(block_id);
                    FluidState& state_n =
                        detail::state_for(block, descriptor.state_n_slot);
                    FluidState& previous =
                        detail::state_for(block, descriptor.previous_slot);
                    FluidState& older =
                        detail::state_for(block, descriptor.older_slot);
                    FluidState& output =
                        detail::state_for(block, descriptor.output_slot);
                    output.stage_repairs.reset(output.GetNumSpecies());
                    std::vector<FluidVector> d_previous;
                    std::vector<double> d_species_previous;
                    detail::evaluate_amr_diffusion_operator(
                        amr_ctrl, block_id, previous, eos, block.grid,
                        config, coefficients.tilde_mu, d_previous,
                        d_species_previous, /*capture_budget=*/true);

                    if (descriptor.stage == 1) {
                        detail::apply_first_rkl_stage(
                            state_n, output, d_previous,
                            d_species_previous, block.grid,
                            coefficients.tilde_mu * dt);
                        TimeIntegration::accept_stage_state(output, block.grid, config.numerics);
                        continue;
                    }

                    std::vector<FluidVector> d_initial;
                    std::vector<double> d_species_initial;
                    if (selected_plan.second_order) {
                        detail::evaluate_amr_diffusion_operator(
                            amr_ctrl, block_id, state_n, eos, block.grid,
                            config, coefficients.gamma, d_initial,
                            d_species_initial, /*capture_budget=*/false);
                    } else {
                        d_initial.assign(block.grid.GetTotalSize(),
                                         FluidVector{});
                        d_species_initial.assign(
                            static_cast<size_t>(state_n.GetNumSpecies())
                                * block.grid.GetTotalSize(),
                            0.0);
                    }
                    detail::apply_recursive_rkl_stage(
                        state_n, previous, older, output, d_previous,
                        d_species_previous, d_initial, d_species_initial,
                        block.grid, coefficients,
                        selected_plan.second_order, dt);
                    TimeIntegration::accept_stage_state(output, block.grid, config.numerics);
                }
                return token;
            };
    const auto reflux =
            [&](const RklPlan&, const RklStageDescriptor& descriptor,
                arch::state::CompletionToken token) {
                amr_ctrl.ApplyReflux(
                    dt, detail::member_for(descriptor.output_slot));
                TimeIntegration::accept_reflux_state(amr_ctrl,config.numerics,
                    detail::member_for(descriptor.output_slot), false);
                return token;
            };
    const auto boundary =
            [&](StateSlot output, arch::state::StateVersion,
                arch::state::CompletionToken token) {
                detail::synchronize(amr_ctrl, boundary_condition,
                                    detail::member_for(output), binding);
                return token;
            };
    const auto rotate = [&](arch::state::SlotRotation rotation) {
#pragma omp parallel for schedule(static)
                for (size_t index = 0; index < active_blocks.size(); ++index) {
                    amr::Block& block =
                        amr_ctrl.pool->GetBlock(active_blocks[index]);
                    detail::rotate_single_block(block, rotation);
                }
            };
    (void)execute_rkl_lane(binding.context, binding.handles, method, stages,
                           executor, reflux, boundary, rotate);
    detail::synchronize(amr_ctrl, boundary_condition, &amr::Block::fluid_state, binding);
    const arch::state::StateVersion final_version =
        binding.context.ledger.inspect(
            {binding.handles.front(), StateSlot::Current}).interior.version;
    (void)complete_boundary(
        binding.context, binding.handles, StateSlot::Current, final_version,
        [](StateSlot, arch::state::StateVersion,
           arch::state::CompletionToken token) { return token; });
}

} // namespace Numerics::Diffusion
