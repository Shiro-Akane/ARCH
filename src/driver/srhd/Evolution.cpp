/**
 * @file Evolution.cpp
 * @brief Bind one SRHD executor after preflight, run accepted SRHD steps,
 * and publish only a recovered current state. No model selection in stages.
 */
#include "driver/srhd/Evolution.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include "core/config/ConfigurationIdentity.h"
#include "core/config/RuntimeConfiguration.h"
#include "core/files/RunIdentity.h"
#include "driver/dispatch/ExecutionPreflight.h"
#include "driver/schedule/DriverControl.h"
#include "driver/srhd/Step.h"
#if ARCH_REGISTER_SRHD_CUDA
#include "driver/srhd/Device.h"
#endif
#include "interface/ProblemGenerator.h"
#include "io/chk/CheckpointCompatibility.h"
#include "io/srhd/Publication.h"
#include "physics/eos/eosdispatch.h"

namespace arch::srhd {
namespace {

io::sr::Frame snapshot(const amr::AMRControl& mesh, const Material& material, SrState model, const Executor& step)
{
    io::sr::Frame out;
    for (int id : mesh.tree->GetActiveBlocks()) {
        const auto& block = mesh.pool->GetBlock(id);
        const auto& grid = block.grid;
        const auto slot = model.read(block.fluid_state, grid.GetTotalSize());
        out.level.push_back(block.level);
        out.logical.push_back(block.logical_x1);
        for (int i = grid.Is(); i < grid.Ie(); ++i) {
            const int idx = grid.GetIndex(i);
            const auto u = slot.load(idx);
            if (material.helm) out.composition.push_back(Fractions::load(slot,idx));
            const auto x = material.helm ? out.composition.back() : Fractions{};
            const double Q = material.conducting() ? step.accepted_heat(id,i-grid.Is()) : 0;
            const auto v = material.recover(u,x,Q);
            if (material.conducting()) {
                const auto kappa = material.coefficients(v,x).conductivity;
                if (!std::isfinite(c*Q) || !(kappa>0) || !std::isfinite(kappa))
                    throw std::runtime_error("Invalid SRHD heat flux or conductivity at publication.");
                out.heat.push_back(Q);
                out.conductivity.push_back(kappa);
            }
            if (!std::isfinite(slot.enuc(idx)))
                throw std::runtime_error("Non-finite ENUC in the SRHD output state.");
            out.cells.push_back(u);
            out.primitives.push_back(v);
            out.enuc.push_back(slot.enuc(idx));
        }
    }
    return out;
}

void restore(amr::AMRControl& mesh, const SimConfig& cfg, SrState model, const io::sr::Frame& frame, Executor& step)
{
    const std::vector<std::uint32_t> inactive(frame.level.size());
    mesh.tree->LoadLeafGrid(cfg,frame.composition.empty() ? 0 : Fractions::count,
                            frame.level,frame.logical,inactive,inactive);
    std::size_t row = 0, cell = 0;
    for (int id : mesh.tree->GetActiveBlocks()) {
        auto& block = mesh.pool->GetBlock(id);
        if (frame.level.at(row) != block.level || frame.logical.at(row) != block.logical_x1)
            throw std::invalid_argument("SRHD checkpoint leaf order is inconsistent with its topology.");
        ++row;
        const auto& grid = block.grid;
        const auto slot = model.write(block.fluid_state, grid.GetTotalSize());
        for (int i = grid.Is(); i < grid.Ie(); ++i, ++cell) {
            if (cfg.physics.diffusion.use_diffusion) step.restore_heat(id,i-grid.Is(),frame.heat.at(cell));
            slot.store(grid.GetIndex(i), frame.cells.at(cell));
            slot.set_enuc(grid.GetIndex(i), frame.enuc.at(cell));
            if (!frame.composition.empty()) frame.composition.at(cell).store(slot,grid.GetIndex(i));
        }
    }
}

} // namespace

static void run_bound(const Material& material, std::string_view fingerprint,
             ProblemGenerator& problem, const config::RuntimeConfiguration& runtime,
            const dispatch::ExecutionPreflight& preflight, dispatch::StartupOrder& order,
            const std::function<void()>& open_output)
{
    using dispatch::StartupEvent;
    const auto& cfg = runtime.config();
    const auto& species = runtime.species();
    const auto& plan = preflight.plan;
    const auto model = SrState::bind(cfg.physics.hydro_model, plan.hydro_model, species.count());
    const bool burn = cfg.physics.burn.use_burn;
    const auto provenance = io::make_checkpoint_provenance(cfg,species,plan.eos,burn,
        burn ? cfg.physics.burn.network_name : "none",false,fingerprint);
    auto identity = config::make_plot_source_identity(cfg, provenance, plan, preflight.backend.resolved_backend);
    identity.run_id = core::new_run_identity();
    order.record(StartupEvent::Constructed);

    RunState run;
    std::optional<io::sr::Resume> saved;
    if (cfg.io.restart) {
        saved = io::sr::read(cfg, identity);
        for (std::size_t i=0; i<saved->frame.cells.size(); ++i) {
            const auto u = saved->frame.cells[i];
            const double Q=material.conducting() ? saved->frame.heat.at(i) : 0;
            (void)material.recover(u,burn ? saved->frame.composition.at(i) : Fractions{},Q);
        }
        for (double rate : saved->frame.enuc)
            if (!std::isfinite(rate)) throw std::invalid_argument("Invalid SRHD restart ENUC.");
        run = saved->run;
    }
    const int capacity = cfg.grid.amr_max_blocks > 0 ? cfg.grid.amr_max_blocks : 10000;
    amr::AMRControl mesh(capacity, cfg.grid.dim);
    std::unique_ptr<Executor> executor;
    if (preflight.backend.resolved_backend==dispatch::ComputeBackend::Cpu)
        executor=std::make_unique<Step>(cfg,material,model,capacity);
#if ARCH_REGISTER_SRHD_CUDA
    else if (preflight.backend.resolved_backend==dispatch::ComputeBackend::Cuda)
        executor=make_device_executor(cfg,material,model,preflight.backend.device.ordinal);
#endif
    else throw std::logic_error("SRHD resolved backend has no linked executor.");
    auto& step=*executor;
    if (saved) {
        restore(mesh, cfg, model, saved->frame,step);
        mesh.tree->ConfigureRefinementSpecies(cfg.amr,species);
        saved.reset();
        step.import_state(mesh);
    } else {
        mesh.tree->InitRootGrid(cfg, species.count());
        mesh.tree->ConfigureRefinementSpecies(cfg.amr,species);
        problem.InitializeData(mesh,cfg,species,{plan.eos,plan.hydro_model,material.helm});
        step.import_state(mesh);
        for (int pass = 0; pass < cfg.amr.lrefinemax; ++pass)
            if (!step.initial_pass(mesh)) break;
        run.dt_burn = 1.e99;
    }
    order.record(StartupEvent::Allocated);
    SimulationController ctrl(cfg, run);
    open_output();
    order.record(StartupEvent::Running);
    // Wall time at the existing completion points. Never introduce a device
    // fence for profiling. Count the grid on which the accepted step began.
    using Clock = std::chrono::steady_clock;
    using Seconds = std::chrono::duration<double>;
    Seconds output{}, timestep{}, advance{};
    std::uint64_t updates = 0;
    const auto publish = [&](bool plot, bool checkpoint) {
        if (!plot && !checkpoint) return;
        const auto started = Clock::now();
        step.export_state(mesh);
        const auto frame = snapshot(mesh, material, model,step);
        run.time = ctrl.t_current;
        run.step = ctrl.step_count;
        run.dt_old = run.step ? ctrl.dt_old : 0;
        run.plt_idx = ctrl.plt_file_index;
        run.chk_idx = ctrl.chk_file_index;
        if (plot) {
            io::sr::plot(cfg, mesh, frame, run, identity);
            run.plt_idx = ++ctrl.plt_file_index;
        }
        if (checkpoint) {
            io::sr::checkpoint(cfg, frame, run, identity);
            ++ctrl.chk_file_index;
        }
        output += Clock::now() - started;
    };
    if (ctrl.should_write_initial_output()) publish(true, true);
    ctrl.print_header(burn,false);
    int retries = 0;
    while (!ctrl.is_finished()) {
        bool plt, chk;
        ctrl.check_io(plt, chk);
        publish(plt, chk);
        const auto cells = mesh.tree->GetActiveBlocks().size() * amr::BLOCK_NX;
        const auto started = Clock::now();
        const double hydro = step.courant(mesh, cfg.numerics.cfl);
        const auto ready = Clock::now();
        timestep += ready - started;
        double dt = ctrl.sync_dt(ctrl.calculate_next_dt(hydro,run.dt_burn));
        for (int trial = 0; ; ++trial) {
            try {
                const bool adapt = cfg.amr.lrefinemax > 0
                    && (ctrl.step_count+1) % cfg.amr.regrid_interval == 0;
                step.advance(mesh, dt, adapt);
                break;
            } catch (const std::domain_error& error) {
                if (trial >= 12 || 0.5*dt < cfg.numerics.dt_min || !(ctrl.t_current+0.5*dt > ctrl.t_current))
                    throw;
                if (retries==0)
                    std::cerr << "[SRHD] First rejected trial at step " << ctrl.step_count+1
                              << ", dt=" << dt << ". " << error.what()
                              << " Retrying with half the time step.\n";
                dt *= 0.5;
                ctrl.dt_old = dt;
                ++retries;
            }
        }
        advance += Clock::now() - ready;
        updates += cells;
        ctrl.advance(dt);
        run.dt_burn = step.statistics().dt_burn;
        ctrl.print_step(dt,hydro,run.dt_burn,0,burn,false);
    }
    if (ctrl.step_count > run.step) publish(true, true);
    step.report();
    std::cout << "[SRHD timing] cell_updates=" << updates << " courant_s=" << timestep.count()
              << " advance_s=" << advance.count() << " output_s=" << output.count() << "\n";
    const auto& stats = step.statistics();
    std::cout << "[SRHD] faces=" << stats.faces << " interfaces=" << stats.interfaces
              << " regrids=" << stats.regrids << " refined=" << stats.refined
              << " coarsened=" << stats.coarsened << " limited=" << stats.limited
              << " constant=" << stats.constant << "\n";
    if (burn)
        std::cout << "[SRHD] reaction_calls=" << stats.reaction_calls << " skipped=" << stats.skipped
                  << " accepted_substeps=" << stats.substeps << " rejected_substeps=" << stats.rejected_substeps
                  << " corrections=" << stats.iterations << " peak_release=" << stats.peak_release
                  << " worst_be_residual=" << stats.max_residual << " cache_hits=0\n";
    if (material.conducting())
        std::cout << "[SRHD] diffusion=sr_heat_rk2 heat_stages=" << stats.heat_stages
                  << " heat_points=" << stats.heat_points << " heat_interfaces=" << stats.heat_interfaces
                  << " min_conductivity=" << (stats.heat_points ? stats.min_conductivity : 0.)
                  << " peak_face_heat_flux=" << stats.max_face_flux
                  << " peak_conductivity=" << stats.conductivity << " peak_heat_flux=" << stats.max_heat_flux
                  << " max_heat_speed=" << stats.max_heat_speed
                  << " max_relaxation_cfl=" << stats.max_relaxation_cfl << "\n";
    std::cout << "[SRHD] Accepted steps=" << ctrl.step_count << " time=" << ctrl.t_current
              << " rejected=" << retries << " repairs=0\n";
}

void evolve(ProblemGenerator& problem, const config::RuntimeConfiguration& runtime,
            const dispatch::ExecutionPreflight& preflight, dispatch::StartupOrder& order,
            const std::function<void()>& open_output)
{
    // One table owner and a checked digest cover initialization, recovery,
    // burning and publication. The borrowed view never escapes this scope.
    const auto& cfg = runtime.config();
    const auto& species = runtime.species();
    EOSDispatcher::dispatch_eos(preflight.plan.eos,cfg,species,
        [&](const auto& eos, std::string_view fingerprint) {
            const Material material(cfg,species,Material::borrow_helm(eos));
            run_bound(material,fingerprint,problem,runtime,preflight,order,open_output);
        });
}

} // namespace arch::srhd
