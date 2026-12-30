/** SRHD execution entry. Equation selection happens once, before allocation. */
#pragma once

#include <functional>

class ProblemGenerator;
namespace arch::config { class RuntimeConfiguration; }
namespace arch::dispatch { struct ExecutionPreflight; class StartupOrder; }
namespace arch::srhd {
void evolve(ProblemGenerator& problem, const config::RuntimeConfiguration& runtime,
            const dispatch::ExecutionPreflight& preflight, dispatch::StartupOrder& order,
            const std::function<void()>& open_output);
}
