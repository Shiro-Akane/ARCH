/** Run the same transaction tests on either linked executor. Explicit
 * snapshots expose accepted device state after success and after failure.
 * This helper is used only in tests. Production exports on publication.
 */
#pragma once

#include "driver/srhd/Step.h"
#if ARCH_TEST_HAS_SRHD_CUDA
#include "driver/srhd/Device.h"
#include <cuda_runtime_api.h>
#endif
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace arch::srhd::test {

inline bool device_requested()
{
    const auto* flag=std::getenv("ARCH_TEST_SRHD_DEVICE");
    return flag && std::string_view(flag)=="1";
}

inline bool available()
{
    if (!device_requested()) return true;
#if ARCH_TEST_HAS_SRHD_CUDA
    int count=0;
    const auto status=cudaGetDeviceCount(&count);
    if (status==cudaSuccess && count>0) return true;
    if (status!=cudaSuccess && status!=cudaErrorNoDevice && status!=cudaErrorInsufficientDriver)
        throw std::runtime_error(cudaGetErrorString(status));
#endif
    std::cerr << "SKIP: SRHD CUDA test requires a CUDA build and visible device.\n";
    return false;
}

class Probe {
    std::unique_ptr<Executor> step_;
    bool initialized_{};
public:
    Probe(const SimConfig& cfg, const Material& matter, SrState model, int capacity=0)
    {
#if ARCH_TEST_HAS_SRHD_CUDA
        if (device_requested()) step_=make_device_executor(cfg,matter,model,0);
        else
#endif
            step_=std::make_unique<Step>(cfg,matter,model,capacity);
    }

    void bind(amr::AMRControl& mesh)
    {
        if (initialized_) return;
        step_->import_state(mesh);
        step_->export_state(mesh);
        initialized_=true;
    }
    Executor& executor() { return *step_; }

    bool initial_pass(amr::AMRControl& mesh)
    {
        bind(mesh);
        const bool changed=step_->initial_pass(mesh);
        step_->export_state(mesh);
        return changed;
    }
    double courant(amr::AMRControl& mesh, double cfl)
    {
        bind(mesh);
        return step_->courant(mesh,cfl);
    }
    void advance(amr::AMRControl& mesh, double dt, bool adapt, const Inspection& inspect={})
    {
        bind(mesh);
        try { step_->advance(mesh,dt,adapt,inspect); }
        catch (...) { step_->export_state(mesh); throw; }
        step_->export_state(mesh);
    }
    double accepted_heat(int id,int k) const { return step_->accepted_heat(id,k); }
    void restore_heat(int id,int k,double q) { step_->restore_heat(id,k,q); }
    const Statistics& statistics() const { return step_->statistics(); }
};

} // namespace arch::srhd::test
