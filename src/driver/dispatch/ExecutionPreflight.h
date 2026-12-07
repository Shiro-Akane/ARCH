/**
 * @file ExecutionPreflight.h
 * @brief Shared execution-policy resolution before mesh or backend construction.
 */
#pragma once

#include "driver/dispatch/capability/BackendCapabilities.h"

class ProblemGenerator;
struct SimConfig;
struct SpeciesManager;

namespace arch::boundary { struct ResolvedUserBoundaries; }

namespace arch::dispatch {
// Evolution callbacks carry the compiled Setup identity into restart provenance.
boundary::ResolvedUserBoundaries ResolveEvolutionBoundaries(
    const ProblemGenerator& problem, const SimConfig& config);

struct ExecutionPreflight {
    ResolvedExecutionPlan plan;
    ExecutionRequirements requirements;
    BackendResolution backend;
};

// SetupChecked and the scoped case boundary selection belong to the caller.
// mpi_ranks is the intended launch size (query) or communicator size (Run).
// Only NSE auto selection modifies effective; no runtime resources are owned.
ExecutionPreflight ResolveExecutionPreflight(
    SimConfig& effective, const SpeciesManager& specs, StartupOrder& startup_order,
    int mpi_ranks = 1);
} // namespace arch::dispatch
