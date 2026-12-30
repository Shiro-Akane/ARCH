/**
 * @file StateDiagnostics.h
 * @brief Accumulate floor-repair and state-admissibility evidence across execution paths.
 *
 * Workflow:
 * 1. Receive proposed state changes from host or device execution.
 * 2. Accumulate floor-repair and state-admissibility evidence across execution paths.
 * 3. Report repairs and conservation deltas without hiding them.
 */

#pragma once

#include "../core/MathClassification.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "../core/ArchPortability.h"

namespace arch::state {
// Exceptions cannot cross an OpenMP structured region. Workers preserve the
// first failure; the caller rethrows only after all workers have joined and
// before publishing the stage. No process-wide exit is used by the library.
class HostFailure {
    std::mutex mutex_;
    std::exception_ptr error_;
public:
    /** Capture the first worker failure for rethrow after an OpenMP region. */
    void capture_current() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!error_) error_ = std::current_exception();
    }
    /** Rethrow the captured failure on the calling thread. */
    void rethrow() const { if (error_) std::rethrow_exception(error_); }
};

// Compact per-block accounting, independent of fluid field layout. Indices
// 0/1: event count/affected volume; 2/3: signed/absolute mass; 4..6: momentum;
// 7/8: signed/absolute energy; 9: one triggering local cell. Species follow as
// signed/absolute pairs. The device borrows one row, never a host vector.
inline constexpr const char* existing_repair_semantics = "existing-volume-v1";
struct RepairView {
    double* values = nullptr;
    int species = 0;
    static constexpr int fixed_size = 10;
    static constexpr int event_count_index = 0;
    static constexpr int volume_index = 1;
    static constexpr int first_trigger_cell_index = 9;
    /** Accumulate one repair statistic on host or device. */
    ARCH_INLINE void add(int index, double value) const {
        if (!values) return;
#if defined(__CUDA_ARCH__)
        atomicAdd(values + index, value);
#else
        values[index] += value;
#endif
    }
    /** Count a repaired cell and preserve the first triggering local index. */
    ARCH_INLINE void event(double volume, int cell) const {
        if (!values) return;
#if defined(__CUDA_ARCH__)
        const double previous = atomicAdd(values, 1.0);
#else
        const double previous = values[0]++;
#endif
        if (previous == 0.0) values[9] = cell;
        add(1, volume);
    }
    /** Accumulate signed and absolute conserved-state changes. */
    ARCH_INLINE void conserved(double mass, double px, double py, double pz, double energy) const {
        add(2, mass); add(3, std::abs(mass));
        add(4, px); add(5, py); add(6, pz);
        add(7, energy); add(8, std::abs(energy));
    }
    /** Convert density deltas to integrals using the cell volume V.
     * The measure comes from the geometry owner. No physical repair is
     * authorized here; reject invalid measures/products before changing any
     * ledger slot. The third momentum slot is the ordinary w/phi component.
     */
    ARCH_INLINE bool conserved_density(double mass, double px, double py, double pz,
        double energy, double volume) const {
        if(!arch::math::isfinite(volume) || volume<=0.0) return false;
        const double dm=mass*volume, dx=px*volume, dy=py*volume;
        const double dz=pz*volume, de=energy*volume;
        if(!arch::math::isfinite(dm)||!arch::math::isfinite(dx)||!arch::math::isfinite(dy)
            ||!arch::math::isfinite(dz)||!arch::math::isfinite(de)) return false;
        conserved(dm,dx,dy,dz,de);
        return true;
    }
    /** Accumulate signed and absolute change for one species. */
    ARCH_INLINE void species_mass(int index, double delta) const {
        add(fixed_size + 2 * index, delta);
        add(fixed_size + 2 * index + 1, std::abs(delta));
    }
};

struct RepairBudget {
    std::vector<double> values;
    std::uint64_t block_uid = 0; // 0 identifies initialization before topology publication.
    int stage = 0; // 0 initialization/non-Hydro correction, 1..3 Hydro RK stage.
    double time = 0.0;
    double position[3]{}; // Physical coordinates of one triggering cell.

    RepairBudget() : RepairBudget(0) {}
    explicit RepairBudget(int species)
        : values(RepairView::fixed_size + 2 * species, 0.0) {}
    /** Infer species count from the compact statistic row. */
    int species() const { return static_cast<int>((values.size() - RepairView::fixed_size) / 2); }
    /** Clear the repair budget for a new species layout. */
    void reset(int species) { *this = RepairBudget(species); }
    /** Borrow the compact accounting row for a worker or kernel. */
    RepairView view() { return {values.data(), species()}; }
    /** Total number of floor-repair events accumulated in this budget. */
    double event_count() const noexcept {
        return values.size() > RepairView::event_count_index
            ? values[RepairView::event_count_index] : 0.0;
    }
    /** True when at least one floor-repair event has been recorded. */
    bool has_events() const noexcept { return event_count() > 0.0; }
    /** Local linear cell offset of the first triggering repair event. */
    int first_trigger_cell() const noexcept {
        return values.size() > RepairView::first_trigger_cell_index
            ? static_cast<int>(values[RepairView::first_trigger_cell_index]) : 0;
    }
    /** Merge a block budget while retaining the first triggering location. */
    void combine(const RepairBudget& other, double weight = 1.0) {
        if (values.size() < other.values.size()) values.resize(other.values.size(), 0.0);
        if (values[0] == 0.0 && other.values[0] > 0.0) {
            values[9] = other.values[9]; block_uid = other.block_uid;
            stage = other.stage; time = other.time;
            std::copy_n(other.position, 3, position);
        }
        values[0] += other.values[0];
        for (std::size_t i = 1; i < other.values.size(); ++i)
            if (i != 9) {
                // A negative recurrence gain may reverse a signed correction,
                // but cannot make its volume or absolute error budget negative.
                const bool absolute = i == 1 || i == 3 || i == 8
                    || (i >= RepairView::fixed_size
                        && (i - RepairView::fixed_size) % 2 == 1);
                values[i] += (absolute ? std::abs(weight) : weight) * other.values[i];
            }
    }
};
} // namespace arch::state
