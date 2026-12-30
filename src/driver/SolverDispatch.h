/**
 * @file SolverDispatch.h
 * @brief Lightweight runtime solver-dispatch interface.
 *
 * Startup orchestration lives in SolverDispatch.cpp. Integrator-specific
 * Dispatch translation units instantiate the shared typed dispatch body, so
 * callers of this declaration do not instantiate the full strategy matrix.
 */

#pragma once

#include <functional>

class ProblemGenerator;
namespace arch::config { class PreparedConfiguration; }

// Call the application's output setup synchronously, once policy and backend
// checks have succeeded and before any mesh is constructed.
void DispatchSolver(ProblemGenerator &problem,
                    const arch::config::PreparedConfiguration &prepared,
                    const std::function<void()>& open_output);
