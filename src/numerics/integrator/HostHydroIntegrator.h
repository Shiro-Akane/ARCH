/**
 * @file HostHydroIntegrator.h
 * @brief Shared Host block executor for Euler, SSPRK2 and SSPRK3 Hydro plans.
 *
 * Host block execution binds the shared driver/schedule/StageScheduler.h descriptors
 * to concrete state slots. The scheduler owns stage order, Shu-Osher weights,
 * flux-register weights and repair weights; the hydro interface performs patch
 * updates while callbacks synchronize halos, rotate storage and apply reflux at
 * the prescribed completion boundary.
 */

#pragma once

#include <algorithm>
#include <exception>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "amr/AMRControl.h"
#include "core/ArchPortability.h"
#include "data/FluidState.h"
#include "driver/schedule/StageScheduler.h"
#include "numerics/integrator/HydroBoundaryAuthority.h"
#include "numerics/integrator/HydroGeometryBinding.h"
#include "numerics/integrator/IHydroSolver.h"
#include "numerics/integrator/TimeIntegratorHelper.h"

template <arch::scheduler::HydroMethod Method>
struct HostHydroIntegrator
{
    static constexpr const char* method_tag() noexcept
    {
        using arch::scheduler::HydroMethod;
        if constexpr (Method == HydroMethod::Euler) return "Euler";
        else if constexpr (Method == HydroMethod::RK2) return "RK2";
        else return "RK3";
    }

    static std::string name()
    {
        using arch::scheduler::HydroMethod;
        if constexpr (Method == HydroMethod::Euler) return "Euler (1st Order)";
        else if constexpr (Method == HydroMethod::RK2) return "SSPRK2";
        else return "SSPRK3";
    }

    template <typename BCPolicy>
    static void solve(amr::AMRControl& amr_ctrl,
                      double dt,
                      BCPolicy& boundary_condition,
                      const arch::scheduler::StageBinding& binding,
                      const Physical::Gravity::IGravityPolicy* gravity,
                      const Numerics::IHydroSolver* hydro,
                      const NumericsConfig& num_cfg)
    {
        TimeIntegration::require_hydro_geometry_domain(amr_ctrl, boundary_condition, hydro);
        amr_ctrl.flux_register.Clear();
        const auto& active_blocks = amr_ctrl.tree->GetActiveBlocks();
        if (!active_blocks.empty()) {
            amr_ctrl.flux_register.EnsureSpecies(
                amr_ctrl.pool->GetBlock(active_blocks[0]).fluid_state.GetNumSpecies());
        }
        const int total_size = active_blocks.empty()
            ? 0
            : amr_ctrl.pool->GetBlock(active_blocks[0]).grid.GetTotalSize();

        using namespace arch::scheduler;
        using arch::state::StateSlot;
        if (binding.handles.size() != active_blocks.size())
            throw std::logic_error(
                std::string(method_tag()) + " scheduler handle count mismatch");

        const auto state_for = [](amr::Block& block, StateSlot slot) -> FluidState& {
            switch (slot) {
            case StateSlot::Current: return block.fluid_state;
            case StateSlot::Next: return block.state_next;
            case StateSlot::Scratch: return block.state_scratch;
            }
            throw std::logic_error(
                std::string(method_tag()) + " descriptor selected unknown slot");
        };

        const auto expected_rotation =
            supported_hydro_time_plan(Method).final_rotation;

        (void)execute_hydro_lane(
            binding.context, binding.handles, Method,
            [&](const StageDescriptor& descriptor,
                arch::state::CompletionToken token) {
                std::exception_ptr stage_failure;
                // Source preparation has finished. Capture the whole real
                // synchronous read domain before any OMP output/cache work;
                // this nonmoving metadata owner expires before publication.
                std::optional<arch::boundary::HostHydroBoundaryDomainAuthority> wall_domain;
                const arch::boundary::HostHydroBoundaryDomainAuthority* wall_domain_ptr = nullptr;
                if constexpr (std::is_same_v<std::remove_cvref_t<BCPolicy>, BCHandler>) {
                    wall_domain.emplace(boundary_condition, amr_ctrl, binding, descriptor);
                    wall_domain_ptr = &*wall_domain;
                }
#if ARCH_USE_OPENMP
#pragma omp parallel
#endif
                {
                    const int n_spec = active_blocks.empty()
                        ? 0
                        : amr_ctrl.pool->GetBlock(active_blocks[0]).fluid_state.GetNumSpecies();
                    std::vector<FluidVector> dU(total_size);
                    std::vector<double> d_spec(n_spec * total_size);

#if ARCH_USE_OPENMP
#pragma omp for schedule(dynamic)
#endif
                    for (std::size_t i = 0; i < active_blocks.size(); ++i) {
                        try {
                            amr::Block& b = amr_ctrl.pool->GetBlock(active_blocks[i]);
                            FluidState& old_state = state_for(b, descriptor.old_slot);
                            FluidState& input_state = state_for(b, descriptor.input_slot);
                            FluidState& output_state = state_for(b, descriptor.output_slot);
                            // The main-thread binding is borrowed explicitly by this OMP
                            // worker; wall authority expires with this patch-stage.
                            std::optional<arch::boundary::HostHydroBoundaryAuthority> wall;
                            if constexpr (std::is_same_v<std::remove_cvref_t<BCPolicy>, BCHandler>)
                                wall.emplace(*wall_domain_ptr, i, active_blocks[i], input_state, b.grid);
                            hydro->evaluate_patch(
                                &amr_ctrl, active_blocks[i], input_state, b.grid, dt, dU, d_spec,
                                gravity, num_cfg, descriptor.flux_register_weight, nullptr,
                                wall ? &*wall : nullptr);
                            hydro->update_patch(
                                old_state, input_state, output_state, dU, d_spec, b.grid,
                                descriptor.old_weight, descriptor.update_weight, num_cfg, nullptr);
                        } catch (...) {
#if ARCH_USE_OPENMP
#pragma omp critical(arch_hydro_failure)
#endif
                            {
                                if (!stage_failure) stage_failure = std::current_exception();
                            }
                        }
                    }
                }
                // All workers have joined, including on numerical rejection.
                // Complete-domain identity still gates publication; retain the
                // original first numerical exception if both fail.
                try {
                    if (wall_domain_ptr) wall_domain_ptr->require_complete_domain();
                } catch (...) {
                    if (!stage_failure) stage_failure = std::current_exception();
                }
                if (stage_failure) std::rethrow_exception(stage_failure);
                return token;
            },
            [&](StateSlot output, arch::state::StateVersion,
                arch::state::CompletionToken token) {
                if constexpr (Method == HydroMethod::Euler) {
                    if (output == StateSlot::Scratch)
                        throw std::logic_error(
                            "Euler ghost exchange does not use Scratch output");
                }
                // Current names the actual post-reflux slot. Resolve before
                // either write so invalid slots cannot partially apply BC.
                const auto output_member =
                    TimeIntegration::hydro_boundary_state_member(output);
                TimeIntegration::synchronize_domain_boundary(
                    amr_ctrl, boundary_condition, output_member, binding.handles);
                return token;
            },
            [&](arch::state::SlotRotation rotation) {
                if (rotation.current_from != expected_rotation.current_from
                    || rotation.next_from != expected_rotation.next_from
                    || rotation.scratch_from != expected_rotation.scratch_from) {
                    throw std::logic_error(
                        std::string(method_tag()) + " physical rotation descriptor mismatch");
                }
                if (rotation.current_from == StateSlot::Next
                    && rotation.next_from == StateSlot::Current
                    && rotation.scratch_from == StateSlot::Scratch) {
#if ARCH_USE_OPENMP
#pragma omp parallel for schedule(dynamic)
#endif
                    for (std::size_t i = 0; i < active_blocks.size(); ++i) {
                        amr::Block& b = amr_ctrl.pool->GetBlock(active_blocks[i]);
                        std::swap(b.fluid_state, b.state_next);
                    }
                } else if (rotation.current_from == StateSlot::Scratch
                           && rotation.next_from == StateSlot::Next
                           && rotation.scratch_from == StateSlot::Current) {
#if ARCH_USE_OPENMP
#pragma omp parallel for schedule(dynamic)
#endif
                    for (std::size_t i = 0; i < active_blocks.size(); ++i) {
                        amr::Block& b = amr_ctrl.pool->GetBlock(active_blocks[i]);
                        std::swap(b.fluid_state, b.state_scratch);
                    }
                } else {
                    throw std::logic_error(
                        std::string(method_tag()) + " unsupported physical slot rotation");
                }
            },
            [&](const HydroPlan&, StateSlot,
                arch::state::CompletionToken token) {
                amr_ctrl.ApplyReflux(dt, &amr::Block::fluid_state);
                TimeIntegration::accept_reflux_state(amr_ctrl, num_cfg);
                return token;
            });
    }
};

using SolverEuler = HostHydroIntegrator<arch::scheduler::HydroMethod::Euler>;
using SolverRK2 = HostHydroIntegrator<arch::scheduler::HydroMethod::RK2>;
using SolverRK3 = HostHydroIntegrator<arch::scheduler::HydroMethod::RK3>;
