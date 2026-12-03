#pragma once
#include "core/MpiCollective.h"
#include <array>
#include <bit>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>

namespace arch::migration_restart_test {
using driver::DriverRuntime;
inline void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
inline bool bits(double a, double b) {
    return std::bit_cast<std::uint64_t>(a)==std::bit_cast<std::uint64_t>(b);
}
#include "NativeRollbackWitnesses.inc"

inline amr::LogicalBlockKey key_for(const DriverRuntime& rt, const amr::Block& b) {
    return {rt.configuration().grid.dim,b.level,b.logical_x1,b.logical_x2,b.logical_x3};
}
inline int local_index(DriverRuntime& rt, const amr::LogicalBlockKey& key) {
    const auto& ids=rt.control().tree->GetActiveBlocks();
    for(std::size_t i=0;i<ids.size();++i)
        if(key_for(rt,rt.control().pool->GetBlock(ids[i]))==key) return static_cast<int>(i);
    return -1;
}

inline void before_checkpoint(DriverRuntime& rt, SimulationController& ctrl) {
    const char* selected=std::getenv("ARCH_MPI_EXPERIMENT");
    if(!selected) throw std::runtime_error("test executable requires ARCH_MPI_EXPERIMENT");
    const std::string mode=selected;
    const auto [rank,size]=mpi::require_world();
    mpi::prepare([&] {
        require(size==2 && rt.backend()==nullptr,"experiment requires two CPU ranks");
        require(mode=="control" || mode=="inject" || mode=="resume","unknown experiment arm");
        require((mode=="resume")==rt.configuration().io.restart,"wrong fresh/restart arm");
    });
    if(mode=="resume" || ctrl.step_count!=4) return;
    auto& ctl=rt.control();
    const auto ids=ctl.tree->GetActiveBlocks();
    const auto handles=rt.handles();
    using U=std::uint64_t;
    std::array<U,10> descriptor{};
    mpi::prepare([&] {
        require(ids.size()>1 && ids.size()==handles.size(),"insufficient local active leaves");
        if(rank!=1) return;
        std::array<int,2> eligible{};
        std::array<int,2> best{-1,-1};
        for(std::size_t i=0;i<ids.size();++i) {
            const auto& block=ctl.pool->GetBlock(ids[i]);
            if(block.refine_flag!=0 || block.level<0 || block.level>1) continue;
            auto& candidate=best[block.level];
            ++eligible[block.level];
            if(candidate<0 || key_for(rt,block)<key_for(rt,ctl.pool->GetBlock(ids[candidate]))) candidate=static_cast<int>(i);
        }
        // A root leaf has no refined sibling group. Moving this accepted leaf
        // preserves family colocation required at subsequent production regrids.
        const int chosen=best[0];
        require(chosen>=0,"rank 1 has no quiescent root leaf compatible with subsequent regrids");
        const auto& selected_block=ctl.pool->GetBlock(ids[chosen]);
        const auto k=key_for(rt,selected_block);
        descriptor={static_cast<U>(k.dimension),static_cast<U>(k.level),k.logical_x1,k.logical_x2,k.logical_x3,
                    handles[chosen].uid.value,handles[chosen].epoch.value,static_cast<U>(eligible[0]),
                    static_cast<U>(eligible[1]),static_cast<U>(selected_block.refine_flag)};
    });
    mpi::check(MPI_Bcast(descriptor.data(),static_cast<int>(descriptor.size()),MPI_UINT64_T,1,MPI_COMM_WORLD));
    const amr::LogicalBlockKey key{static_cast<int>(descriptor[0]),static_cast<int>(descriptor[1]),static_cast<std::uint32_t>(descriptor[2]),static_cast<std::uint32_t>(descriptor[3]),static_cast<std::uint32_t>(descriptor[4])};
    const amr::AmrEndpoint source{key,{{descriptor[5]},{descriptor[6]}}};
    const auto time_before=ctrl.t_current;
    const auto dt_before=ctrl.dt_old;
    const int available=ctl.pool->GetNumAvailableBlocks();
    auto context=rt.stage_context();
    auto* ledger=&context.ledger;
    const auto version_before=context.clock.last_version();
    const auto token_before=context.clock.last_token();
    std::vector<MacroFieldWitness> fields;
    std::vector<LeafTopologyWitness> topology;
    mpi::prepare([&] {
        require((local_index(rt,key)>=0)==(rank==1),"source has incorrect original ownership");
        require(ctl.pool->GetNumReservedBlocks()==0,"allocation occupied at entry");
        if(mode=="inject") for(int id:ids) {
            fields.emplace_back(ctl.pool->GetBlock(id),id);
            topology.emplace_back(ctl.pool->GetBlock(id));
        }
    });
    int hook_hits=0;
    bool rejected=false;
    bool rollback_verified=false;
    bool candidate_issued=false;
    U local_fault_version=0, local_fault_token=0;
    std::string cause;
    auto emit=[&](const char* phase) {
        int index=local_index(rt,key);
        // Report accepted Current identities separately from the issuing clock.
        auto now=rt.stage_context();
        U min_version=UINT64_MAX,max_version=0,min_token=UINT64_MAX,max_token=0;
        for(const auto h:rt.handles()) {
            const auto current=now.ledger.inspect({h,state::StateSlot::Current}).interior;
            min_version=std::min(min_version,current.version.value);
            max_version=std::max(max_version,current.version.value);
            min_token=std::min(min_token,current.completion.value);
            max_token=std::max(max_token,current.completion.value);
        }
        std::ostringstream out;
        out<<"{\"arm\":\""<<mode<<"\",\"phase\":\""<<phase<<"\",\"rank\":"<<rank<<",\"step\":"<<ctrl.step_count
           <<",\"candidate_issued_on_rank\":"<<(candidate_issued?"true":"false")<<",\"local_fault_version\":"<<local_fault_version<<",\"local_fault_token\":"<<local_fault_token
           <<",\"rollback_state_verified\":"<<(rollback_verified?"true":"false")<<",\"accepted_current_version_min\":"<<min_version<<",\"accepted_current_version_max\":"<<max_version
           <<",\"accepted_current_token_min\":"<<min_token<<",\"accepted_current_token_max\":"<<max_token
           <<",\"pid\":"<<::getpid()<<",\"reason\":\""<<cause<<"\""
           <<",\"version_before\":"<<version_before<<",\"token_before\":"<<token_before
           <<",\"version_now\":"<<rt.stage_context().clock.last_version()<<",\"token_now\":"<<rt.stage_context().clock.last_token()
           <<",\"source\":1,\"dest\":0,\"dimension\":"<<key.dimension<<",\"level\":"<<key.level
           <<",\"x\":"<<key.logical_x1<<",\"y\":"<<key.logical_x2<<",\"z\":"<<key.logical_x3
           <<",\"source_eligible_level0\":"<<descriptor[7]<<",\"source_eligible_level1\":"<<descriptor[8]
           <<",\"selection_policy\":\"quiescent_root_leaf_preserves_sibling_families\",\"source_selected_refine_flag\":"<<descriptor[9]<<",\"uid\":"<<source.handle.uid.value<<",\"epoch_before\":"<<source.handle.epoch.value
           <<",\"owned_here\":"<<(index>=0?"true":"false")<<",\"local_leaves_before\":"<<ids.size()
           <<",\"local_leaves_now\":"<<rt.handles().size()<<",\"hook_hits\":"<<hook_hits
           <<",\"caught\":"<<(rejected?"true":"false")<<",\"local_epoch\":"<<(index<0?0:rt.handles().at(index).epoch.value)<<"}";
        const char* dir=std::getenv("ARCH_MPI_EXPERIMENT_TRACE_DIR");
        if(dir && *dir) {
            std::ofstream trace(std::filesystem::path(dir)/("rank-"+std::to_string(rank)+".jsonl"),std::ios::app);
            trace.exceptions(std::ios::failbit|std::ios::badbit);
            trace<<out.str()<<'\n'; trace.close();
        }
        std::cout<<"[MigrationExperiment] "<<out.str()<<std::endl;
    };
    mpi::prepare([&]{emit("before_transfer");});
    if(mode=="inject") {
        const auto metadata=ledger->snapshot_metadata(state::ExecutionSide::Host);
        try {
            rt.migrate_leaf(source,0,[&](DriverRuntime::LeafTransferPhase phase) {
                if(rank==1 && phase==DriverRuntime::LeafTransferPhase::ReadyToPublish) {
                    candidate_issued=true;
                    local_fault_version=context.clock.last_version();
                    local_fault_token=context.clock.last_token();
                }
                if(rank==0 && phase==DriverRuntime::LeafTransferPhase::TopologyActivated) {
                    local_fault_version=context.clock.last_version();
                    local_fault_token=context.clock.last_token();
                    ++hook_hits;
                    throw std::runtime_error("test receiver rejected activated ownership");
                }
            });
        } catch(const std::exception& error) {rejected=true;cause=error.what();}
        mpi::prepare([&] {
            require(rejected && hook_hits==(rank==0?1:0),"collective rejection or single receiver injection missing");
            require(cause==(rank==0?"test receiver rejected activated ownership":"MPI peer rejected preparation"),"unexpected ownership rejection cause");
            require(ctl.tree->GetActiveBlocks()==ids && rt.handles()==handles,"failed transfer published another topology");
            require(&rt.stage_context().ledger==ledger,"rollback replaced the original ledger");
            require(ledger->metadata_snapshot_matches(metadata),"rollback changed accepted ledger records");
            // The peer reaches ReadyToPublish in the same collective prepare.
            // Abort synchronizes the issuer high-watermarks to prevent reuse.
            require(candidate_issued==(rank==1),"unexpected proposal issuance on the rejecting/peer rank");
            require(local_fault_version==version_before+(rank==1) && local_fault_token==token_before+(rank==1),"incorrect local issuance before rejection agreement");
            require(context.clock.last_version()==version_before+1 && context.clock.last_token()==token_before+1,"abort did not retain exactly the one issued identity");
            require(available==ctl.pool->GetNumAvailableBlocks() && !ctl.pool->GetNumReservedBlocks(),"rollback changed local capacity");
            require((local_index(rt,key)>=0)==(rank==1),"rollback changed owner");
            require(bits(ctrl.t_current,time_before) && bits(ctrl.dt_old,dt_before) && ctrl.step_count==4,"rollback changed the clock");
            for(const auto& w:fields) w.check(ctl);
            for(const auto& w:topology) w.check(ctl.pool->GetBlock(w.id));
            rollback_verified=true;
            emit("rollback_verified");
        });
    }
    const auto issue_base_version=context.clock.last_version();
    const auto issue_base_token=context.clock.last_token();
    rt.migrate_leaf(source,0);
    mpi::prepare([&] {
        const int index=local_index(rt,key);
        require((index>=0)==(rank==0),"migration did not move ownership");
        require(rt.handles().size()==(rank==0?ids.size()+1:ids.size()-1),"incorrect local leaf count after transfer");
        require(ctl.pool->GetNumReservedBlocks()==0,"migration leaked reservation");
        auto after=rt.stage_context();
        require(after.clock.last_version()==issue_base_version+1 && after.clock.last_token()==issue_base_token+1,"expected exactly one successful scheduler publication");
        for(auto h:rt.handles()) {
            const auto current=after.ledger.inspect({h,state::StateSlot::Current});
            require(current.interior.version.value==issue_base_version+1 && current.interior.completion.value==issue_base_token+1,"migrated state ledger lacks the accepted publication");
        }
        if(rank==0) {
            const auto h=rt.handles().at(index);
            require(h.uid==source.handle.uid && h.epoch.value==source.handle.epoch.value+1,"wrong committed UID/epoch");
        }
        require(bits(ctrl.t_current,time_before) && bits(ctrl.dt_old,dt_before) && ctrl.step_count==4,"migration changed the clock");
        emit(mode=="inject"?"retry_committed":"transfer_committed");
    });
}
} // namespace arch::migration_restart_test
