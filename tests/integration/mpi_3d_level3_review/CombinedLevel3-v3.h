#pragma once
#include "core/MpiCollective.h"
#include "core/files/FileFingerprint.h"
#include <array>
#include <map>
#include <bit>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace arch::combined_level3_test {
using Runtime = driver::DriverRuntime;
inline void check(bool ok,const char* msg) { if (!ok) throw std::runtime_error(msg); }
inline amr::LogicalBlockKey leaf(const amr::Block& b) {
    return {3,b.level,b.logical_x1,b.logical_x2,b.logical_x3};
}
inline backend::HostStateTransferView transfer(FluidState& s) {
    return {s.rho.data(),s.mom_u.data(),s.mom_v.data(),s.mom_w.data(),s.eng.data(),s.enuc_rate.data(),
        s.mass_fractions.empty()?nullptr:s.mass_fractions.data(),s.rho.size(),
        static_cast<std::size_t>(s.GetNumSpecies()),s.rho.size()};
}
// Hash every allocated byte of each field in Current/Next/Scratch, including padding.
inline std::string slots(Runtime& rt,std::size_t i) {
    const auto& block=rt.control().pool->GetBlock(rt.control().tree->GetActiveBlocks().at(i));
    std::array copies{block.fluid_state,block.state_next,block.state_scratch};
    if(rt.backend()) {
        std::array views{transfer(copies[0]),transfer(copies[1]),transfer(copies[2])};
        rt.backend()->read_ownership_slots(rt.backend_access(i,state::StateSlot::Current),views);
    }
    std::string all;
    for (const auto& s:copies)
        for(const auto* f:{&s.rho,&s.mom_u,&s.mom_v,&s.mom_w,&s.eng,&s.enuc_rate,&s.mass_fractions})
            all+=core::string_sha256({reinterpret_cast<const char*>(f->data()),f->size()*sizeof(double)});
    return core::string_sha256(all);
}
inline void at_checkpoint(Runtime& rt,SimulationController& ctrl) {
    const auto [rank,size]=mpi::require_world();
    const char* arm=std::getenv("ARCH_LEVEL3_ARM");
    const std::string mode=arm?arm:"";
    mpi::prepare([&]{
        check(size==2 && rt.configuration().grid.dim==3 && rt.configuration().amr.lrefinemax==3,"requires two ranks and Cartesian 3-D level three");
        check(mode=="control" || mode=="inject" || mode=="resume","expected experiment arm");
        check((mode=="resume")==rt.configuration().io.restart,"restart arm mismatch");
    });
    if(mode=="resume" || ctrl.step_count!=2) return;
    auto& ctl=rt.control();
    const auto ids=ctl.tree->GetActiveBlocks();
    const auto handles=rt.handles();
    // Only complete quiescent families can be relocated before the next normal regrid.
    std::map<amr::LogicalBlockKey,std::vector<int>> families;
    int best=-1;
    mpi::prepare([&]{
        const char* dir=std::getenv("ARCH_LEVEL3_TRACE");check(dir!=nullptr,"missing trace directory");
        std::ofstream pre(std::string(dir)+"/before-rank-"+std::to_string(rank)+".txt");
        for(std::size_t i=0;i<ids.size();++i) {
            const auto& b=ctl.pool->GetBlock(ids[i]);const auto k=leaf(b);
            pre<<k.level<<" "<<k.logical_x1<<" "<<k.logical_x2<<" "<<k.logical_x3<<" "<<b.refine_flag<<"\n";
            if(k.level==3 && b.refine_flag==0)
                families[{3,2,k.logical_x1/2,k.logical_x2/2,k.logical_x3/2}].push_back(static_cast<int>(i));
        }
        pre.close();check(bool(pre),"could not record pre-transfer topology");
        for(const auto& [key,children]:families)if(children.size()==8){
            for(const int i:children)if(best<0 || leaf(ctl.pool->GetBlock(ids[i]))<leaf(ctl.pool->GetBlock(ids[best])))best=i;
            break;
        }
    });
    int eligible=best>=0?rank:-1,src=-1;
    mpi::check(MPI_Allreduce(&eligible,&src,1,MPI_INT,MPI_MAX,MPI_COMM_WORLD));
    check(src>=0,"no quiescent level-three leaf at migration");
    const int dst=1-src;
    std::array<std::uint64_t,5> descriptor{};
    if(rank==src){
        const auto key=leaf(ctl.pool->GetBlock(ids[best]));
        descriptor={key.logical_x1,key.logical_x2,key.logical_x3,handles[best].uid.value,handles[best].epoch.value};
    }
    mpi::check(MPI_Bcast(descriptor.data(),5,MPI_UINT64_T,src,MPI_COMM_WORLD));
    const amr::LogicalBlockKey key{3,3,(std::uint32_t)descriptor[0],(std::uint32_t)descriptor[1],(std::uint32_t)descriptor[2]};
    const amr::AmrEndpoint endpoint{key,{{descriptor[3]},{descriptor[4]}}};
    const auto find=[&]()->int {
        const auto& active=ctl.tree->GetActiveBlocks();
        for(std::size_t i=0;i<active.size();++i)if(leaf(ctl.pool->GetBlock(active[i]))==key)return static_cast<int>(i);
        return -1;
    };
    int hits=0;
    if(mode=="inject"){
        auto context=rt.stage_context();
        const auto snapshot=context.ledger.snapshot_metadata(rt.backend()?state::ExecutionSide::Device:state::ExecutionSide::Host);
        const auto capacity=ctl.pool->GetNumAvailableBlocks();
        const auto time=std::bit_cast<std::uint64_t>(ctrl.t_current),dt=std::bit_cast<std::uint64_t>(ctrl.dt_old);
        std::vector<std::string> before;
        std::vector<backend::BackendStateAccess> leases;
        mpi::prepare([&]{
            for (std::size_t i=0;i<ids.size();++i) {
                before.push_back(slots(rt,i));
                if(rt.backend())leases.push_back(rt.backend_access(i,state::StateSlot::Current));
            }
        });
        std::string error;
        try {
            rt.migrate_leaf(endpoint,dst,[&](Runtime::LeafTransferPhase phase){
                if(rank==src && phase==Runtime::LeafTransferPhase::ReadyToPublish){
                    ++hits;throw std::runtime_error("level-three prepublication fault");
                }
            });
        } catch(const std::exception& e){error=e.what();}
        mpi::prepare([&]{
            check(error==(rank==src?"level-three prepublication fault":"MPI peer rejected preparation") && hits==(rank==src),"wrong rejection stage");
            check(ctl.tree->GetActiveBlocks()==ids && rt.handles()==handles && ((find()>=0)==(rank==src)),"rollback changed ownership or handles");
            check(context.ledger.metadata_snapshot_matches(snapshot),"rollback changed accepted ledger metadata");
            check(ctl.pool->GetNumAvailableBlocks()==capacity && ctl.pool->GetNumReservedBlocks()==0,"rollback changed pool capacity");
            check(ctrl.step_count==2 && std::bit_cast<std::uint64_t>(ctrl.t_current)==time && std::bit_cast<std::uint64_t>(ctrl.dt_old)==dt,"rollback changed clock");
            for(std::size_t i=0;i<ids.size();++i) {
                check(slots(rt,i)==before[i],"rollback changed resident state bytes");
                if(rt.backend())check(rt.backend()->contains(leases[i]),"rollback invalidated an accepted CUDA lease");
            }
        });
    }
    rt.migrate_leaf(endpoint,dst);
    mpi::prepare([&]{
        const int i=find();check((i>=0)==(rank==dst),"accepted leaf has wrong owner");
        if(rank==dst)check(rt.handles().at(i).uid==endpoint.handle.uid && rt.handles().at(i).epoch.value==endpoint.handle.epoch.value+1,"wrong transferred handle");
    });
    const amr::LogicalBlockKey parent{3,2,key.logical_x1/2,key.logical_x2/2,key.logical_x3/2};
    check(rt.coalesce_siblings(parent,dst),"expected the other seven siblings to join the transferred leaf");
    mpi::prepare([&]{
        check((find()>=0)==(rank==dst),"transferred leaf lost the accepted owner");
        const char* dir=std::getenv("ARCH_LEVEL3_TRACE");check(dir!=nullptr,"missing trace directory");
        std::ofstream out(std::string(dir)+"/transfer-rank-"+std::to_string(rank)+".txt",std::ios::out);
        out<<mode<<" "<<rank<<" "<<src<<" "<<dst<<" "<<key.logical_x1<<" "<<key.logical_x2<<" "<<key.logical_x3<<" "<<hits<<" "<<ctrl.step_count<<" "<<(rt.backend()?"cuda":"cpu")<<"\n";
        out.close();check(bool(out),"could not record transaction");
    });
}
}
