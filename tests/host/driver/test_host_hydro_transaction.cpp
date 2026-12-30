/** @file test_host_hydro_transaction.cpp
 * @brief Host boundary authority and shared Runtime CPU/Device Hydro routes.
 * Preserve actual fields, three slots and metadata on rejected preflight.
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <memory>
#include <iostream>
#include <iomanip>
#include <numbers>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "physics/boundary/PhysicalBoundaryHandler.h"
#include "amr/AMRControl.h"
#include "driver/schedule/DriverControl.h"
#include "driver/schedule/StageScheduler.h"
#include "driver/stages/DriverMacroStep.h"
#include "FakeBackend.h"
#include "driver/stages/DriverStages.h"
#if ARCH_CUDA_BUILD_ENABLED
#include "cuda/runtime/CudaBackend.h"
#include <cuda_runtime_api.h>
#endif
#include "numerics/burnsolver/BurnerHandle.h"
#include "numerics/burnsolver/ode/ode_be-nr.h"
#include "numerics/linalg/DenseWrap.h"
#include "physics/network/iso7/NetIso7.h"
#include "numerics/flux/FluxHLLC.h"
#include "numerics/integrator/HostHydroIntegrator.h"
#include "numerics/integrator/HydroSolverImpl.h"
#include "numerics/reconstruction/Reconstruction.h"
#include "physics/boundary/BoundaryDiagnostics.h"
#include "physics/boundary/UserBoundary.h"
#include "physics/eos/IdealGas.h"
#include "physics/gravity/GravityDispatch.h"
#include "physics/gravity/GravityExecution.h"
#include "physics/gravity/self/SelfGravity.h"
#include "driver/stages/GravityStage.h"
#include <filesystem>
#include <functional>
#include <fstream>
#include <sstream>

namespace {
using namespace arch;
using state::StateSlot;
using scheduler::StageDescriptor;
using Field=std::vector<double> FluidState::*;
constexpr std::array<Field,7> fields{&FluidState::rho,&FluidState::mom_u,&FluidState::mom_v,
    &FluidState::mom_w,&FluidState::eng,&FluidState::enuc_rate,&FluidState::mass_fractions};
void require(bool okay,const char* text){if(!okay)throw std::runtime_error(text);}
bool bits(double a,double b){return std::bit_cast<std::uint64_t>(a)==std::bit_cast<std::uint64_t>(b);}
bool bits(const std::vector<double>& a,const std::vector<double>& b){
    return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](double a,double b){return bits(a,b);});
}
bool repairs_equal(const state::RepairBudget& a,const state::RepairBudget& b){
    return bits(a.values,b.values)&&a.block_uid==b.block_uid&&a.stage==b.stage
        &&bits(a.time,b.time)&&std::equal(std::begin(a.position),std::end(a.position),std::begin(b.position),
            [](double a,double b){return bits(a,b);});
}
std::array<FluidState*,3> slots(amr::Block& b){return {&b.fluid_state,&b.state_next,&b.state_scratch};}
/** Preserve the pre-step allocation/alias identities independently of the transaction implementation. */
struct FieldWitness {
    int id;
    std::array<FluidState,3> values;
    std::array<std::array<const double*,7>,3> addresses{};
    std::array<std::optional<boundary::BoundaryFluxCaptureStorage>,3> captures;
    explicit FieldWitness(amr::Block& block,int pool_id)
        : id(pool_id),values{block.fluid_state,block.state_next,block.state_scratch} {
        auto live=slots(block);
        for(int s=0;s<3;++s) {
            for(int f=0;f<7;++f)addresses[s][f]=(live[s]->*fields[f]).data();
            if(live[s]->boundary_flux_capture)captures[s]=*live[s]->boundary_flux_capture;
        }
    }
    /** Check all seven arrays, original slot mapping, receipts and original mutable alias pointees. */
    void matches(amr::AMRControl& control,bool address_check=true) const {
        const auto live=slots(control.pool->GetBlock(id));
        for(int s=0;s<3;++s) {
            const auto& a=*live[s];const auto& b=values[s];
            require(a.n_species_==b.n_species_&&a.block_total_size_==b.block_total_size_,"slot scalar layout changed");
            for(int f=0;f<7;++f) {
                require(bits(a.*fields[f],b.*fields[f]),"slot field payload changed");
                if(address_check)require((a.*fields[f]).data()==addresses[s][f],"original field allocation/slot mapping changed");
            }
            require(repairs_equal(a.stage_repairs,b.stage_repairs),"slot repair receipt/provenance changed");
            if(address_check)require(a.diffusion_boundary==b.diffusion_boundary,"immutable diffusion pointer changed");
            if(address_check)require(a.boundary_flux_capture==b.boundary_flux_capture,"capture nullness/alias/pointee changed");
            require(bool(a.boundary_flux_capture)==bool(captures[s]),"capture presence changed");
            if(captures[s]) {
                const auto& actual=*a.boundary_flux_capture;const auto& saved=*captures[s];
                for(int face=0;face<6;++face) {
                    require(bits(actual.stage[face],saved.stage[face]),"capture stage planes changed");
                    require(bits(actual.initial[face],saved.initial[face]),"capture initial planes changed");
                }
                require(bits(actual.weight,saved.weight)&&bits(actual.initial_weight,saved.initial_weight)
                    &&actual.save_initial==saved.save_initial,"capture weights/flags changed");
            }
        }
    }
};
std::vector<FieldWitness> capture_fields(amr::AMRControl& c){
    std::vector<FieldWitness> out;
    for(int id:c.tree->GetActiveBlocks())out.emplace_back(c.pool->GetBlock(id),id);
    return out;
}

/** Execute production Euler with the actual Runtime-bound scheduler. */
void selected_euler(amr::AMRControl& c,double dt,BCHandler& bc,const scheduler::StageBinding& binding,
    const Physical::Gravity::IGravityPolicy* gravity,const Numerics::IHydroSolver* hydro,const NumericsConfig& n){
    SolverEuler::solve(c,dt,bc,binding,gravity,hydro,n);
}
/** Execute production SSPRK2 with the actual Runtime-bound scheduler. */
void selected_rk2(amr::AMRControl& c,double dt,BCHandler& bc,const scheduler::StageBinding& binding,
    const Physical::Gravity::IGravityPolicy* gravity,const Numerics::IHydroSolver* hydro,const NumericsConfig& n){
    SolverRK2::solve(c,dt,bc,binding,gravity,hydro,n);
}
void selected_rk3(amr::AMRControl& c,double dt,BCHandler& bc,const scheduler::StageBinding& binding,
    const Physical::Gravity::IGravityPolicy* gravity,const Numerics::IHydroSolver* hydro,const NumericsConfig& n){
    SolverRK3::solve(c,dt,bc,binding,gravity,hydro,n);
}
/** Freeze a method-specific configuration before the Runtime borrows it. */
SimConfig settings(dispatch::TimeIntegratorId method){
    SimConfig c;c.grid.dim=2;c.grid.geometry="cartesian";c.grid.nblockx1=2;c.grid.nblockx2=1;c.grid.nblockx3=0;
    c.grid.amr_max_blocks=8;c.grid.x1_min=1.;c.grid.x1_max=3.;c.grid.x2_min=-1.;c.grid.x2_max=1.;
    c.amr.lrefinemin=0;c.amr.lrefinemax=0;
    switch(method) {
        case dispatch::TimeIntegratorId::Euler:c.numerics.time_integrator="Euler";break;
        case dispatch::TimeIntegratorId::Rk2:c.numerics.time_integrator="RK2";break;
        case dispatch::TimeIntegratorId::Rk3:c.numerics.time_integrator="RK3";break;
        default:throw std::invalid_argument("unsupported fixture Hydro method");
    }
    c.numerics.sml_rho=1.e-20;c.numerics.min_eint=1.e-20;c.numerics.max_eint=1.e99;

    return c;
}
/** The closed metadata role cannot be confused with a surface or survive a move.
 * The ordinary frame borrows actual arrays and local geometry without granting
 * scheduler or wall authority.
 */
void hydro_input_frame_metadata_roles() {
    SimConfig ordinary=settings(dispatch::TimeIntegratorId::Euler);
    ordinary.grid.geometry="cartesian";
    amr::AMRControl control{8,2};control.tree->InitRootGrid(ordinary,1);
    auto& actual=control.pool->GetBlock(control.tree->GetActiveBlocks().front());
    BCHandler handler(ordinary);handler.configure_stage(2.,boundary::BoundaryPurpose::Hydro);
    auto frame=handler.capture_hydro_input_frame(actual.fluid_state,actual.grid,2.);
    handler.require_hydro_input_frame(frame,actual.fluid_state,actual.grid,2.);
    actual.grid.x1_max=std::nextafter(actual.grid.x1_max,std::numeric_limits<double>::infinity());
    bool rejected=false;
    try{handler.require_hydro_input_frame(frame,actual.fluid_state,actual.grid,2.);}
    catch(const std::logic_error&){rejected=true;}
    require(rejected,"ordinary Hydro metadata accepted changed physical bounds");
}

/** Ordinary authority borrows real builtin ghosts and the actual Tree/ledger.
 * The configured integer roots independently fix external versus internal sides;
 * the domain frame checks actual boundary metadata before patch execution.
 */
void ordinary_hydro_domain_root_faces() {
    for(int dim:{1,2,3}) {
        SimConfig config;config.grid.dim=dim;config.grid.geometry="cartesian";
        config.grid.x1_min=1.;config.grid.x1_max=3.;
        config.grid.x2_min=-1.;config.grid.x2_max=1.;
        config.grid.x3_min=-1.;config.grid.x3_max=1.;
        config.grid.nblockx1=2;config.grid.nblockx2=dim>=2?1:0;config.grid.nblockx3=dim==3?1:0;
        config.grid.x1l_boundary_type=config.grid.x1r_boundary_type="reflecting";
        config.grid.x2l_boundary_type=config.grid.x2r_boundary_type="reflecting";
        config.grid.x3l_boundary_type=config.grid.x3r_boundary_type="reflecting";
        config.grid.amr_max_blocks=8;config.amr.lrefinemin=config.amr.lrefinemax=0;
        amr::AMRControl control{8,dim};control.tree->InitRootGrid(config,1);
        SpeciesManager species;species.add_species("X",1.,1.,1.4,1.);
        IdealGas eos(1.4,species);BCHandler boundary_handler(config);
        boundary_handler.configure_stage(2.,boundary::BoundaryPurpose::Hydro);
        const auto& ids=control.tree->GetActiveBlocks();
        require(ids.size()==2,"ordinary domain fixture lacks two actual root leaves");
        topology::TopologyIdentityRegistry topology{{dim,{2,1,1},0}};
        std::vector<topology::TopologyObservation> observations;
        for(int id:ids) {
            auto& b=control.pool->GetBlock(id);
            observations.push_back({id,{dim,b.level,b.logical_x1,b.logical_x2,b.logical_x3}});
            for(int cell=0;cell<b.grid.GetTotalSize();++cell) {
                b.fluid_state.set(cell,{2.,0.,0.,0.,20.});b.fluid_state.X(0,cell)=1.;
            }
            boundary_handler.apply(b.fluid_state,b.grid);
        }
        std::vector<amr::BlockHandle> handles;
        auto proposed=topology.stage_adoption(observations);
        topology.commit_after_success(std::move(proposed),[&](const auto& value){handles=value.handles_in_observation_order;});
        control.BindActiveHandles(handles);
        state::StateResidencyLedger ledger{handles.front().epoch};scheduler::MonotonicSchedulerClock clock;
        scheduler::StageExecutionContext context{state::ExecutionSide::Host,ledger,clock};
        context.step_start_time=2.;context.step_dt=.125;
        scheduler::StageBinding binding{context,handles};
        const auto stage=scheduler::supported_hydro_time_plan(scheduler::HydroMethod::Euler).stages.front();
        const auto publication=clock.next_publication();
        for(std::size_t n=0;n<ids.size();++n) {
            auto& b=control.pool->GetBlock(ids[n]);
            for(int k=b.grid.Ks();k<b.grid.Ke();++k)for(int j=b.grid.Js();j<b.grid.Je();++j)
                for(int i=b.grid.Is();i<b.grid.Ie();++i) {
                    const int index=b.grid.GetIndex(i,j,k);
                    require(eos.get_pressure(b.fluid_state.get(index),&b.fluid_state.X(0,index))>0.,
                        "ordinary physical fixture failed its actual IdealGas input");
                }
            ledger.register_block(handles[n],publication.version,publication.completion);
            ledger.publish_ghost({handles[n],StateSlot::Current},state::ExecutionSide::Host,
                publication.version,clock.next_completion());
        }
        boundary::HostHydroBoundaryDomainAuthority domain(boundary_handler,control,binding,stage);
        for(std::size_t n=0;n<ids.size();++n) {
            auto& b=control.pool->GetBlock(ids[n]);
            boundary::HostHydroBoundaryAuthority patch(domain,n,b.id,b.fluid_state,b.grid);
            const auto walls=patch.require_view(&control,b.id,b.fluid_state,b.grid);
            require(walls.reflecting[0]==(b.logical_x1==0)
                &&walls.reflecting[1]==(b.logical_x1==1),"ordinary wall identity guessed an internal root face");
            for(int axis=1;axis<3;++axis)
                require(walls.reflecting[2*axis]==(axis<dim)&&walls.reflecting[2*axis+1]==(axis<dim),
                    "ordinary wall identity lost an active side or granted an inactive side");
        }
        domain.require_complete_domain();
        // Reuse this genuine ordinary frame for all three refusal categories.
        // The wrong-chart check precedes allocation/EOS in the concrete solver;
        // version and stage-clock faults reach its original require_view gate.
        auto& actual=control.pool->GetBlock(ids.front());
        boundary::HostHydroBoundaryAuthority patch(domain,0,actual.id,actual.fluid_state,actual.grid);
        Numerics::HydroSolverImpl<IdealGas,FluxHLLC<PCMReconstruction>> ordinary_solver(eos);
        std::vector<FluidVector> dU(actual.grid.GetTotalSize(),FluidVector{7.,11.,13.,17.,19.});
        std::vector<double> d_spec(actual.grid.GetTotalSize(),23.);
        const auto original_dU=dU;const auto original_spec=d_spec;
        const auto original_fields=capture_fields(control);
        const auto original_register=control.flux_register.snapshot_host();
        const auto unchanged=[&]{
            require(dU.size()==original_dU.size()&&bits(d_spec,original_spec),
                "ordinary refusal changed output extent/species scratch");
            for(std::size_t index=0;index<dU.size();++index) {
                const auto& now=dU[index];const auto& prior=original_dU[index];
                require(bits(now.rho,prior.rho)&&bits(now.mom_u,prior.mom_u)
                    &&bits(now.mom_v,prior.mom_v)&&bits(now.mom_w,prior.mom_w)
                    &&bits(now.eng,prior.eng),
                    "ordinary refusal mutated divergence sentinel");
            }
            for(const auto& witness:original_fields)witness.matches(control);
            require(control.flux_register.host_snapshot_matches(original_register),
                "ordinary refusal mutated original flux register");
        };
        const auto evaluate=[&](const Numerics::IHydroSolver& solver){
            solver.evaluate_patch(&control,actual.id,actual.fluid_state,actual.grid,.125,
                dU,d_spec,nullptr,config.numerics,1.,nullptr,&patch);
        };
        {
            // A genuine later Host publication invalidates the original ghosts.
            // Restore only this test's prepared metadata lease after observing
            // that both consumers leave the deliberately faulty ledger untouched.
            auto before=ledger.snapshot_metadata(arch::state::ExecutionSide::Host);ledger.freeze_metadata_snapshot(before);
            const auto token=clock.last_token(),version=clock.last_version();
            const auto changed=clock.next_publication();
            ledger.publish_interior({handles.front(),StateSlot::Current},state::ExecutionSide::Host,
                changed.version,changed.completion);
            const auto faulty=ledger.inspect({handles.front(),StateSlot::Current});
            bool view_refused=false,solver_refused=false;
            try{(void)patch.require_view(&control,actual.id,actual.fluid_state,actual.grid);}
            catch(const std::logic_error& error){
                view_refused=std::string(error.what())=="Hydro wall domain input publication changed";
                if(!view_refused)throw;
            }
            try{evaluate(ordinary_solver);}catch(const std::logic_error& error){
                solver_refused=std::string(error.what())=="Hydro wall domain input publication changed";
                if(!solver_refused)throw;
            }
            require(view_refused&&solver_refused,"ordinary authority reused a stale readable version");unchanged();
            const auto after=ledger.inspect({handles.front(),StateSlot::Current});
            require(after.interior.version==faulty.interior.version
                &&after.interior.completion==faulty.interior.completion
                &&after.ghost.residency==faulty.ghost.residency
                &&after.ghost_source_version==faulty.ghost_source_version
                &&clock.last_token()==changed.completion.value&&clock.last_version()==changed.version.value,
                "stale-version refusal rewrote the presented ledger/clock fault");
            ledger.restore_metadata_snapshot_noexcept(before);ledger.release_metadata_snapshot(before);
            clock=scheduler::MonotonicSchedulerClock(token,version);
            (void)patch.require_view(&control,actual.id,actual.fluid_state,actual.grid);
        }
        {
            // Actual stage input time is the authority's frozen clock datum;
            // its monotone completion counter is not an immutable authority key.
            const auto before=ledger.snapshot_metadata(arch::state::ExecutionSide::Host);const auto start=context.step_start_time;
            const auto token=clock.last_token(),version=clock.last_version();
            context.step_start_time=std::nextafter(start,std::numeric_limits<double>::infinity());
            bool view_refused=false,solver_refused=false;
            try{(void)patch.require_view(&control,actual.id,actual.fluid_state,actual.grid);}
            catch(const std::logic_error& error){
                view_refused=std::string(error.what())=="Hydro wall domain stage/context changed";
                if(!view_refused)throw;
            }
            try{evaluate(ordinary_solver);}catch(const std::logic_error& error){
                solver_refused=std::string(error.what())=="Hydro wall domain stage/context changed";
                if(!solver_refused)throw;
            }
            require(view_refused&&solver_refused,"ordinary authority ignored the changed actual stage clock");unchanged();
            require(ledger.metadata_snapshot_matches(before)&&clock.last_token()==token&&clock.last_version()==version,
                "stage-clock refusal changed publication metadata");
            context.step_start_time=start;
            (void)patch.require_view(&control,actual.id,actual.fluid_state,actual.grid);
        }
        domain.require_complete_domain();
        config.grid.x1l_boundary_type="outflow";bool rejected=false;
        try{domain.require_complete_domain();}catch(const std::logic_error&){rejected=true;}
        require(rejected,"ordinary domain accepted a changed raw BC policy token");
    }
}


/** Execute the actual ordinary reflecting Runtime route for each selected method.
 * Root-drift negatives snapshot after legitimate ghost preparation: they prove
 * preflight rejection, not a nonexistent ordinary macro transaction rollback.
 */
void ordinary_runtime_wall_routes() {
    const std::array<std::pair<dispatch::TimeIntegratorId,driver::IntegratorSolve>,3> methods{{
        {dispatch::TimeIntegratorId::Euler,selected_euler},
        {dispatch::TimeIntegratorId::Rk2,selected_rk2},
        {dispatch::TimeIntegratorId::Rk3,selected_rk3}}};
    for(const auto& [method,integrator]:methods)for(bool root_drift:{false,true}) {
        auto config=settings(method);config.grid.dim=1;config.grid.geometry="cartesian";
        config.grid.nblockx2=0;
        config.grid.x1l_boundary_type=config.grid.x1r_boundary_type="reflecting";
        SpeciesManager species;species.add_species("X",1.,1.,1.4,1.);
        IdealGas eos(1.4,species);amr::AMRControl control{8,1};
        control.tree->InitRootGrid(config,1);control.flux_register.EnsureSpecies(1);
        for(int id:control.tree->GetActiveBlocks()) {
            auto& block=control.pool->GetBlock(id);
            for(auto* slot:slots(block))for(int index=0;index<block.grid.GetTotalSize();++index) {
                slot->set(index,{2.,0.,0.,0.,20.});slot->X(0,index)=1.;
            }
        }
        RunState start;start.repairs.reset(1);
        SimulationController controller(config,start);BCHandler bc(config);bc.bind(eos,species);
        driver::DriverRuntime runtime(control,bc,config,species,controller);
        runtime.initialize_topology();auto context=runtime.stage_context();
        context.step_start_time=2.;context.step_dt=.125;
        context.boundary_start_time=2.;context.boundary_step_dt=.125;
        context.configure_boundary_context=[&](double time,boundary::BoundaryPurpose purpose){bc.configure_stage(time,purpose);};
        std::vector<FieldWitness> prepared;
        context.physical_boundary_preparation=[&](StateSlot slot,double time,boundary::BoundaryPurpose purpose){
            bc.configure_stage(time,purpose);runtime.ensure_fluid_ghosts(slot);
            if(root_drift) {
                prepared=capture_fields(control);
                config.grid.x1_max=std::nextafter(config.grid.x1_max,std::numeric_limits<double>::infinity());
            }
        };
        Numerics::HydroSolverImpl<IdealGas,FluxHLLC<PCMReconstruction>> hydro(eos);
        dispatch::ResolvedExecutionPlan plan{};plan.time_integrator=method;
        driver::DriverStageWorkspace workspace;bool rejected=false;
        {
            try{driver::advance_hydro(runtime,workspace,context,&plan,context.step_dt,
                integrator,nullptr,&hydro);}
            catch(const std::logic_error& error){
                if(!root_drift)throw;
                // The exact Tree/config root owner must reject before patch mathematics.
                const std::string text=error.what();
                rejected=text.find("root")!=std::string::npos||text.find("configuration")!=std::string::npos;
                if(!rejected)throw;
            }
        }
        require(rejected==root_drift,"ordinary wall route lost its real root gate");
        if(root_drift) {
            require(prepared.size()==runtime.handles().size(),"negative never reached real ghost preparation");
            for(const auto& witness:prepared)witness.matches(control);
        } else {
            for(int id:control.tree->GetActiveBlocks()) {
                const auto& block=control.pool->GetBlock(id);
                for(int i=block.grid.Is();i<block.grid.Ie();++i) {
                    const auto index=block.grid.GetIndex(i,block.grid.Js(),block.grid.Ks());
                    const double fraction=block.fluid_state.X(0,index);
                    require(eos.get_pressure(block.fluid_state.get(index),&fraction)>0.,
                        "ordinary reflected actual Hydro output rejected selected EOS");
                }
            }
        }
    }
}

/** Observe actual gravity backend allocation/work without changing its math.
 * The disabled factory creates no field owner; its allocation counter stays
 * zero through the same Runtime path used by active policies.
 */
class GravityAllocationWitness final:public multigrid::CompositeExecution {
    std::shared_ptr<multigrid::CompositeExecution> owner_;
public:
    std::size_t allocations=0,bytes=0;
    std::atomic<bool> fail_next_fence{false};
    explicit GravityAllocationWitness(std::shared_ptr<multigrid::CompositeExecution> owner):owner_(std::move(owner)){}
    bool device()const override{return owner_->device();}
    std::shared_ptr<void> allocate(std::size_t n)override{++allocations;bytes+=n;return owner_->allocate(n);}
    void copy(void* to,const void* from,std::size_t n,multigrid::Transfer t)override{owner_->copy(to,from,n,t);}
    void run(const multigrid::CompositeWork& w)override{owner_->run(w);}
    double reduce(const multigrid::Reduction& r)override{return owner_->reduce(r);}
    void fence()override{
        owner_->fence();
        if (fail_next_fence.exchange(false))
            throw std::runtime_error("injected precommit fence failure");
    }
    void project(multigrid::Vector& x,const multigrid::Vector& w)override{owner_->project(x,w);}
    multigrid::ExecutionCounters counters()const override{return owner_->counters();}
};
class GravityExecutionWitness final:public Physical::Gravity::GravityExecution {
    std::shared_ptr<Physical::Gravity::GravityExecution> owner_=Physical::Gravity::make_host_gravity_execution();
public:
    std::shared_ptr<GravityAllocationWitness> memory=std::make_shared<GravityAllocationWitness>(owner_->numeric());
    std::size_t gathers=0,boundaries=0,verified_density_cells=0;
    std::shared_ptr<multigrid::CompositeExecution> numeric()const override{return memory;}
    void run(const Physical::Gravity::GravityWork& work)override {
        owner_->run(work);
        if(const auto* gather=std::get_if<Physical::Gravity::GatherDensity>(&work)) {
            ++gathers;
            for(int c=0;c<gather->size;++c) {
                const auto location=gather->cells[c];
                require(gather->out[c]==gather->patches[location.block][location.offset],"gravity gathered stale density");
                ++verified_density_cells;
            }
        }
        if(std::holds_alternative<Physical::Gravity::EvaluateBoundary>(work))++boundaries;
    }
};
struct GravitySourceBudget {
    std::mutex lock;std::array<long double,3> change{};std::size_t body_calls=0,flux_calls=0;
    bool axial_walls=false;double z_lower=0.,z_upper=0.;long double wall_axial=0.;
    void boundary_impulse(const std::vector<FluidVector>& flux,const Grid& grid,double dt,int dir,double weight) {
        if(!axial_walls||dir!=1)return;
        long double impulse=0.;
        for(int i=grid.Is();i<grid.Ie();++i) {
            if(grid.x2_min==z_lower) {
                const int j=grid.Js();impulse+=GridMetrics::FaceArea(grid,1,i,j,0,false)*flux[grid.GetIndex(i,j,0)].mom_v;
            }
            if(grid.x2_max==z_upper) {
                const int j=grid.Je()-1;impulse-=GridMetrics::FaceArea(grid,1,i,j,0,true)*flux[grid.GetIndex(i,j+1,0)].mom_v;
            }
        }
        std::lock_guard guard(lock);wall_axial+=dt*weight*impulse;
    }
    void add(const std::vector<FluidVector>& before,const std::vector<FluidVector>& after,
        const Grid& grid,double weight,bool body) {
        std::array<long double,3> delta{};
        for(int j=grid.Js();j<grid.Je();++j)for(int i=grid.Is();i<grid.Ie();++i) {
            const int c=grid.GetIndex(i,j,0);
            const long double v=GridMetrics::CellVolume(grid,i,j,0),w=GridMetrics::AngularMomentumVolumeMoment(grid,i,j,0);
            delta[0]+=(static_cast<long double>(after[c].eng)-before[c].eng)*v;
            delta[1]+=(static_cast<long double>(after[c].mom_w)-before[c].mom_w)*w;
            delta[2]+=(static_cast<long double>(after[c].mom_v)-before[c].mom_v)*v;
        }
        std::lock_guard guard(lock);for(int c=0;c<3;++c)change[c]+=weight*delta[c];
        if(body)++body_calls;else ++flux_calls;
    }
};
/** Intercept the original source calls only, preserving SelfGravity receipts. */
class GravitySourceWitness final:public Physical::Gravity::IGravityPolicy {
    const Physical::Gravity::IGravityPolicy& owner_;GravitySourceBudget& budget_;double weight_;
public:
    GravitySourceWitness(const Physical::Gravity::IGravityPolicy& owner,GravitySourceBudget& budget,double weight)
        :owner_(owner),budget_(budget),weight_(weight){}
    void add_sources_on_patch(std::vector<FluidVector>& delta,const FluidState& state,const Grid& grid,double dt,void* stream=nullptr)const override {
        const auto before=delta;owner_.add_sources_on_patch(delta,state,grid,dt,stream);budget_.add(before,delta,grid,weight_,true);
    }
    void add_flux_work_on_patch(std::vector<FluidVector>& delta,const std::vector<FluidVector>& flux,const FluidState& state,const Grid& grid,double dt,int dir)const override {
        const auto before=delta;owner_.add_flux_work_on_patch(delta,flux,state,grid,dt,dir);budget_.add(before,delta,grid,weight_,false);
        budget_.boundary_impulse(flux,grid,dt,dir,weight_);
    }
};
/** Borrow the actual RK flux quadrature weight; no extra stage or solve. */
class GravityHydroWitness final:public Numerics::IHydroSolver {
    const Numerics::IHydroSolver& owner_;GravitySourceBudget& budget_;
public:
    std::function<void()> after_evaluate;
    GravityHydroWitness(const Numerics::IHydroSolver& owner,GravitySourceBudget& budget):owner_(owner),budget_(budget){}
    Numerics::HostHydroStorageContract host_storage_contract()const noexcept override{return owner_.host_storage_contract();}
    void evaluate_patch(amr::AMRControl* control,int block,const FluidState& state,const Grid& grid,double dt,
        std::vector<FluidVector>& delta,std::vector<double>& species,const Physical::Gravity::IGravityPolicy* gravity,
        const NumericsConfig& numerics,double weight=1.,void* stream=nullptr,const boundary::HostHydroBoundaryAuthority* walls=nullptr)const override {
        if (!gravity || after_evaluate) {
            owner_.evaluate_patch(control,block,state,grid,dt,delta,species,gravity,numerics,weight,stream,walls);
            if (after_evaluate) after_evaluate();
            return;
        }
        const GravitySourceWitness witness(*gravity,budget_,weight);
        owner_.evaluate_patch(control,block,state,grid,dt,delta,species,&witness,numerics,weight,stream,walls);
    }
    void update_patch(const FluidState& old,const FluidState& current,FluidState& next,const std::vector<FluidVector>& delta,
        const std::vector<double>& species,const Grid& grid,double old_weight,double flux_weight,const NumericsConfig& numerics,void* stream=nullptr)const override {
        owner_.update_patch(old,current,next,delta,species,grid,old_weight,flux_weight,numerics,stream);
    }
};

/** Actual gravity-off Runtime/RK/BC/reflux route with PWC angular witnesses.
 * The fixed-work mode borrows this same route, suppressing file output. Its
 * clock includes Runtime boundaries/reflux and must not be called a leaf cost.
 */
void curved_runtime(const char* geometry,double inner,int roots,int steps,
    dispatch::TimeIntegratorId method,driver::IntegratorSolve integrator,bool mixed,
    bool adaptive=false,double rotation=.08,int diffusion=0,bool cost=false,int reconstruction=0,bool runtime_regrid=false,int gravity_kind=0,bool device=false)
{
    GravitySourceBudget source_budget;
    const bool angular=std::string(geometry)=="cylindrical";
    auto config=settings(method);config.grid.geometry=geometry;
    config.grid.nblockx1=config.grid.nblockx2=roots;
    config.grid.x1_min=inner;config.grid.x1_max=inner+1.;config.grid.x2_min=0.;config.grid.x2_max=1.;
    if(cost) {
        // Match the frozen CYL-0 steady MUSCL/MC rphi work, including its
        // full azimuth. Native cylindrical z keeps its unit physical length.
        config.grid.x2_max=angular?1.:2.*std::numbers::pi;config.grid.x3_max=1.;
        config.numerics.sml_rho=1.e-12;config.numerics.min_eint=1.e-10;config.numerics.max_eint=1.e6;
        config.numerics.hll_roe_wave_speed=true;
    }
    config.grid.x1l_boundary_type=config.grid.x1r_boundary_type="reflecting";
    config.grid.x2l_boundary_type=config.grid.x2r_boundary_type="periodic";
    const auto gravity_id=gravity_kind==0?dispatch::GravityId::None:(gravity_kind<3?dispatch::GravityId::External:dispatch::GravityId::Self);
    config.physics.gravity.type=gravity_kind==0?"none":(gravity_kind<3?"external":"self");
    config.physics.gravity.g_x=0.;config.physics.gravity.g_y=.2;config.physics.gravity.g_z=gravity_kind==2?.03:0.;
    if(gravity_kind>=3) {
        config.physics.gravity.boundary=gravity_kind==3?"dirichlet":"isolated";
        config.physics.gravity.relative_tolerance=1e-12;config.physics.gravity.absolute_tolerance=0.;config.physics.gravity.max_cycles=300;
        if(gravity_kind==4)config.grid.x2l_boundary_type=config.grid.x2r_boundary_type="reflecting";
        config.io.out_dir="output/release/cyl3-20261018/runtime-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    source_budget.axial_walls=gravity_kind==4;source_budget.z_lower=config.grid.x2_min;source_budget.z_upper=config.grid.x2_max;
    config.amr.lrefinemax=(mixed||runtime_regrid)?1:0;config.grid.amr_max_blocks=roots*roots+(cost?8:16);
    if(runtime_regrid) {
        config.amr.refine_on_rho=true;config.amr.refine_threshold=.001;
        config.amr.derefine_threshold=.0005;
    }
    if(diffusion) {
        config.physics.diffusion.use_diffusion=config.physics.diffusion.use_viscous_diffusion=true;
        config.physics.diffusion.use_thermal_diffusion=config.physics.diffusion.use_species_diffusion=true;
        config.physics.diffusion.nu_visc=.03;config.physics.diffusion.alpha_therm=.015;
        config.physics.diffusion.D_spec=.02;config.physics.diffusion.diff_cfl=.8;config.physics.diffusion.max_stages=16;
    }
    SpeciesManager species;
    // Cost lanes match the actual Gaussian checkpoint: BgGas/PassiveGas,
    // equal A/Z/gamma/cv, fractions [1,0], and its spare-block capacity.
    // Numerical mixed-species lanes retain their original two definitions.
    if(cost) {species.add_species("BgGas",1.,1.,1.4,717.5);
        species.add_species("PassiveGas",1.,1.,1.4,717.5);}
    else {species.add_species("X",1.,1.,1.4,1.);species.add_species("Y",2.,1.,1.4,1.);}
    const int species_count=species.count();
    IdealGas eos(1.4,species);amr::AMRControl control(config.grid.amr_max_blocks,config.grid.dim);
    control.tree->InitRootGrid(config,species_count);control.flux_register.EnsureSpecies(species_count);
    for(int id:control.tree->GetActiveBlocks()) {
        auto& b=control.pool->GetBlock(id);const auto g=GridMetrics::make_geometry_view(b.grid);
        for(auto* slot:slots(b))for(int j=0;j<b.grid.GetTotalY();++j)for(int i=0;i<b.grid.GetTotalX();++i) {
            const int c=b.grid.GetIndex(i,j,0);const double r=b.grid.GetCellCenterX(i),z=b.grid.GetCellCenterY(j);
            const double wave=cost?0.:std::sin(2.*std::numbers::pi*z),rho=1.+.05*wave;
            const double lever=angular?GridMetrics::AngularMomentumVolumeMoment(g,i,j,0)/GridMetrics::CellVolume(g,i,j,0):r;
            const double azimuth=cost?0.:rotation*lever,axial=.03*wave,radial=0.;
            const double v=angular?axial:azimuth,w=angular?azimuth:axial;
            slot->set(c,{rho,rho*radial,rho*v,rho*w,(cost?1./(1.4-1.):5.)+.5*rho*(v*v+w*w)});
            slot->X(0,c)=cost?1.:.4+.03*wave;
            slot->X(1,c)=cost?0.:1.-slot->X(0,c);
        }
    }
    if(gravity_kind>=3) {
        // Scale rho and all conserved densities together so CGS gravity is
        // dynamically visible; specific energy and sound speed are unchanged.
        const double scale=1./constants::gravity::cgs::gravitational_constant;
        for(int id:control.tree->GetActiveBlocks())for(auto* state:slots(control.pool->GetBlock(id)))
            for(int c=0;c<static_cast<int>(state->rho.size());++c)state->set(c,state->get(c)*scale);
    }
    auto totals=[&]() {
        std::array<long double,6> total{};
        for(int id:control.tree->GetActiveBlocks()) {
            const auto& b=control.pool->GetBlock(id);
            for(int j=b.grid.Js();j<b.grid.Je();++j)for(int i=b.grid.Is();i<b.grid.Ie();++i) {
                const int c=b.grid.GetIndex(i,j,0);const auto u=b.fluid_state.get(c);
                const long double v=GridMetrics::CellVolume(b.grid,i,j,0);
                const long double w=GridMetrics::AngularMomentumVolumeMoment(b.grid,i,j,0);
                total[0]+=u.rho*v;total[1]+=u.eng*v;total[2]+=u.rho*b.fluid_state.X(0,c)*v;
                total[3]+=(angular?u.mom_w:u.mom_v)*w;total[4]+=std::abs(angular?u.mom_w:u.mom_v)*w;
                total[5]+=(angular?u.mom_v:u.mom_w)*v;
            }
        }
        return total;
    };
    const auto initial=totals();
    auto check=[&](const auto& reference,const char* phase,bool evolution=false) {
        const auto final=totals();
        for(int n=0;n<3;++n) {
            const long double expected=reference[n]+(evolution&&n==1?source_budget.change[0]:0.L);
            if(std::abs(final[n]-expected)>2.e-11L+2.e-12L*std::abs(reference[n]))
                std::cerr<<"GRAVITY_BUDGET_FAILURE field="<<n<<" mixed="<<mixed<<" kind="<<gravity_kind<<" observed="<<static_cast<double>(final[n]-reference[n])<<" source="<<static_cast<double>(expected-reference[n])<<" residual="<<static_cast<double>(final[n]-expected)<<'\n';
            require(std::abs(final[n]-expected)<=2.e-11L+2.e-12L*std::abs(reference[n]),phase);
        }
        require(std::abs(final[5]-reference[5]-(evolution?source_budget.change[2]+source_budget.wall_axial:0.L))<=2.e-11L+2.e-12L*std::abs(reference[5]),"curved Runtime axial momentum conservation");
        if(angular)require(std::abs(final[3]-reference[3]-(evolution?source_budget.change[1]:0.L))<=1.e-12L*reference[4],phase);
        for(int id:control.tree->GetActiveBlocks()) {
            const auto& b=control.pool->GetBlock(id);
            for(double value:b.fluid_state.stage_repairs.values)require(value==0.,"curved Runtime repaired a state");
            for(int j=b.grid.Js();j<b.grid.Je();++j)for(int i=b.grid.Is();i<b.grid.Ie();++i) {
                const int c=b.grid.GetIndex(i,j,0);double fractions[]{b.fluid_state.X(0,c),cost?0.:b.fluid_state.X(1,c)};
                require(eos.get_pressure(b.fluid_state.get(c),fractions)>0.,"curved Runtime actual EOS gate");
            }
        }
    };
    if(mixed) {
        require(control.tree->Regrid(config,[&](const auto& tree){
            const int first=tree.GetActiveBlocks().front();
            for(int id:tree.GetActiveBlocks())control.pool->GetBlock(id).refine_flag=id==first?1:0;
        }),"mixed curved fixture failed to refine");check(initial,"refinement conservation");
    }
    // Explicit closed diffusive surfaces: the existing reflecting Hydro
    // ghosts alone do not prescribe zero cylindrical tangential traction.
    boundary::ResolvedUserBoundaries user_callbacks;
    if(diffusion) {
        user_callbacks.physical=[](const boundary::PhysicalBoundaryContext& context) {
            boundary::PhysicalBoundaryData data;
            if(context.purpose==boundary::BoundaryPurpose::Diffusion) {
                data.temperature={boundary::ScalarBoundaryKind::OutwardFlux,0.};
                for(auto& velocity:data.velocity)velocity={boundary::ScalarBoundaryKind::OutwardFlux,0.};
                data.species.assign(context.species.count(),{boundary::ScalarBoundaryKind::OutwardFlux,0.});
            }
            return data;
        };
    }
    const boundary::UserBoundarySelection boundary_selection{user_callbacks,&config,&species};
    RunState start;start.repairs.reset(species_count);SimulationController controller(config,start);
    BCHandler bc(config,user_callbacks);bc.bind(eos,species);driver::DriverRuntime runtime(control,bc,config,species,controller,user_callbacks);
    runtime.initialize_topology();
    dispatch::ResolvedExecutionPlan plan{};plan.time_integrator=method;
    plan.flux=dispatch::FluxId::Hllc;
    plan.reconstruction=(cost||reconstruction==1)?dispatch::ReconstructionId::Muscl:dispatch::ReconstructionId::Pcm;
    plan.limiter=dispatch::LimiterId::Mc;
    if(diffusion)plan.diffusion_integrator=diffusion==1?dispatch::DiffusionIntegratorId::Rkl1:dispatch::DiffusionIntegratorId::Rkl2;
    const auto diffusion_method = Numerics::Diffusion::resolve_rkl_method(
        config.physics.diffusion.use_diffusion, plan.diffusion_integrator);
    if(device) {
#if ARCH_CUDA_BUILD_ENABLED
        require(gravity_kind==0,"Device conservation fixture qualifies gravity-off only");
        runtime.ensure_fluid_ghosts();
        const auto bindings = runtime.prepare_backend_bindings();
        runtime.install_backend(cuda::make_cuda_backend(bindings,0,
            cuda::make_cuda_launch_config(plan,config),species,eos));
        runtime.upload_initial_state();
#else
        throw std::runtime_error("Device conservation fixture requires a CUDA build");
#endif
    }
    auto policy=Physical::Gravity::make_gravity(config,gravity_id,&boundary_selection);
    auto gravity_execution=std::make_shared<GravityExecutionWitness>();
    auto* self=dynamic_cast<Physical::Gravity::SelfGravity*>(policy.get());
    if(self)self->set_execution(gravity_execution);
    driver::GravityStage gravity_stage(runtime,policy.get());
    gravity_stage.prepare_current(0.,true);
    if(gravity_kind==0)require(!policy&&!gravity_stage.active(),"disabled gravity created an owner");
    if(gravity_kind<3)require(!gravity_stage.active()&&gravity_stage.plot_fields().empty(),"nonself field owner created");
    std::uint64_t boundary_prepare_calls=0;
    const auto make_context=[&]() {
        auto context=runtime.stage_context();
        context.hydro_preparation=gravity_stage.active()?&gravity_stage:nullptr;
        context.configure_boundary_context=[&](double t,boundary::BoundaryPurpose p){bc.configure_stage(t,p);};
        // Mirror Driver.h: builtin-only domains already have the ordinary
        // timestep/input and RK output boundary owners. An unconditional hook
        // would repeat that work and distort comparison with production.
        if(bc.has_user())context.physical_boundary_preparation=[&](StateSlot slot,double t,boundary::BoundaryPurpose p){++boundary_prepare_calls;bc.configure_stage(t,p);runtime.ensure_fluid_ghosts(slot);};
        return context;
    };
    if(runtime_regrid) {
        gravity_stage.invalidate();
        const auto retired=runtime.handles();
        require(runtime.perform_regrid(0,0.),"actual curved Runtime failed to refine");
        require(runtime.handles().size()>retired.size()&&runtime.handles().front().epoch!=retired.front().epoch,"refinement retained old Runtime topology identity");
        auto current=runtime.stage_context();bool rejected=false;
        try{(void)current.ledger.inspect({retired.front(),StateSlot::Current});}catch(const std::exception&){rejected=true;}
        require(rejected,"refinement accepted a retired Runtime handle");
        if(device)runtime.materialize_current_for_host();
        check(initial,"actual Runtime refinement conservation");
    }
    Numerics::HydroSolverImpl<IdealGas,FluxHLLC<PCMReconstruction>> hydro(eos);
    Numerics::HydroSolverImpl<IdealGas,FluxHLLC<MusclReconstruction<McLimiter>>> cost_hydro(eos);
    const Numerics::IHydroSolver* selected_solver=(cost||reconstruction==1)?static_cast<const Numerics::IHydroSolver*>(&cost_hydro):&hydro;
    GravityHydroWitness source_witness(*selected_solver,source_budget);
    const Numerics::IHydroSolver* solver=gravity_kind?&source_witness:selected_solver;
    driver::DriverStageWorkspace workspace;
    // Small fixed dt is below the acoustic/source limits at both mesh sizes;
    // the budget is work-based (64 RK2 steps), not a changed science endpoint.
    const auto stage_count=scheduler::make_hydro_plan(method==dispatch::TimeIntegratorId::Euler?scheduler::HydroMethod::Euler:
        (method==dispatch::TimeIntegratorId::Rk2?scheduler::HydroMethod::RK2:scheduler::HydroMethod::RK3)).stages.size();
    std::size_t expected_source_patches=0;
    const double fixed_dt=1.e-4/roots,target=.02;
    double time=0.,dt_min=std::numeric_limits<double>::max(),dt_max=0.,hydro_seconds=0.;int executed=0;
    const auto begin=std::chrono::steady_clock::now();
    for(int step=0;step<steps&&(adaptive?time<target:true);++step) {
        if(runtime_regrid&&step==2) {
            // Exercise coarsening with legal indicator thresholds, without
            // changing accepted fields, PDE, timestep policy or tolerances.
            if(device)runtime.materialize_current_for_host();
            const auto before=totals();const auto retired=runtime.handles();
            config.amr.refine_threshold=1.;config.amr.derefine_threshold=.9;
            require(runtime.perform_regrid(step,time),"actual curved Runtime failed to coarsen");
            require(runtime.handles().size()==std::size_t(roots*roots)&&runtime.handles().front().epoch!=retired.front().epoch,"coarsening failed Runtime topology publication");
            auto current=runtime.stage_context();bool rejected=false;
            try{(void)current.ledger.inspect({retired.back(),StateSlot::Current});}catch(const std::exception&){rejected=true;}
            require(rejected,"coarsening accepted a retired Runtime handle");
            // The new topology owns resident Device interiors. Observe only
            // after explicit download, just as at refinement and final output.
            if(device)runtime.materialize_current_for_host();
            check(before,"actual Runtime coarsening conservation");
        }
        // Every macrostep borrows the live ledger/clock, including after
        // topology publication; no context outlives a regrid transaction.
        auto context=make_context();
        double dt=fixed_dt;
        double dt_fe=0.;
        if(!diffusion&&!adaptive) {
            bc.configure_stage(time,boundary::BoundaryPurpose::Hydro);
            runtime.ensure_fluid_ghosts(StateSlot::Current);
        }
        if(diffusion) {
            bc.configure_stage(time,boundary::BoundaryPurpose::Diffusion);runtime.ensure_fluid_ghosts(StateSlot::Current);
            dt_fe=std::numeric_limits<double>::max();
            if(!device)for(int id:control.tree->GetActiveBlocks()) {
                const auto& b=control.pool->GetBlock(id);
                dt_fe=std::min(dt_fe,DiffFlux::adaptive_dt_diff(b.fluid_state,eos,b.grid,config,1.));
            }
            if(device) {
                std::vector<backend::BackendStateAccess> current;
                for(std::size_t n=0;n<runtime.handles().size();++n)current.push_back(runtime.backend_access(n,StateSlot::Current));
                const auto values=runtime.backend()->compute_diffusion_dt_batch(current);
                dt_fe=*std::min_element(values.begin(),values.end());
            }
            dt=3.*dt_fe; // Exercise a true multistage STS step, not its FE limit.
        }
        if(adaptive) {
            bc.configure_stage(time,boundary::BoundaryPurpose::Hydro);runtime.ensure_fluid_ghosts(StateSlot::Current);
            dt=std::numeric_limits<double>::max();
            for(int id:control.tree->GetActiveBlocks()) {
                const auto& b=control.pool->GetBlock(id);
                dt=std::min(dt,adaptive_dt(b.fluid_state,eos,b.grid,.8,false));
            }
            dt=std::min(dt,target-time);
        }
        require(std::isfinite(dt)&&dt>0.,"curved physical endpoint invalid dt");
        dt_min=std::min(dt_min,dt);dt_max=std::max(dt_max,dt);
        if(device)for(int id:control.tree->GetActiveBlocks())
            for(auto* host:slots(control.pool->GetBlock(id)))
                std::fill(host->rho.begin(),host->rho.end(),std::numeric_limits<double>::quiet_NaN());
        context.step_start_time=time;context.step_dt=dt;context.boundary_start_time=time;context.boundary_step_dt=dt;
        try {
            if(diffusion)driver::advance_diffusion(runtime,workspace,context,eos,diffusion_method,step,dt,dt_fe);
            else {
                // Match CYL-0 cpu_stage_timings.hydro: input/timestep preparation
                // is outside, while RK output ghosts and reflux remain inside.
                const auto hydro_begin=std::chrono::steady_clock::now();
                if(policy)expected_source_patches+=runtime.handles().size()*stage_count;
                driver::advance_hydro(runtime,workspace,context,&plan,dt,integrator,policy.get(),solver);
                hydro_seconds+=std::chrono::duration<double>(std::chrono::steady_clock::now()-hydro_begin).count();
            }
        } catch(...) {
            std::cerr<<"CURVED_FAILURE step="<<step<<" time="<<time<<" dt="<<dt<<" rotation="<<rotation<<'\n';
            // Diagnose actual wall bars in all three slots; no state repair.
            for(int id:control.tree->GetActiveBlocks()) {
                auto& b=control.pool->GetBlock(id);
                for(int s=0;s<3;++s)for(int side=0;side<2;++side) {
                    if((side==0?b.grid.x1_min:b.grid.x1_max)!=(side==0?config.grid.x1_min:config.grid.x1_max))continue;
                    const auto* state=slots(b)[s];const int i=side==0?b.grid.Is():b.grid.Ie()-1;
                    for(int j=b.grid.Js();j<b.grid.Je();++j) {
                        const int cell=b.grid.GetIndex(i,j,0);const auto base=state->get(cell);const auto k=state::recover(base);
                        double x[]{state->X(0,cell),cost?0.:state->X(1,cell)};const double p=eos.get_pressure(base,x),c=eos.get_sound_speed(base,p,x);
                        FluidVector low{};const bool wall=StationarySlipWallFlux::point_wall_flux(base,x,eos,0,side,p,c,low);
                        const auto f=get_flux(base,p,0);const double speed=std::abs(base.mom_u/base.rho)+c;
                        const auto bar=base+((side==0?low-f:f-low)/speed);const auto kb=state::recover(bar);
                        if(!wall||!FluxAdmissibility::valid(bar)) {
                            std::cerr<<"CURVED_WALL slot="<<s<<" side="<<side<<" j="<<j<<" rho="<<base.rho
                                <<" ur="<<k.u<<" uphi="<<k.w<<" e="<<k.internal<<" p="<<p<<" c="<<c
                                <<" wall="<<wall<<" pwall="<<low.mom_u<<" bar_rho="<<bar.rho<<" bar_e="<<kb.internal<<'\n';break;
                        }
                    }
                }
            }
            throw;
        }
        gravity_stage.invalidate();gravity_stage.flush_committed_diagnostics();
        for(double value:runtime.repair_budget().values)
            require(value==0.,"curved Runtime accumulated an earlier stage repair");
        time+=dt;++executed;
    }
    if(adaptive)require(time==target,"curved adaptive physical endpoint not reached");
    const double seconds=std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
    if(device)runtime.materialize_current_for_host();
    check(initial,"curved Runtime conservative evolution",true);const auto final=totals();
    std::cout<<std::setprecision(17)<<"CURVED_RUNTIME geometry="<<geometry<<" inner="<<inner<<" roots="<<roots
        <<" device="<<device<<" patches="<<control.tree->GetActiveBlocks().size()<<" steps="<<executed<<" method="<<config.numerics.time_integrator
        <<" mixed="<<mixed<<" seconds="<<seconds<<" hydro_seconds="<<hydro_seconds
        <<" boundary_prepare_calls="<<boundary_prepare_calls<<" J_error="<<static_cast<double>(initial[4]>0.?std::abs(final[3]-initial[3]-source_budget.change[1])/initial[4]:std::abs(final[3]-initial[3]-source_budget.change[1]))
        <<" mass_error="<<static_cast<double>(std::abs(final[0]-initial[0])/initial[0])
        <<" energy_error="<<static_cast<double>(std::abs(final[1]-initial[1])/initial[1])
        <<" species_error="<<static_cast<double>(std::abs(final[2]-initial[2])/initial[2])
        <<" axial_momentum_absolute_error="<<static_cast<double>(std::abs(final[5]-initial[5]))
        <<" adaptive="<<adaptive<<" rotation="<<rotation<<" physical_time="<<time
        <<" dt_min="<<dt_min<<" dt_max="<<dt_max<<" diffusion="<<diffusion<<" cost="<<cost
        <<" species="<<species_count<<" max_blocks="<<config.grid.amr_max_blocks
        <<" runtime_regrid="<<runtime_regrid<<" regrid_records="<<runtime.regrid_records().size()
        <<" source_body_calls="<<source_budget.body_calls<<" source_flux_calls="<<source_budget.flux_calls
        <<" gravity_kind="<<gravity_kind<<" gravity_gathers="<<gravity_execution->gathers
        <<" gravity_allocations="<<gravity_execution->memory->allocations<<" gravity_allocated_bytes="<<gravity_execution->memory->bytes
        <<" gravity_boundary_evaluations="<<gravity_execution->boundaries<<" verified_density_cells="<<gravity_execution->verified_density_cells
        <<" gravity_energy_budget_relative="<<static_cast<double>(std::abs(final[1]-initial[1]-source_budget.change[0])/std::abs(initial[1]))
        <<" torque_impulse="<<static_cast<double>(source_budget.change[1])<<" axial_wall_impulse="<<static_cast<double>(source_budget.wall_axial)
        <<" reconstruct="<<((cost||reconstruction==1)?"muscl_mc":"pcm")<<" repairs=0\n";
    require(source_budget.body_calls==expected_source_patches&&source_budget.flux_calls==2*expected_source_patches,
        "gravity patch body/work source was repeated or omitted");
    if(gravity_kind<3)require(gravity_execution->gathers==0&&gravity_execution->memory->allocations==0&&gravity_execution->boundaries==0,
        "off/external gravity solved or allocated dedicated fields");
    else require(gravity_execution->gathers==1+executed*stage_count&&gravity_execution->memory->allocations>0,
        "self gravity solve count differs from actual RK density inputs");
    if(runtime_regrid)require(runtime.regrid_records().size()==2&&
        control.ghost_exchange.PlanCacheBuilds()>=2,"actual Runtime regrid/cache lifecycle was not exercised");
    if(mixed&&!device) {
        require(control.tree->Regrid(config,[&](const auto& tree){
            for(int id:tree.GetActiveBlocks())control.pool->GetBlock(id).refine_flag=-1;
        }),"mixed curved fixture failed to coarsen");check(final,"coarsening conservation");
    }
}

void run_shock_burn_limiter_route(bool use_limiter, bool device,
    std::vector<double>& out_eng, std::vector<double>& out_enuc, std::vector<double>& out_he4)
{
    SimConfig config;
    config.grid.dim = 1;
    config.grid.geometry = "cartesian";
    config.grid.nblockx1 = 2;
    config.grid.nblockx2 = 0;
    config.grid.nblockx3 = 0;
    config.grid.amr_max_blocks = 4;
    config.grid.x1_min = 0.0;
    config.grid.x1_max = 2.0;
    config.grid.x1l_boundary_type = "outflow";
    config.grid.x1r_boundary_type = "outflow";
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 0;
    config.numerics.sml_rho = 1.0e-12;
    config.numerics.min_eint = 1.0e-10;
    config.numerics.max_eint = 1.0e30;
    config.physics.gamma = 5.0 / 3.0;
    config.physics.burn.use_burn = true;
    config.physics.burn.network_name = "iso7";
    config.physics.burn.use_nse = false;
    config.physics.burn.nuclearDensMin = 1.0e5;
    config.physics.burn.nuclearTempMin = 1.5e9;
    config.physics.burn.smallt = 1.0e6;
    config.physics.burn.smallx = 1.0e-20;
    config.physics.burn.enucDtFactor = 1.0e30;
    config.physics.burn.use_shock_burn_limiter = use_limiter;

    SpeciesManager species;
    NetIso7::RegisterSpecies(species);
    for (auto& sp : species.species_list) {
        sp.gamma_ref = config.physics.gamma;
        sp.Cv_ref = 1.5 * 8.314462618e7 / sp.A;
    }
    IdealGas eos(config.physics.gamma, species);
    amr::AMRControl control(config.grid.amr_max_blocks, 1);
    control.tree->InitRootGrid(config, species.count());
    control.flux_register.EnsureSpecies(species.count());

    const auto& active = control.tree->GetActiveBlocks();
    require(active.size() == 2, "shock burn fixture expects 2 root blocks");
    const int nx = amr::BLOCK_NX;
    // Place a compressive shock right across the inter-block boundary
    // (global cell nx - 1 in block 0 and global cell nx in block 1),
    // a uniform hot burning plateau around global cell nx + 4,
    // and an expanding rarefaction jump around global cell nx + 8.
    for (std::size_t b_idx = 0; b_idx < active.size(); ++b_idx) {
        auto& b = control.pool->GetBlock(active[b_idx]);
        for (int i = 0; i < b.grid.GetTotalX(); ++i) {
            const int cell = b.grid.GetIndex(i, 0, 0);
            // Poison ghosts initially so ensure_fluid_ghosts is required across the seam.
            const bool interior = (i >= b.grid.Is() && i < b.grid.Ie());
            const int g_idx = static_cast<int>(b_idx) * nx + (i - b.grid.Is());
            const double rho = 2.0e6;
            double temp = 2.4e9;
            double vel = 0.0;
            if (!interior) {
                temp = 2.4e9;
                vel = 0.0;
            } else if (g_idx < nx) {
                // Post-shock high-pressure inflow moving +x into the seam.
                temp = 3.2e9;
                vel = 2.0e8;
            } else if (g_idx < nx + 6) {
                // Pre-shock hot reactive fuel at rest -> seam cells nx-1 and nx see
                // v_minus = +2e8, v_plus = 0 (div v < 0) and P_minus/P_plus = 3.2/2.2 = 1.4545 > 4/3!
                temp = 2.2e9;
                vel = 0.0;
            } else {
                // Expanding rarefaction: velocity accelerates to +2e8 (div v > 0) with large P jump!
                temp = 3.4e9;
                vel = 2.0e8;
            }
            std::vector<double> x(species.count(), 0.0);
            x[0] = 0.5; // he4
            x[1] = 0.5; // c12
            const double eint = eos.get_eint_from_T(rho, temp, x.data());
            for (auto* slot : slots(b)) {
                slot->set(cell, {rho, rho * vel, 0.0, 0.0, rho * eint + 0.5 * rho * vel * vel});
                for (int s = 0; s < species.count(); ++s) slot->X(s, cell) = x[s];
            }
        }
    }

    RunState start;
    start.repairs.reset(species.count());
    SimulationController controller(config, start);
    BCHandler bc(config);
    bc.bind(eos, species);
    bc.configure_stage(0.0, boundary::BoundaryPurpose::Hydro);
    driver::DriverRuntime runtime(control, bc, config, species, controller);
    runtime.initialize_topology();

    dispatch::ResolvedExecutionPlan plan{};
    plan.flux = dispatch::FluxId::Hllc;
    plan.reconstruction = dispatch::ReconstructionId::Pcm;
    plan.limiter = dispatch::LimiterId::MinMod;
    plan.time_integrator = dispatch::TimeIntegratorId::Rk2;
    plan.eos = dispatch::EosId::Ideal;
    plan.network = dispatch::NetworkId::Iso7;
    plan.ode_solver = dispatch::OdeSolverId::BeNr;
    plan.linear_solver = dispatch::LinearSolverId::DenseLu;
    plan.diffusion_integrator = dispatch::DiffusionIntegratorId::None;

    if (device) {
#if ARCH_CUDA_BUILD_ENABLED
        const auto bindings = runtime.prepare_backend_bindings();
        runtime.install_backend(cuda::make_cuda_backend(
            bindings, 0, cuda::make_cuda_launch_config(plan, config), species, eos));
        runtime.upload_initial_state();
#else
        throw std::runtime_error("CUDA build disabled");
#endif
    }

    // Corrupt interior-adjacent seam ghosts on Host when testing Host to verify
    // execute_burn_half refreshes ghosts when use_shock_burn_limiter == true.
    if (!device && use_limiter) {
        for (int id : active) {
            auto& b = control.pool->GetBlock(id);
            for (int i : {b.grid.Is() - 1, b.grid.Ie()}) {
                const int c = b.grid.GetIndex(i, 0, 0);
                b.fluid_state.mom_u[c] = 0.0;
            }
        }
        // Force a fresh interior publication so Current ghosts are stale and must be refreshed.
        auto ctx = runtime.stage_context();
        (void)scheduler::execute_burn_first_lane(
            ctx, runtime.handles(), [](state::CompletionToken tok) { return tok; });
    }

    using HostSolver = Solver_BE_NR<NetIso7, DenseMatrixData<NetIso7::ODE_NEQ>, DenseLUSolver>;
    const auto burner = BurnerHandle<IdealGas>::bind<HostSolver>();
    driver::DriverStageWorkspace workspace;
    double dt_burn = 1.0e99;
    auto ctx = runtime.stage_context();
    (void)scheduler::execute_burn_first_lane(
        ctx, runtime.handles(), [&](state::CompletionToken token) {
            return driver::execute_burn_half(
                runtime, workspace, eos, burner, driver::BurnHalf::First, 1.0e-7, dt_burn, token);
        });
    if (device) runtime.materialize_current_for_host();

    out_eng.clear();
    out_enuc.clear();
    out_he4.clear();
    for (int id : active) {
        const auto& b = control.pool->GetBlock(id);
        for (int i = b.grid.Is(); i < b.grid.Ie(); ++i) {
            const int c = b.grid.GetIndex(i, 0, 0);
            out_eng.push_back(b.fluid_state.eng[c]);
            out_enuc.push_back(b.fluid_state.enuc_rate[c]);
            out_he4.push_back(b.fluid_state.X(0, c));
        }
    }
}

void burn_shock_limiter_runtime_parity(bool test_cuda)
{
    std::vector<double> eng_off, enuc_off, he4_off;
    std::vector<double> eng_on, enuc_on, he4_on;
    run_shock_burn_limiter_route(false, false, eng_off, enuc_off, he4_off);
    run_shock_burn_limiter_route(true, false, eng_on, enuc_on, he4_on);

    const int nx = amr::BLOCK_NX;
    // Seam shock cells (nx - 1 and nx) must burn when off and be strictly suppressed when on!
    for (int seam_cell : {nx - 1, nx}) {
        require(std::abs(enuc_off[seam_cell]) > 0.0, "unshocked burn baseline stayed zero at seam");
        require(enuc_on[seam_cell] == 0.0 && he4_on[seam_cell] == 0.5,
                "shock burn limiter failed to suppress cross-block shock cell");
    }
    // Plateau cell (nx + 2) and rarefaction-jump cell (nx + 6) must burn identically when on!
    for (int unshocked_cell : {nx + 2, nx + 6}) {
        require(std::abs(enuc_on[unshocked_cell]) > 0.0
                && bits(eng_on[unshocked_cell], eng_off[unshocked_cell])
                && bits(he4_on[unshocked_cell], he4_off[unshocked_cell]),
                "shock burn limiter perturbed plateau or expanding rarefaction burning");
    }

    if (test_cuda) {
        std::vector<double> cuda_eng_on, cuda_enuc_on, cuda_he4_on;
        run_shock_burn_limiter_route(true, true, cuda_eng_on, cuda_enuc_on, cuda_he4_on);
        require(cuda_eng_on.size() == eng_on.size(), "CUDA shock burn cell count mismatch");
        for (int seam_cell : {nx - 1, nx}) {
            require(cuda_enuc_on[seam_cell] == 0.0 && cuda_he4_on[seam_cell] == 0.5,
                    "CUDA shock burn limiter failed to suppress cross-block shock cell");
        }
        for (std::size_t idx = 0; idx < eng_on.size(); ++idx) {
            const double scale = std::max(1.0, std::abs(eng_on[idx]));
            require(std::abs(cuda_eng_on[idx] - eng_on[idx]) <= 1.0e-12 * scale
                    && std::abs(cuda_he4_on[idx] - he4_on[idx]) <= 1.0e-12,
                    "Host/CUDA shock burn limiter parity drifted");
        }
    }
}

// Exercise the real Driver, savepoint, slot ledger and exception boundaries
// without corrupting a GPU context. Hardware parity is checked separately.
class MacroRestoreBackend final : public FakeBackend {
public:
    int saves = 0, restores = 0;
    bool fail_copy = false;
    void prepare_amr_flux_plan(const amr::AmrFluxTopologyPlan&, const amr::RefluxPlan&) override {}
    void save_macro_step_state(std::span<const backend::BackendStateAccess> inputs) override {
        require(inputs.size() == 1 && contains(inputs.front()), "invalid save access");
        ++saves;
    }
    void restore_macro_step_state(std::span<const backend::BackendStateAccess> inputs) override {
        require(inputs.size() == 1 && contains(inputs.front()), "invalid restore access");
        ++restores;
        if (fail_copy) throw std::runtime_error("injected restore copy failure");
        quiesce();
    }
};

void macro_step_failure_paths()
{
    enum class Fault { Exhausted, Producer, Copy, Sync, ProducerAndCopy };
    for (Fault fault : {Fault::Exhausted, Fault::Producer, Fault::Copy, Fault::Sync, Fault::ProducerAndCopy}) {
        SimConfig cfg{};
        cfg.grid.dim = 1;
        cfg.grid.geometry = "cartesian";
        cfg.grid.nblockx1 = 1;
        cfg.grid.nblockx2 = cfg.grid.nblockx3 = 0;
        cfg.grid.x1_min = 0.;
        cfg.grid.x1_max = 1.;
        cfg.grid.x1l_boundary_type = cfg.grid.x1r_boundary_type = "outflow";
        cfg.amr.lrefinemin = cfg.amr.lrefinemax = 0;
        cfg.grid.amr_max_blocks = 1;
        cfg.io.tmax = 1.;
        cfg.io.plt_dt = cfg.io.chk_dt = -1.;
        cfg.numerics.dt_init = .5;
        cfg.numerics.dt_min = 1.e-20;
        cfg.numerics.dt_max = 1.;
        cfg.physics.burn.use_burn = cfg.physics.burn.burn_macro_rollback = true;
        SpeciesManager species;
        amr::AMRControl control(1, 1);
        control.tree->InitRootGrid(cfg, 0);
        control.flux_register.EnsureSpecies(0);
        RunState start;
        start.repairs.reset(0);
        SimulationController controller(cfg, start);
        BCHandler bc(cfg);
        driver::DriverRuntime runtime(control, bc, cfg, species, controller);
        runtime.initialize_topology();
        const auto bindings = runtime.prepare_backend_bindings();
        auto owner = std::make_unique<MacroRestoreBackend>();
        auto& backend = *owner;
        backend.block = bindings.at(0).handle;
        backend.storage = bindings.at(0).storage;
        runtime.install_backend(std::move(owner));
        runtime.upload_initial_state();
        backend.fail_copy = fault == Fault::Copy || fault == Fault::ProducerAndCopy;
        backend.fail_quiesce = fault == Fault::Sync;

        auto context = runtime.stage_context();
        const auto initial = context.ledger.snapshot_metadata(context.side);
        driver::DriverStageWorkspace workspace;
        workspace.cuda_diffusion_cache_generation = 7;
        const double old_dt = controller.dt_old;
        double advice = .75;
        std::uint64_t attempts = 0;
        std::string error;
        try {
            (void)driver::execute_driver_macro_attempts(runtime, controller, advice, .25,
                [&](double dt, std::uint64_t attempt) {
                    attempts = attempt;
                    if (attempt == 1) {
                        bool rejected = false;
                        try { driver::DriverRuntime::MacroStepSavepoint nested(runtime); }
                        catch (const std::logic_error&) { rejected = true; }
                        require(rejected && backend.saves == 1,
                                "nested savepoint overwrote the active device backup");
                    }
                    require(workspace.cuda_diffusion_schedule.empty()
                            && workspace.cuda_diffusion_cache_generation == 7,
                            "retry reused rejected RKL history");
                    workspace.cuda_diffusion_schedule.emplace_back();
                    ++workspace.cuda_diffusion_cache_generation;
                    const auto publication = context.clock.next_publication();
                    context.ledger.publish_interior({backend.block, StateSlot::Current},
                        context.side, publication.version, publication.completion);
                    advice = .5 * dt;
                    if (fault == Fault::Producer || fault == Fault::ProducerAndCopy)
                        throw std::runtime_error("original producer failure");
                    return false;
                }, &workspace);
        } catch (const std::runtime_error& e) { error = e.what(); }
        const bool lost_state = backend.fail_copy || backend.fail_quiesce;
        const auto expected = fault == Fault::Exhausted ? driver::kMaxBurnMacroRollbackAttempts : 1;
        require(attempts == expected && backend.saves == 1 && backend.restores == int(expected),
                "restore was omitted, retried or replayed at exhaustion");
        require(error == (fault == Fault::Copy ? "injected restore copy failure"
                        : fault == Fault::Sync ? "injected quiesce failure"
                        : fault == Fault::Exhausted ? "dt too small. Simulation aborted."
                        : "original producer failure"),
                "macro failure lost its primary diagnostic");
        require(bits(controller.dt_old, old_dt) && bits(advice, .75)
                && controller.step_count == 0 && bits(controller.t_current, 0.)
                && workspace.cuda_diffusion_schedule.empty()
                && workspace.cuda_diffusion_cache_generation == 7,
                "failed macro published clock, advice or RKL history");
        (void)context.ledger.snapshot_metadata(context.side); // lease released exactly once
        if (!lost_state) {
            require(context.ledger.metadata_snapshot_matches(initial), "abort lost valid residency");
        } else {
            bool rejected = false;
            try { (void)context.ledger.inspect({backend.block, StateSlot::Current}); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "failed restore left a readable slot in the borrowed ledger");
            rejected = false;
            try { (void)runtime.backend_access(0, StateSlot::Current); }
            catch (const std::out_of_range&) { rejected = true; }
            require(rejected, "failed restore retained a device binding");
        }
    }
}

struct MacroRollbackOutcome {
    double accepted_dt = 0.0;
    std::uint64_t attempts = 0;
    std::uint64_t hydro_calls = 0;
    std::uint64_t diff_calls = 0;
    std::size_t cuda_diff_records = 0;
    std::uint64_t cache_generation = 0;
    std::vector<double> hydro_budget, diffusion_budget;
    std::vector<double> final_eng;
    std::vector<double> final_he4;
    state::RepairBudget repairs;
};

MacroRollbackOutcome run_macro_rollback_case(
    bool device, bool enable_rollback, double dt_init, double dt_min,
    double enuc_factor, bool force_second_half_spike_on_first_attempt,
    bool timed_flux = false)
{
    SimConfig config;
    config.grid.dim = 1;
    config.grid.geometry = "cartesian";
    config.grid.nblockx1 = 2;
    config.grid.nblockx2 = 0;
    config.grid.nblockx3 = 0;
    config.grid.amr_max_blocks = 4;
    config.grid.x1_min = 0.0;
    config.grid.x1_max = 2.0e6;
    config.grid.x1l_boundary_type = config.grid.x1r_boundary_type =
        timed_flux ? "reflecting" : "periodic";
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 0;
    config.io.tmax = 1.0;
    config.numerics.time_integrator = "RK2";
    config.numerics.solver_name = "HLLC";
    config.numerics.reconstruction = "pcm";
    config.numerics.limiter = "minmod";
    config.numerics.cfl = 0.8;
    config.numerics.dt_init = dt_init;
    config.numerics.dt_min = dt_min;
    config.numerics.sml_rho = 1.0e-12;
    config.numerics.min_eint = 1.0e-10;
    config.numerics.max_eint = 1.0e30;
    config.physics.gamma = 5.0 / 3.0;
    config.physics.burn.use_burn = true;
    config.physics.burn.network_name = "iso7";
    config.physics.burn.use_nse = false;
    config.physics.burn.nuclearDensMin = 1.0e5;
    config.physics.burn.nuclearTempMin = 1.5e9;
    config.physics.burn.smallt = 1.0e6;
    config.physics.burn.smallx = 1.0e-20;
    config.physics.burn.enucDtFactor = enuc_factor;
    config.physics.burn.burn_macro_rollback = enable_rollback;
    config.physics.diffusion.use_diffusion = true;
    config.physics.diffusion.integrator = "RKL2";
    config.physics.diffusion.use_thermal_diffusion = true;
    config.physics.diffusion.alpha_therm = 1.0e2;
    config.physics.diffusion.diff_cfl = 0.8;
    config.physics.diffusion.max_stages = 16;

    SpeciesManager species;
    NetIso7::RegisterSpecies(species);
    for (auto& sp : species.species_list) {
        sp.gamma_ref = config.physics.gamma;
        sp.Cv_ref = 1.5 * 8.314462618e7 / sp.A;
    }
    IdealGas eos(config.physics.gamma, species);
    amr::AMRControl control(config.grid.amr_max_blocks, 1);
    control.tree->InitRootGrid(config, species.count());
    control.flux_register.EnsureSpecies(species.count());

    const auto& active = control.tree->GetActiveBlocks();
    for (std::size_t b_idx = 0; b_idx < active.size(); ++b_idx) {
        auto& b = control.pool->GetBlock(active[b_idx]);
        for (int i = 0; i < b.grid.GetTotalX(); ++i) {
            const int c = b.grid.GetIndex(i, 0, 0);
            const double x_coord = b.grid.GetCellCenterX(i) / config.grid.x1_max;
            const double rho = 2.0e7 * (1.0 + 0.05 * std::sin(2.0 * std::numbers::pi * x_coord));
            const double temp = 3.0e9;
            std::vector<double> x(species.count(), 0.0);
            x[0] = 0.5;
            x[1] = 0.5;
            const double eint = eos.get_eint_from_T(rho, temp, x.data());
            const double vel = 1.0e6 * std::cos(2.0 * std::numbers::pi * x_coord);
            for (auto* slot : slots(b)) {
                slot->set(c, {rho, rho * vel, 0.0, 0.0, rho * eint + 0.5 * rho * vel * vel});
                for (int s = 0; s < species.count(); ++s) slot->X(s, c) = x[s];
            }
        }
    }

    RunState start;
    start.repairs.reset(species.count());
    SimulationController controller(config, start);
    std::atomic<int> initial_samples = 0, later_samples = 0;
    boundary::ResolvedUserBoundaries callbacks;
    if (timed_flux) {
        callbacks.identity = "time-varying-thermal-flux";
        callbacks.physical = [&](const boundary::PhysicalBoundaryContext& face) {
            boundary::PhysicalBoundaryData data;
            if (face.purpose == boundary::BoundaryPurpose::Diffusion) {
                if (face.time == 0.) ++initial_samples;
                else ++later_samples;
                data.temperature = {boundary::ScalarBoundaryKind::OutwardFlux,
                                    1.e24 * (1. + face.time * 1.e8)};
            }
            return data;
        };
    }
    BCHandler bc(config, callbacks);
    bc.bind(eos, species);
    bc.configure_stage(0.0, boundary::BoundaryPurpose::Hydro);
    driver::DriverRuntime runtime(control, bc, config, species, controller, callbacks);
    runtime.initialize_topology();

    dispatch::ResolvedExecutionPlan plan{};
    plan.flux = dispatch::FluxId::Hllc;
    plan.reconstruction = dispatch::ReconstructionId::Pcm;
    plan.limiter = dispatch::LimiterId::MinMod;
    plan.time_integrator = dispatch::TimeIntegratorId::Rk2;
    plan.eos = dispatch::EosId::Ideal;
    plan.network = dispatch::NetworkId::Iso7;
    plan.ode_solver = dispatch::OdeSolverId::BeNr;
    plan.linear_solver = dispatch::LinearSolverId::DenseLu;
    plan.diffusion_integrator = dispatch::DiffusionIntegratorId::Rkl2;
    const auto diffusion_method = Numerics::Diffusion::resolve_rkl_method(
        true, plan.diffusion_integrator);

    if (device) {
#if ARCH_CUDA_BUILD_ENABLED
        const auto bindings = runtime.prepare_backend_bindings();
        runtime.install_backend(cuda::make_cuda_backend(
            bindings, 0, cuda::make_cuda_launch_config(plan, config), species, eos));
        runtime.upload_initial_state();
#else
        throw std::runtime_error("CUDA build disabled");
#endif
    }

    using HostBurn = Solver_BE_NR<NetIso7, DenseMatrixData<NetIso7::ODE_NEQ>, DenseLUSolver>;
    const auto burner = BurnerHandle<IdealGas>::bind<HostBurn>();
    Numerics::HydroSolverImpl<IdealGas, FluxHLLC<PCMReconstruction>> hydro(eos);
    driver::DriverStageWorkspace workspace;
    const auto candidates = driver::calculate_timestep_candidates(
        runtime, workspace, eos, diffusion_method, controller.t_current);
    const double accepted_dt_cap = std::min(candidates.hydro, candidates.diffusion_sts);
    double dt_burn_global = 1.0e99;

    const auto pre_step_witness = device ? std::vector<FieldWitness>{} : capture_fields(control);
    MacroRollbackOutcome outcome{};
    outcome.repairs.reset(species.count());

    try {
        outcome.accepted_dt = driver::execute_driver_macro_attempts(
            runtime, controller, dt_burn_global, accepted_dt_cap,
            [&](double dt, std::uint64_t attempt_index) {
                outcome.attempts = attempt_index;
                if (device && timed_flux && attempt_index > 1) {
                    // Timestep selection cached Diffusion at this version/time.
                    // After rollback its previous faces alias rejected writes.
                    const int before = initial_samples;
                    runtime.ensure_fluid_ghosts(StateSlot::Current, controller.t_current,
                                                boundary::BoundaryPurpose::Diffusion);
                    require(initial_samples > before, "retry reused rejected physical controls");
                }
                bc.configure_stage(controller.t_current, boundary::BoundaryPurpose::Hydro);
                auto stage_context = runtime.stage_context();
                stage_context.step_start_time = controller.t_current;
                stage_context.step_dt = dt;
                stage_context.configure_boundary_context = [&](double t, boundary::BoundaryPurpose p) {
                    bc.configure_stage(t, p);
                };
                if (bc.has_user()) {
                    stage_context.physical_boundary_preparation =
                        [&](StateSlot slot, double t, boundary::BoundaryPurpose purpose) {
                            bc.configure_stage(t, purpose);
                            runtime.ensure_fluid_ghosts(slot, t, purpose);
                        };
                    runtime.bind_boundary_accounting(stage_context);
                }
                bool second_half = false;
                const scheduler::StageBinding stage_binding(stage_context, runtime.handles());
                (void)stage_binding;
                return driver::execute_driver_macro_step(
                    runtime, stage_context, &hydro, true,
                    [&](driver::BurnHalf half, double half_dt, state::CompletionToken token) {
                        const auto done = driver::execute_burn_half(
                            runtime, workspace, eos, burner, half, half_dt, dt_burn_global, token);
                        if (force_second_half_spike_on_first_attempt
                            && attempt_index == 1
                            && half == driver::BurnHalf::Second) {
                            dt_burn_global = 0.25 * dt;
                        }
                        return done;
                    },
                    [&](double half_dt) {
                        ++outcome.diff_calls;
                        double dt_fe = candidates.diffusion_forward_euler;
                        if (second_half && bc.has_user())
                            dt_fe = std::min(dt_fe, driver::evaluate_diffusion_forward_euler_dt(
                                runtime, workspace, eos, stage_context.boundary_start_time));
                        second_half = true;
                        driver::advance_diffusion(
                            runtime, workspace, stage_context, eos, diffusion_method,
                            controller.step_count, half_dt, dt_fe);
                    },
                    [&](double hydro_dt) {
                        ++outcome.hydro_calls;
                        driver::advance_hydro(
                            runtime, workspace, stage_context, &plan, hydro_dt,
                            selected_rk2, nullptr, &hydro);
                    },
                    [](driver::CpuStage, auto&& fn) { fn(); },
                    &dt_burn_global);
            },
            &workspace, nullptr);
    } catch (...) {
        if (!device) {
            for (const auto& w : pre_step_witness) w.matches(control, false);
        }
        require(workspace.cuda_diffusion_schedule.empty(),
                "aborted macro-step leaked CUDA diffusion schedule records");
        throw;
    }

    if (device) runtime.materialize_current_for_host();
    outcome.cuda_diff_records = workspace.cuda_diffusion_schedule.size();
    outcome.cache_generation = workspace.cuda_diffusion_cache_generation;
    if (timed_flux) {
        require(initial_samples > 0 && later_samples > 0,
                "thermal controls were not sampled across the step");
        outcome.hydro_budget = runtime.hydro_boundary_budget();
        outcome.diffusion_budget = runtime.diffusion_boundary_budget();
    }
    outcome.repairs = runtime.repair_budget();
    for (int id : active) {
        const auto& b = control.pool->GetBlock(id);
        for (int i = b.grid.Is(); i < b.grid.Ie(); ++i) {
            const int c = b.grid.GetIndex(i, 0, 0);
            outcome.final_eng.push_back(b.fluid_state.eng[c]);
            outcome.final_he4.push_back(b.fluid_state.X(0, c));
        }
    }
    return outcome;
}

void burn_macro_rollback_transaction_parity(bool test_cuda)
{
    for (bool device : {false, true}) {
        if (device && !test_cuda) continue;
        // 1. BurnFirst short-circuit rollback + step shrink + clean commit.
        const auto disabled = run_macro_rollback_case(
            device, false, 1.0e-5, 1.0e-12, 1.0e-3, false);
        require(disabled.attempts == 1 && disabled.hydro_calls == 1 && disabled.diff_calls == 2,
                "burn_macro_rollback=false altered single-attempt execution");

        const auto first_half_rb = run_macro_rollback_case(
            device, true, 1.0e-5, 1.0e-12, 1.0e-2, false);
        require(first_half_rb.attempts >= 2
                && first_half_rb.accepted_dt < disabled.accepted_dt
                && first_half_rb.hydro_calls < first_half_rb.attempts
                && first_half_rb.hydro_calls >= 1
                && first_half_rb.diff_calls == 2 * first_half_rb.hydro_calls,
                "BurnFirst exceed did not short-circuit before Diffusion/Hydro and retry cleanly");
        if (device) {
            require(first_half_rb.cuda_diff_records == 2,
                    "CUDA diffusion schedule did not retain exactly accepted attempt halves");
        }

        // 2. BurnSecond full 5-segment rollback (after Diffusion + Hydro slot rotations)
        //    must match a clean single-attempt run started directly at the shrunken dt bit-for-bit!
        const auto second_half_rb = run_macro_rollback_case(
            device, true, 1.0e-8, 1.0e-12, 1.0e10, true);
        require(second_half_rb.attempts == 2
                && second_half_rb.hydro_calls == 2
                && second_half_rb.diff_calls == 4,
                "BurnSecond exceed did not roll back full 5-segment macro step and retry");
        if (device) {
            require(second_half_rb.cuda_diff_records == 2,
                    "BurnSecond rollback leaked rejected CUDA diffusion schedule entries");
        }
        const auto direct_shrunk = run_macro_rollback_case(
            device, false, second_half_rb.accepted_dt, 1.0e-12, 1.0e10, false);
        require(bits(second_half_rb.accepted_dt, direct_shrunk.accepted_dt)
                && bits(second_half_rb.final_eng, direct_shrunk.final_eng)
                && bits(second_half_rb.final_he4, direct_shrunk.final_he4)
                && repairs_equal(second_half_rb.repairs, direct_shrunk.repairs),
                "BurnSecond rollback left residual state/slot/repair mutation vs direct shrunken step");

        const auto timed = run_macro_rollback_case(
            device, true, 1.e-8, 1.e-12, 1.e10, true, true);
        const auto timed_direct = run_macro_rollback_case(
            device, false, timed.accepted_dt, 1.e-12, 1.e10, false, true);
        require(timed.attempts == 2 && bits(timed.accepted_dt, timed_direct.accepted_dt)
                && bits(timed.final_eng, timed_direct.final_eng)
                && bits(timed.final_he4, timed_direct.final_he4)
                && !timed.hydro_budget.empty()
                && bits(timed.hydro_budget, timed_direct.hydro_budget)
                && std::any_of(timed.diffusion_budget.begin(), timed.diffusion_budget.end(),
                               [](double value) { return value != 0.; })
                && bits(timed.diffusion_budget, timed_direct.diffusion_budget)
                && timed.cache_generation == timed_direct.cache_generation
                && timed.cuda_diff_records == timed_direct.cuda_diff_records,
                "retry drifted from direct time-dependent fluxes or RKL history");

        // 3. Unrecoverable violation at dt_min fails closed and unwinds pre-step state cleanly.
        bool aborted = false;
        try {
            (void)run_macro_rollback_case(device, true, 1.0e-5, 1.0e-5, 1.0e-4, false);
        } catch (const std::runtime_error& err) {
            aborted = std::string(err.what()).find("dt too small") != std::string::npos;
        }
        require(aborted, "macro-step rollback at dt_min did not fail closed with dt too small");
    }

    if (test_cuda) {
        const auto host_rb = run_macro_rollback_case(
            false, true, 1.0e-5, 1.0e-12, 1.0e-2, false);
        const auto cuda_rb = run_macro_rollback_case(
            true, true, 1.0e-5, 1.0e-12, 1.0e-2, false);
        require(host_rb.attempts == cuda_rb.attempts,
                "Host/CUDA burn_macro_rollback attempt count diverged");
        require(std::abs(cuda_rb.accepted_dt - host_rb.accepted_dt)
                    <= 1.0e-12 * host_rb.accepted_dt,
                "Host/CUDA burn_macro_rollback accepted_dt diverged");
        for (std::size_t idx = 0; idx < host_rb.final_eng.size(); ++idx) {
            const double scale = std::max(1.0, std::abs(host_rb.final_eng[idx]));
            require(std::abs(cuda_rb.final_eng[idx] - host_rb.final_eng[idx]) <= 1.0e-11 * scale
                    && std::abs(cuda_rb.final_he4[idx] - host_rb.final_he4[idx]) <= 1.0e-11,
                    "Host/CUDA burn_macro_rollback final state diverged");
        }
    }
}

struct SelfGravityRollbackOutcome {
    double accepted_dt = 0.0;
    std::uint64_t attempts = 0;
    std::uint64_t hydro_calls = 0;
    std::uint64_t diff_calls = 0;
    std::size_t high_time_robin_samples = 0;
    std::uint64_t reverted_boundary_rebuilds = 0;
    std::vector<double> final_rho;
    std::vector<double> final_mom_u;
    std::vector<double> final_eng;
    std::vector<double> final_he4;
    std::vector<double> final_potential;
    state::RepairBudget repairs;
    std::vector<int> solve_iterations;
    std::vector<double> solve_rhs_rms;
    std::vector<double> solve_residual;
    std::vector<double> boundary_pot_energy;
    std::vector<double> boundary_delta_energy;
    std::vector<double> boundary_exchange;
    std::vector<double> boundary_cumulative;
};

enum class SelfGravityRollbackMode {
    DirectTargetDt,
    ConsecutiveSecondHalfAcrossRobinRebuild,
    FirstHalfShortCircuit,
    AbortAtDtMin,
    FailPrecommitFence,
};

SelfGravityRollbackOutcome run_self_gravity_macro_rollback_case(
    bool device, SelfGravityRollbackMode mode, const std::string& tag)
{
    constexpr double t_start = 8.5e-7;
    constexpr double dt_warmup = 0.5e-7;   // advances t: 8.5e-7 -> 9.0e-7 (< 1.0e-6)
    constexpr double t_switch = 1.0e-6;    // Robin structure jump: a = 1.0 -> 2.5
    constexpr double dt_try1 = 2.0e-7;     // RK2 stage 2 at 1.10e-6 > t_switch (rebuild #1)
    constexpr double dt_try2 = 1.2e-7;     // RK2 stage 2 at 1.02e-6 > t_switch (rebuild #2)
    constexpr double dt_target = 0.5e-7;   // RK2 stage 2 at 9.50e-7 < t_switch (accepted)

    const auto out_dir = std::filesystem::temp_directory_path()
        / ("arch_sg_rb_" + tag + "_"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(out_dir);
    struct DirCleanup {
        std::filesystem::path p;
        ~DirCleanup() noexcept {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
    } dir_cleanup{out_dir};

    SimConfig config;
    config.io.out_dir = out_dir.string();
    config.io.tmax = 1.0;
    config.grid.dim = 1;
    config.grid.geometry = "cartesian";
    config.grid.nblockx1 = 2;
    config.grid.nblockx2 = 0;
    config.grid.nblockx3 = 0;
    config.grid.amr_max_blocks = 4;
    config.grid.x1_min = 0.0;
    config.grid.x1_max = 2.0e6;
    config.grid.x1l_boundary_type = "reflecting";
    config.grid.x1r_boundary_type = "reflecting";
    config.amr.lrefinemin = 0;
    config.amr.lrefinemax = 0;
    config.numerics.time_integrator = "RK2";
    config.numerics.solver_name = "HLLC";
    config.numerics.reconstruction = "pcm";
    config.numerics.limiter = "minmod";
    config.numerics.cfl = 0.8;
    config.numerics.tstep_change_factor = 10.0;
    config.numerics.dt_init = dt_warmup;
    config.numerics.dt_min = (mode == SelfGravityRollbackMode::AbortAtDtMin)
        ? dt_warmup : 1.0e-12;
    config.numerics.sml_rho = 1.0e-12;
    config.numerics.min_eint = 1.0e-10;
    config.numerics.max_eint = 1.0e30;
    config.physics.gamma = 5.0 / 3.0;
    config.physics.gravity.type = "self";
    config.physics.gravity.boundary = "user";
    config.physics.gravity.relative_tolerance = 1.0e-10;
    config.physics.gravity.absolute_tolerance = 1.0e-12;
    config.physics.gravity.max_cycles = 40;
    config.physics.burn.use_burn = true;
    config.physics.burn.network_name = "iso7";
    config.physics.burn.use_nse = false;
    config.physics.burn.nuclearDensMin = 1.0e5;
    config.physics.burn.nuclearTempMin = 1.5e9;
    config.physics.burn.smallt = 1.0e6;
    config.physics.burn.smallx = 1.0e-20;
    config.physics.burn.enucDtFactor = 1.0e10;
    config.physics.burn.burn_macro_rollback =
        (mode != SelfGravityRollbackMode::DirectTargetDt);
    config.physics.diffusion.use_diffusion = true;
    config.physics.diffusion.integrator = "RKL2";
    config.physics.diffusion.use_thermal_diffusion = true;
    config.physics.diffusion.alpha_therm = 1.0e2;
    config.physics.diffusion.diff_cfl = 0.8;
    config.physics.diffusion.max_stages = 16;

    SpeciesManager species;
    NetIso7::RegisterSpecies(species);
    for (auto& sp : species.species_list) {
        sp.gamma_ref = config.physics.gamma;
        sp.Cv_ref = 1.5 * 8.314462618e7 / sp.A;
    }
    IdealGas eos(config.physics.gamma, species);

    std::size_t high_time_samples = 0;
    boundary::ResolvedUserBoundaries callbacks;
    callbacks.identity = "time-varying-robin-gravity-boundary";
    callbacks.gravity = [&](const boundary::GravityBoundaryContext& ctx) {
        if (ctx.time >= t_switch) ++high_time_samples;
        const double robin_a = (ctx.time < t_switch) ? 1.0 : 2.5;
        return boundary::GravityBoundaryData::Robin(robin_a, 1.0e5, -1.0e12 * (1.0 + ctx.time));
    };
    boundary::UserBoundarySelection grav_selection{callbacks, &config, &species};

    amr::AMRControl control(config.grid.amr_max_blocks, 1);
    control.tree->InitRootGrid(config, species.count());
    control.flux_register.EnsureSpecies(species.count());
    const auto& active = control.tree->GetActiveBlocks();
    for (std::size_t b_idx = 0; b_idx < active.size(); ++b_idx) {
        auto& b = control.pool->GetBlock(active[b_idx]);
        for (int i = 0; i < b.grid.GetTotalX(); ++i) {
            const int c = b.grid.GetIndex(i, 0, 0);
            const double x_coord = b.grid.GetCellCenterX(i) / config.grid.x1_max;
            const double rho = 2.0e7 * (1.0 + 0.08 * std::cos(std::numbers::pi * x_coord));
            const double temp = 2.6e9;
            std::vector<double> x(species.count(), 0.0);
            x[0] = 0.5;
            x[1] = 0.5;
            const double eint = eos.get_eint_from_T(rho, temp, x.data());
            for (auto* slot : slots(b)) {
                slot->set(c, {rho, 0.0, 0.0, 0.0, rho * eint});
                for (int s = 0; s < species.count(); ++s) slot->X(s, c) = x[s];
            }
        }
    }

    RunState start;
    start.time = t_start;
    start.repairs.reset(species.count());
    SimulationController controller(config, start);
    BCHandler bc(config, callbacks);
    bc.bind(eos, species);
    bc.configure_stage(controller.t_current, boundary::BoundaryPurpose::Hydro);
    driver::DriverRuntime runtime(control, bc, config, species, controller, callbacks);
    runtime.initialize_topology();

    dispatch::ResolvedExecutionPlan plan{};
    plan.flux = dispatch::FluxId::Hllc;
    plan.reconstruction = dispatch::ReconstructionId::Pcm;
    plan.limiter = dispatch::LimiterId::MinMod;
    plan.time_integrator = dispatch::TimeIntegratorId::Rk2;
    plan.eos = dispatch::EosId::Ideal;
    plan.network = dispatch::NetworkId::Iso7;
    plan.ode_solver = dispatch::OdeSolverId::BeNr;
    plan.linear_solver = dispatch::LinearSolverId::DenseLu;
    plan.diffusion_integrator = dispatch::DiffusionIntegratorId::Rkl2;
    const auto diffusion_method = Numerics::Diffusion::resolve_rkl_method(
        true, plan.diffusion_integrator);

    if (device) {
#if ARCH_CUDA_BUILD_ENABLED
        auto launch = cuda::make_cuda_launch_config(plan, config);
        launch.self_gravity = true;
        const auto bindings = runtime.prepare_backend_bindings();
        runtime.install_backend(cuda::make_cuda_backend(
            bindings, 0, launch, species, eos));
        runtime.upload_initial_state();
#else
        throw std::runtime_error("CUDA build disabled");
#endif
    }

    Physical::Gravity::SelfGravity self_gravity(config.physics.gravity, &grav_selection);
    const bool fail_fence = mode == SelfGravityRollbackMode::FailPrecommitFence;
    std::shared_ptr<GravityExecutionWitness> execution;
    if (fail_fence) {
        require(!device, "fence failure double requires Host execution");
        execution = std::make_shared<GravityExecutionWitness>();
        self_gravity.set_execution(execution);
    }
    SelfGravityRollbackOutcome outcome{};
    outcome.repairs.reset(species.count());

    {
        driver::GravityStage gravity_stage(runtime, &self_gravity);
        require(gravity_stage.supports_macro_step_journal(
                    device ? state::ExecutionSide::Device : state::ExecutionSide::Host),
                "GravityStage must support macro-step journal on both Host and CUDA");

        // Negative witness on CUDA: publishing gravity without completing GPU Hydro
        // consumption MUST be rejected by GravityStage::accept()!
        if (device) {
            const auto& rk2_first =
                scheduler::supported_hydro_time_plan(scheduler::HydroMethod::RK2).stages.front();
            gravity_stage.begin_macro_step();
            (void)gravity_stage.prepare({
                scheduler::HydroMethod::RK2, rk2_first, runtime.handles(),
                state::ExecutionSide::Device, runtime.stage_context().ledger,
                controller.t_current, dt_warmup});
            bool unconsumed_rejected = false;
            try {
                gravity_stage.accept(rk2_first);
            } catch (const std::logic_error&) {
                unconsumed_rejected = true;
            }
            require(unconsumed_rejected,
                    "CUDA GravityStage accepted published gravity before GPU Hydro completion");
            gravity_stage.discard_macro_step();
        }

        using HostBurn = Solver_BE_NR<NetIso7, DenseMatrixData<NetIso7::ODE_NEQ>, DenseLUSolver>;
        const auto burner = BurnerHandle<IdealGas>::bind<HostBurn>();
        Numerics::HydroSolverImpl<IdealGas, FluxHLLC<PCMReconstruction>> hydro(eos);
        driver::DriverStageWorkspace workspace;

        GravitySourceBudget source_budget;
        GravityHydroWitness observed_hydro(hydro, source_budget);
        if (fail_fence) {
            // Only the final RK2 input has crossed the Robin jump. Arm after
            // real source consumption so no solver setup/solve fence can fire it.
            observed_hydro.after_evaluate = [&] {
                if (high_time_samples) execution->memory->fail_next_fence.store(true);
            };
        }
        const Numerics::IHydroSolver* solver = &hydro;
        if (fail_fence) solver = &observed_hydro;
        const auto run_one_macro_step = [&](double cap_dt, bool inject_spikes) {
            const auto candidates = driver::calculate_timestep_candidates(
                runtime, workspace, eos, diffusion_method, controller.t_current);
            double dt_burn_global = 1.0e99;
            const double dt_used = driver::execute_driver_macro_attempts(
                runtime, controller, dt_burn_global, cap_dt,
                [&](double dt, std::uint64_t attempt_index) {
                    if (inject_spikes) outcome.attempts = attempt_index;
                    bc.configure_stage(controller.t_current, boundary::BoundaryPurpose::Hydro);
                    auto stage_context = runtime.stage_context();
                    stage_context.step_start_time = controller.t_current;
                    stage_context.step_dt = dt;
                    stage_context.hydro_preparation = &gravity_stage;
                    stage_context.configure_boundary_context =
                        [&](double t, boundary::BoundaryPurpose p) {
                            bc.configure_stage(t, p);
                        };
                    const scheduler::StageBinding stage_binding(
                        stage_context, runtime.handles());
                    (void)stage_binding;
                    return driver::execute_driver_macro_step(
                        runtime, stage_context, &hydro, true,
                        [&](driver::BurnHalf half, double half_dt, state::CompletionToken token) {
                            const auto done = driver::execute_burn_half(
                                runtime, workspace, eos, burner, half, half_dt,
                                dt_burn_global, token);
                            if (inject_spikes) {
                                if (mode == SelfGravityRollbackMode::AbortAtDtMin
                                    && half == driver::BurnHalf::Second) {
                                    dt_burn_global = .5 * dt;
                                } else if (mode == SelfGravityRollbackMode::FirstHalfShortCircuit
                                    && attempt_index == 1
                                    && half == driver::BurnHalf::First) {
                                    dt_burn_global = dt_target / 0.9;
                                } else if (mode == SelfGravityRollbackMode::ConsecutiveSecondHalfAcrossRobinRebuild
                                           && half == driver::BurnHalf::Second) {
                                    if (attempt_index == 1) dt_burn_global = dt_try2 / 0.9;
                                    else if (attempt_index == 2) dt_burn_global = dt_target / 0.9;
                                }
                            }
                            return done;
                        },
                        [&](double half_dt) {
                            if (inject_spikes) ++outcome.diff_calls;
                            driver::advance_diffusion(
                                runtime, workspace, stage_context, eos, diffusion_method,
                                controller.step_count, half_dt, candidates.diffusion_forward_euler);
                        },
                        [&](double hydro_dt) {
                            if (inject_spikes) ++outcome.hydro_calls;
                            driver::advance_hydro(
                                runtime, workspace, stage_context, &plan, hydro_dt,
                                selected_rk2, &self_gravity, solver);
                        },
                        [](driver::CpuStage, auto&& fn) { fn(); },
                        &dt_burn_global);
                },
                &workspace, &gravity_stage);
            gravity_stage.invalidate();
            controller.advance(dt_used);
            gravity_stage.flush_committed_diagnostics();
            return dt_used;
        };

        // Step 1 (Warmup): 8.5e-7 -> 9.0e-7 (populates warm-start potential & accepted TSV history).
        const double warmup_used = run_one_macro_step(dt_warmup, false);
        require(bits(warmup_used, dt_warmup), "SelfGravity warmup step dt drifted");
        high_time_samples = 0;

        // Step 2 (Test step from 9.0e-7):
        const auto saved_generation = workspace.cuda_diffusion_cache_generation;
        const auto saved_records = workspace.cuda_diffusion_schedule.size();
        const double step2_cap = (mode == SelfGravityRollbackMode::DirectTargetDt
            || mode == SelfGravityRollbackMode::AbortAtDtMin) ? dt_target : dt_try1;
        try {
            outcome.accepted_dt = run_one_macro_step(step2_cap, true);
            if (mode == SelfGravityRollbackMode::DirectTargetDt) outcome.attempts = 1;
        } catch (const std::runtime_error& error) {
            if (fail_fence) {
                if (std::string(error.what()) != "injected precommit fence failure") throw;
                require(self_gravity.reverted_boundary_rebuilds() == 1,
                        "precommit fence failure did not restore the previous operator");
            } else if (mode != SelfGravityRollbackMode::AbortAtDtMin
                       || std::string(error.what()) != "dt too small. Simulation aborted.") throw;
            require(outcome.attempts == 1 && outcome.hydro_calls == 1
                    && outcome.diff_calls == (fail_fence ? 1 : 2)
                    && controller.step_count == 1 && bits(controller.dt_old, dt_warmup)
                    && bits(controller.t_current, t_start + dt_warmup)
                    && !gravity_stage.macro_step_journal_active()
                    && workspace.cuda_diffusion_cache_generation == saved_generation
                    && workspace.cuda_diffusion_schedule.size() == saved_records,
                    "failed SelfGravity attempt advanced or published partial state");
            gravity_stage.flush_committed_diagnostics();
            for (auto name : {"gravity_solves.tsv", "gravity_boundary_exchange.tsv"}) {
                std::ifstream in(out_dir / name);
                std::string line;
                int rows = 0;
                while (std::getline(in, line)) if (!line.empty() && line[0] != '#') ++rows;
                require(rows == 3, "aborted SelfGravity step changed warmup diagnostics");
            }
            return outcome;
        }
        require(mode != SelfGravityRollbackMode::AbortAtDtMin && !fail_fence,
                "SelfGravity accepted a rejected macro-step");

        // Prepare accepted current gravity at final time (9.5e-7) so we can compare GPOT!
        gravity_stage.prepare_current(controller.t_current, false);
        outcome.final_potential = self_gravity.potential();
        outcome.high_time_robin_samples = high_time_samples;
        outcome.reverted_boundary_rebuilds = self_gravity.reverted_boundary_rebuilds();
    }

    if (device) runtime.materialize_current_for_host();
    outcome.repairs = runtime.repair_budget();
    for (int id : active) {
        const auto& b = control.pool->GetBlock(id);
        for (int i = b.grid.Is(); i < b.grid.Ie(); ++i) {
            const int c = b.grid.GetIndex(i, 0, 0);
            outcome.final_rho.push_back(b.fluid_state.rho[c]);
            outcome.final_mom_u.push_back(b.fluid_state.mom_u[c]);
            outcome.final_eng.push_back(b.fluid_state.eng[c]);
            outcome.final_he4.push_back(b.fluid_state.X(0, c));
        }
    }

    // Parse gravity_solves.tsv (expect 1 header + 2 warmup + 2 step-2 = 5 lines).
    {
        std::ifstream in(out_dir / "gravity_solves.tsv");
        std::string line;
        bool header = true;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            if (header) { header = false; continue; }
            std::istringstream iss(line);
            double t = 0., rhs_rms = 0., residual = 0., target = 0.;
            int stg = 0, iters = 0;
            std::uint64_t ep = 0, gen = 0, cells = 0;
            iss >> t >> stg >> ep >> gen >> cells >> iters >> rhs_rms >> residual >> target;
            outcome.solve_iterations.push_back(iters);
            outcome.solve_rhs_rms.push_back(rhs_rms);
            outcome.solve_residual.push_back(residual);
        }
    }
    // Parse gravity_boundary_exchange.tsv (expect 1 comment + 1 header + 4 rows).
    {
        std::ifstream in(out_dir / "gravity_boundary_exchange.tsv");
        std::string line;
        bool saw_header = false;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            if (!saw_header) { saw_header = true; continue; }
            std::istringstream iss(line);
            double t = 0., prev_t = 0., pe = 0., dpe = 0., exch = 0., cum = 0.;
            int stg = 0;
            iss >> t >> prev_t >> stg >> pe >> dpe >> exch >> cum;
            outcome.boundary_pot_energy.push_back(pe);
            outcome.boundary_delta_energy.push_back(dpe);
            outcome.boundary_exchange.push_back(exch);
            outcome.boundary_cumulative.push_back(cum);
        }
    }
    return outcome;
}

void burn_self_gravity_macro_rollback_parity(bool test_cuda)
{
    for (bool device : {false, true}) {
        if (device && !test_cuda) continue;
        const std::string side_tag = device ? "cuda" : "host";

        const auto direct = run_self_gravity_macro_rollback_case(
            device, SelfGravityRollbackMode::DirectTargetDt, side_tag + "_direct");
        require(direct.attempts == 1
                && direct.solve_iterations.size() == 5
                && direct.boundary_cumulative.size() == 5
                && direct.high_time_robin_samples == 0
                && direct.reverted_boundary_rebuilds == 0,
                "direct SelfGravity reference run shape drifted");

        // 1. Two consecutive BurnSecond rejections crossing Robin structure jump
        //    (t = 1.0e-6, triggering rebuild_boundary twice!) must roll back
        //    operator, warm-start potential, and boundary diagnostics to 0 ULP!
        const auto robin_rb = run_self_gravity_macro_rollback_case(
            device, SelfGravityRollbackMode::ConsecutiveSecondHalfAcrossRobinRebuild,
            side_tag + "_robin_rb");
        require(robin_rb.attempts == 3
                && robin_rb.hydro_calls == 3
                && robin_rb.diff_calls == 6
                && robin_rb.high_time_robin_samples >= 2
                && robin_rb.reverted_boundary_rebuilds == 2
                && robin_rb.solve_iterations.size() == 5
                && robin_rb.boundary_cumulative.size() == 5,
                "consecutive BurnSecond rejections with Robin rebuild leaked rows or missed retries");
        require(bits(robin_rb.accepted_dt, direct.accepted_dt)
                && bits(robin_rb.final_rho, direct.final_rho)
                && bits(robin_rb.final_mom_u, direct.final_mom_u)
                && bits(robin_rb.final_eng, direct.final_eng)
                && bits(robin_rb.final_he4, direct.final_he4)
                && bits(robin_rb.final_potential, direct.final_potential)
                && repairs_equal(robin_rb.repairs, direct.repairs)
                && robin_rb.solve_iterations == direct.solve_iterations
                && bits(robin_rb.solve_rhs_rms, direct.solve_rhs_rms)
                && bits(robin_rb.solve_residual, direct.solve_residual)
                && bits(robin_rb.boundary_pot_energy, direct.boundary_pot_energy)
                && bits(robin_rb.boundary_delta_energy, direct.boundary_delta_energy)
                && bits(robin_rb.boundary_exchange, direct.boundary_exchange)
                && bits(robin_rb.boundary_cumulative, direct.boundary_cumulative),
                "SelfGravity + Robin rebuild macro-step rollback drifted from 0-ULP same-backend reference");

        // 2. BurnFirst short-circuit before Hydro/SelfGravity solve.
        const auto first_rb = run_self_gravity_macro_rollback_case(
            device, SelfGravityRollbackMode::FirstHalfShortCircuit,
            side_tag + "_first_rb");
        require(first_rb.attempts == 2
                && first_rb.hydro_calls == 1
                && first_rb.solve_iterations.size() == 5
                && bits(first_rb.final_eng, direct.final_eng)
                && bits(first_rb.final_potential, direct.final_potential),
                "BurnFirst short-circuit with SelfGravity drifted from 0-ULP reference");

        // 3. Fail-closed abort at dt_min with zero leaked gravity diagnostic rows.
        (void)run_self_gravity_macro_rollback_case(
            device, SelfGravityRollbackMode::AbortAtDtMin, side_tag + "_abort");
        if (!device)
            (void)run_self_gravity_macro_rollback_case(
                false, SelfGravityRollbackMode::FailPrecommitFence, side_tag + "_fence");

        if (device) {
#if ARCH_CUDA_BUILD_ENABLED
            cudaDeviceProp prop{};
            (void)cudaGetDeviceProperties(&prop, 0);
            std::cout << "CUDA_SELF_GRAVITY_ROLLBACK_WITNESS device_executed=true gpu=\""
                      << prop.name << "\" attempts=" << robin_rb.attempts
                      << " robin_rebuilds_reverted=" << robin_rb.reverted_boundary_rebuilds
                      << " committed_solves="
                      << robin_rb.solve_iterations.size() << " zero_ulp=1\n";
#endif
        }
    }

    if (test_cuda) {
        const auto host_sg = run_self_gravity_macro_rollback_case(
            false, SelfGravityRollbackMode::ConsecutiveSecondHalfAcrossRobinRebuild,
            "cross_host");
        const auto cuda_sg = run_self_gravity_macro_rollback_case(
            true, SelfGravityRollbackMode::ConsecutiveSecondHalfAcrossRobinRebuild,
            "cross_cuda");
        require(host_sg.attempts == cuda_sg.attempts,
                "Host/CUDA SelfGravity rollback attempt counts diverged");
        for (std::size_t i = 0; i < host_sg.final_eng.size(); ++i) {
            const double escale = std::max(1.0, std::abs(host_sg.final_eng[i]));
            const double pscale = std::max(1.0, std::abs(host_sg.final_potential[i]));
            require(std::abs(cuda_sg.final_eng[i] - host_sg.final_eng[i]) <= 1.0e-10 * escale
                    && std::abs(cuda_sg.final_potential[i] - host_sg.final_potential[i]) <= 1.0e-9 * pscale,
                    "Host/CUDA SelfGravity rollback final energy/potential exceeded cross-backend budget");
        }
    }
}

} // namespace

/** Added to the existing gravity_stage_contract executable; no new broad CI campaign. */
void test_host_hydro_transaction(){
    hydro_input_frame_metadata_roles();ordinary_hydro_domain_root_faces();
    ordinary_runtime_wall_routes();
    bool test_cuda = false;
#if ARCH_CUDA_BUILD_ENABLED
    int device_count = 0;
    if (cudaGetDeviceCount(&device_count) == cudaSuccess && device_count > 0)
        test_cuda = true;
#endif
    burn_shock_limiter_runtime_parity(test_cuda);
    macro_step_failure_paths();
    burn_macro_rollback_transaction_parity(test_cuda);
    burn_self_gravity_macro_rollback_parity(test_cuda);
}

/** Bounded modes of the existing executable, retaining its ordinary default. */
void test_curved_no_gravity(bool cost) {
    if(cost) {
        for(int roots:{4,8})for(int repeat=0;repeat<2;++repeat)
            for(const char* chart:{"spherical","cylindrical","cylindrical","spherical"})
            curved_runtime(chart,1.,roots,64,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,0.,0,true);
        return;
    }
    for(double inner:{0.,1.}) {
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Euler,selected_euler,false);
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false);
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Rk3,selected_rk3,false);
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,true);
        for(double rotation:{.08,2.,20.})
            curved_runtime("cylindrical",inner,2,200,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,true,rotation);
        for(int diffusion:{1,2})for(bool mixed:{false,true})
            curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,mixed,false,.08,diffusion);
        for(int diffusion:{0,2})
            curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,.08,diffusion,false,0,true);
    }
}

/** Diagnostic control: distinguish shared wall admissibility from the new
 * mixed angular measure, without treating a failed stress lane as accepted. */
void test_curved_reference_stress() {
    curved_runtime("spherical",1.,2,2000,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,true,20.);
    curved_runtime("cylindrical",1.,2,2000,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,true,20.,0,false,1);
}

/** Optional fields use the same native Runtime, RK, BC and AMR owners. */
void test_curved_optional_gravity() {
    for(double inner:{0.,1.})for(int gravity:{0,1,2,3,4}) {
        curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Euler,selected_euler,false,false,.08,0,false,0,false,gravity);
        curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,.08,0,false,0,false,gravity);
        curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk3,selected_rk3,true,false,.08,0,false,0,false,gravity);
    }
    for(int gravity:{3,4})curved_runtime("cylindrical",0.,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,.08,0,false,0,true,gravity);
}

/** Reuse the CPU conservation budgets with real resident Device stages.
 * Poison Host storage after preparation; only explicit output materialization
 * restores it. Axis/annulus, every RK, mixed levels and RKL use existing owners.
 */
void test_curved_device_runtime() {
    for(double inner:{0.,1.}) {
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Euler,selected_euler,false,false,.08,0,false,0,false,0,true);
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,.08,0,false,0,false,0,true);
        curved_runtime("cylindrical",inner,2,8,arch::dispatch::TimeIntegratorId::Rk3,selected_rk3,true,false,.08,0,false,0,false,0,true);
        curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,false,false,.08,0,false,1,true,0,true);
        for(int order:{1,2})curved_runtime("cylindrical",inner,2,4,arch::dispatch::TimeIntegratorId::Rk2,selected_rk2,true,false,.08,order,false,0,false,0,true);
    }
}

/** Matched fixed-work Device cost samples; this is not a science endpoint. */
void test_curved_device_cost() {
    for(int roots:{4,8})for(int repeat=0;repeat<4;++repeat)
        for(int order=0;order<2;++order) {
            const char* chart=((repeat+order)%2)?"spherical":"cylindrical";
            curved_runtime(chart,1.,roots,64,arch::dispatch::TimeIntegratorId::Rk2,
                selected_rk2,false,false,0.,0,true,0,false,0,true);
        }
}
