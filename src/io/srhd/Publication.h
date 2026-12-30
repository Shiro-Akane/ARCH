/**
 * @file Publication.h
 * @brief SRHD interior snapshots detached from pool and slot lifetimes.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "data/GlobalDefs.h"
#include "data/ProvenanceTypes.h"
#include "numerics/srhd/Composition.h"

namespace amr { struct AMRControl; }

namespace io::sr {

struct Frame {
    std::vector<int> level;
    std::vector<std::uint32_t> logical;
    std::vector<arch::srhd::SrConserved> cells;
    std::vector<double> enuc;
    std::vector<double> heat;          // Q in erg/cm^3
    std::vector<double> conductivity;  // derived for output only
    std::vector<arch::srhd::Fractions> composition;
    std::vector<arch::srhd::SrPrimitive> primitives; // derived, never serialized for restart
};

struct Resume {
    Frame frame;
    RunState run;
};

void plot(const SimConfig& cfg, const amr::AMRControl& mesh, const Frame& frame,
          const RunState& run, const PlotSourceIdentity& identity);
void checkpoint(const SimConfig& cfg, const Frame& frame,
                const RunState& run, const PlotSourceIdentity& identity);
Resume read(const SimConfig& cfg, const PlotSourceIdentity& identity);

} // namespace io::sr
