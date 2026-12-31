/** Accepted and trial SRHD diagnostics. All maxima refer to magnitudes. */
#pragma once
#include <limits>

namespace arch::srhd {

struct Statistics {
    long long faces{}, interfaces{}, limited{}, constant{}, regrids{}, refined{}, coarsened{};
    long long reaction_calls{}, skipped{}, substeps{}, rejected_substeps{}, iterations{};
    double dt_burn{1.e99}, peak_release{}, max_residual{};
    long long heat_stages{}, heat_points{}, heat_interfaces{};
    double min_conductivity{std::numeric_limits<double>::infinity()}, conductivity{};
    double max_face_flux{}, max_heat_flux{}, max_heat_speed{}, max_relaxation_cfl{};
};

} // namespace arch::srhd
