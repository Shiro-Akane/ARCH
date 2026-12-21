/**
 * @file ProblemGenerator.cpp
 * @brief Checked problem preparation and inspection boundaries.
 */

#include "interface/ProblemGenerator.h"

#include "core/config/ConfigValidation.h"

arch::config::PreparedConfiguration ProblemGenerator::SetupChecked(
    SimConfig& config, SpeciesManager& species)
{
    arch::config::ValidateControls(config, species.count());
    config.RequireLoadedValues();
    if (!registered_case_id_.empty()
        && config.LoadedCaseId() != registered_case_id_) {
        throw ConfigValueError(
            "case", "CASE_IDENTITY_MISMATCH",
            "Loaded configuration belongs to another registered model.");
    }
    const auto before = config;
    Setup(config, species);
    arch::config::ValidateControls(config, species.count());
    config.RequireSamePreparation(before);
    species.ValidateRegistrationSources();
    return arch::config::PreparedConfiguration(config, species, *this);
}

void ProblemGenerator::InspectSetup(
    SimConfig& config, SpeciesManager& species,
    const std::shared_ptr<arch::preview::ParameterReadTrace>& reads)
{
    const auto previous = config.parameter_reads;
    config.parameter_reads = reads;
    try {
        (void)SetupChecked(config, species);
    } catch (...) {
        config.parameter_reads = previous;
        throw;
    }
    config.parameter_reads = previous;
}
