"""Build a temporary include tree to observe a Newtonian CPU validation run.

Pass an empty, previously nonexistent directory outside the checkout. Configure
a separate NEWTONIAN CPU tree with the printed GCC/Clang flag. Use OMP=1 and
compare every final dataset with the regular build. Never time this executable.
The overlay must be regenerated for each source revision. It adds no production
CMake switch, reporting branch, solver instance or device transfer.
"""
import hashlib
import json
from pathlib import Path
import sys

SRC = Path(__file__).resolve().parents[2] / "src"
OBSERVERS = {
    "numerics/burnsolver/ode/ode_be-nr.h": (
        "if (report.success() && energy_change) *energy_change = report.energy_change;",
        "if (report.success()) observed_sr_switch::accepted += "
        "report.attempted_substeps-report.rejected_substeps;"),
    "driver/stages/DriverStages.h": (
        "const auto record_completed_diffusion = [&] {",
        "observed_sr_switch::rkl += stages;"),
    "numerics/diffusion/DiffFluxMath.h": (
        "flux.rho = 0.0;\n        const double velocity_face_x =",
        "if (config.use_thermal_diffusion) observed_sr_switch::face("
        "coefficients.alpha_therm*face_density*heat_capacity,thermal_flux);"),
}
HEADER = r"""#pragma once
#ifdef __CUDACC__
#error "This acceptance observer is for an isolated Newtonian CPU build only."
#endif
#include <atomic>
#include <cstdio>
#include <cmath>
#include <limits>
namespace observed_sr_switch {
inline std::atomic<unsigned long long> accepted{}, rkl{}, samples{};
inline std::atomic<double> conductivity{}, flux{}, minimum{std::numeric_limits<double>::infinity()};
inline void peak(std::atomic<double>& maximum,double x) {
    double old=maximum.load();
    while (old<x && !maximum.compare_exchange_weak(old,x)) {}
}
inline void face(double kappa,double value) {
    ++samples;
    double old=minimum.load();
    while (kappa<old && !minimum.compare_exchange_weak(old,kappa)) {}
    peak(conductivity,kappa);
    peak(flux,std::abs(value));
}
struct Report {
    ~Report() {
        std::fprintf(stderr,"[Newtonian observation] accepted=%llu rkl=%llu faces=%llu kappa=%.17g flux=%.17g minimum=%.17g\n",
            accepted.load(),rkl.load(),samples.load(),conductivity.load(),flux.load(),samples.load()?minimum.load():0.);
    }
};
inline Report report;
}
"""


def overlay(path):
    if path.is_relative_to(SRC.parent):
        raise ValueError("Keep the acceptance overlay outside the source tree.")
    path.mkdir(parents=True, exist_ok=False)
    (path / "switch_observer.h").write_text(HEADER)
    manifest = {}
    for relative, (anchor, insert) in OBSERVERS.items():
        content = (SRC / relative).read_text()
        if content.count(anchor) != 1:
            raise ValueError(f"Recheck the observation point in {relative}.")
        manifest[relative] = hashlib.sha256(content.encode()).hexdigest()
        replacement = (insert+"\n        "+anchor if relative.endswith("DiffFluxMath.h")
                       else anchor+"\n        "+insert)
        output = path / relative
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text('#include "switch_observer.h"\n'+content.replace(anchor, replacement))
    (path / "observed_sources.json").write_text(json.dumps(manifest, indent=2)+"\n")
    print(f'-DARCH_HYDRO_MODELS=NEWTONIAN -DARCH_ENABLE_CUDA=OFF -DCMAKE_CXX_FLAGS="-iquote{path}"')


if __name__ == "__main__":
    overlay(Path(sys.argv[1]).resolve())
