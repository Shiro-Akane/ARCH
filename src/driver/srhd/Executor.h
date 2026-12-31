/** Only macro-step boundaries cross this interface. Backends own storage
 * and traversal, including checked publication of a migrated mesh.
 */
#pragma once

#include <functional>
#include <vector>

#include "amr/AMRControl.h"
#include "driver/srhd/Host.h"
#include "driver/srhd/Statistics.h"
#include "numerics/srhd/Line.h"

namespace arch::srhd {

enum class Checkpoint { Reaction, Interface, Heat, Migration, Activated };
using Inspection = std::function<void(Checkpoint)>;
enum class Role { Accepted, Trial, Next };

struct Layout {
    std::vector<amr::Block*> blocks;
    std::vector<int> offset;
    void gather(amr::AMRControl&, const SimConfig&);
};

class Executor {
protected:
    using Observer = amr::AmrTree::PreApplyRegridObserver;
    static constexpr int n = amr::BLOCK_NX;
    struct Stage {
        // Both stages use the same opening state, including its heat and species.
        Role opening, from, to;
        bool gathered;
        double weight;
    };

    const SimConfig& cfg_;
    const Material& material_;
    SrState model_;
    LineOptions options_;
    double root_dx_;
    const bool reacting_;
    Statistics accepted_, trial_;

    Executor(const SimConfig&, const Material&, SrState);
    // A successful Courant gather belongs to the next attempt only. The
    // executor is the sole writer between import and export. An external
    // change to accepted state requires a fresh import.
    const amr::AMRControl* gathered_{};
    virtual double estimate(amr::AMRControl&, double cfl) = 0;
    virtual void begin(amr::AMRControl&) = 0;
    virtual void burn(amr::AMRControl&, double dt, bool first, const Inspection&) = 0;
    virtual void stage(amr::AMRControl&, Stage, double dt, const Inspection&) = 0;
    virtual bool regrid(amr::AMRControl&, Role, const Observer&, const Inspection&) = 0;
    virtual void commit() = 0;

public:
    virtual ~Executor() = default;
    virtual void import_state(amr::AMRControl&) = 0;
    virtual void export_state(amr::AMRControl&) = 0;
    virtual double accepted_heat(int id, int k) const = 0;
    virtual void restore_heat(int id, int k, double Q) = 0;
    double courant(amr::AMRControl&, double cfl);
    virtual void report() const = 0;

    bool initial_pass(amr::AMRControl&, const Observer& observer = {}, const Inspection& inspect = {});
    void advance(amr::AMRControl&, double dt, bool adapt, const Inspection& inspect = {});
    const Statistics& statistics() const { return accepted_; }
};

} // namespace arch::srhd
