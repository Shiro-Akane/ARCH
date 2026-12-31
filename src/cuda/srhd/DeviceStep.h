/** One CUDA stream and its resident, transactional SRHD line. The controller
 * owns proposal order and publication. Current remains immutable until commit.
 */
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "driver/srhd/Device.h"
#include "cuda/microphysics/eos/owners/helm_eos_device_owner.h"
#include "cuda/srhd/Pool.h"

namespace arch::srhd::device {

struct Topology {
    Layout layout;
    std::map<int,amr::BlockUid> uid;
    amr::BlockIdentityAuthority identity;
    Buffer<double> widths;
    Buffer<int> levels;
    std::vector<double> dx;
    std::vector<int> level;
};

class DeviceStep final : public Executor {
    Session session_;
    std::unique_ptr<cuda::HelmEosDeviceOwner> helm_;
    Buffer<HelmEosView> table_;
    Buffer<Feedback> feedback_;
    Feedback opening_, latest_;
    Buffer<double> current_, trial_fields_, next_;
    Workspace workspace_;
    Topology active_, pending_;
    Buffer<amr::indicator::Selection> selection_;
    Buffer<Source> sources_;
    Buffer<int> tags_;
    std::vector<Source> recipe_;
    std::vector<int> flags_;
    std::vector<double> staging_;
    std::map<int,std::array<double,n>> snapshot_heat_;
    const amr::AMRControl* owner_{};
    bool checked_{}, snapshot_valid_{};

    Shape shape(const Topology&) const;
    Context context(const Topology&) const;
    Buffer<double>& fields(Role);
    Input input(Role);
    Output output(Role);
    void prepare(Topology&);
    void check();
    void reset(const Statistics&);
    double estimate(amr::AMRControl&, double cfl) override;
    void require_owner(const amr::AMRControl&) const;
    void begin(amr::AMRControl&) override;
    void burn(amr::AMRControl&, double dt, bool first, const Inspection&) override;
    void stage(amr::AMRControl&, Stage, double dt, const Inspection&) override;
    bool regrid(amr::AMRControl&, Role, const Observer&, const Inspection&) override;
    void mark(Role);
    void commit() override;

public:
    DeviceStep(const SimConfig&, const Material&, SrState, int device);
    ~DeviceStep() override;
    void import_state(amr::AMRControl&) override;
    void export_state(amr::AMRControl&) override;
    double accepted_heat(int id, int k) const override;
    void restore_heat(int id, int k, double Q) override;
    void report() const override;
};

} // namespace arch::srhd::device
