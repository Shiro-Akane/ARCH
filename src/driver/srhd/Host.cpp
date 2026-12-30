/** Initialize the same user-supplied primitive data used by the sampling API. */
#include "driver/srhd/Host.h"

#include <sstream>
#include <stdexcept>
#include "amr/AMRControl.h"
#include "core/config/ConfigValidation.h"
#include "interface/ProblemGenerator.h"

namespace arch::srhd {

Material::Material(const SimConfig& config, const SpeciesManager& species)
    : minimum_density(config.numerics.sml_rho), minimum_energy(config.numerics.min_eint),
      maximum_energy(config.numerics.max_eint)
{
    if (species.count() != 0 || config.physics.eos_type != "ideal")
        throw std::invalid_argument("This SRHD material requires eos_type=ideal with no species.");
    const IdealGas ideal(config.physics.gamma, species);
    gas = {ideal.get_gamma(nullptr), ideal.get_mixture_Cv(nullptr)};
    if (!gas.valid()) throw std::invalid_argument("SRHD ideal gas requires 1 < gamma <= 2 and positive Cv.");
}

SrPrimitive Material::initial(const PrimitiveData& data, double x) const
{
    if (!data.mass_fractions.empty())
        throw std::invalid_argument("The SRHD initial composition must match the registered species.");
    const double p = data.has_temperature
        ? (gas.gamma-1)*data.rho*gas.cv*data.temperature : data.p;
    const auto result = gas.primitive(data.rho, data.u, data.v, data.w, p);
    if (!result) {
        std::ostringstream message;
        message.precision(17);
        message << "Invalid SRHD initial state at x=" << x << " cm. Require positive finite density "
                << "and pressure and |v| < " << c << " cm/s. Received v=("
                << data.u << ", " << data.v << ", " << data.w << ") cm/s.";
        throw std::invalid_argument(message.str());
    }
    (void)recover(conserved(result.point));
    return result.point;
}

Recovery Material::try_recover(SrConserved u) const
{
    auto result = gas.recover(u);
    if (result && !within_limits(result.point))
        result.failure = Failure::limits;
    return result;
}

SrPrimitive Material::recover(SrConserved u) const
{
    const auto result = try_recover(u);
    if (result.failure == Failure::limits)
        throw std::domain_error("SRHD state violates sml_rho, min_eint or max_eint. "
                                "Check the initial data and configured CGS limits. No floors were applied.");
    if (!result) {
        std::ostringstream message;
        message.precision(17);
        message << "SRHD primitive recovery failed ("
                << failure_reason(result.failure) << ") after " << result.iterations
                << " iterations. Residual=" << result.residual << " D=" << u.D
                << " S=(" << u.sx << ", " << u.sy << ", " << u.sz << ") tau=" << u.tau
                << ". Check the CGS state and step size. No density or energy repair was applied.";
        throw std::domain_error(message.str());
    }
    return result.point;
}

void populate(amr::AMRControl& control, const SimConfig& config, const SpeciesManager& species,
              ProblemInitializationContext context,
              const std::function<void(const PointCoords&, PrimitiveData&)>& init)
{
    const auto model = SrState::bind(config.physics.hydro_model, context.hydro_model, species.count());
    config::ValidateControls(config, species.count());
    const Material material(config, species);
    for (const int id : control.tree->GetActiveBlocks()) {
        auto& block = control.pool->GetBlock(id);
        const auto& grid = block.grid;
        if (grid.dim != 1 || grid.geometry != "cartesian")
            throw std::invalid_argument("SRHD requires a 1D Cartesian grid.");
        const auto slot = model.write(block.fluid_state, grid.GetTotalSize());
        for (int i = grid.Is(); i < grid.Ie(); ++i) {
            const auto point = grid.GetPhysicalCoords(i);
            PrimitiveData data{};
            data.mass_fractions.resize(species.count());
            init(point, data);
            const int cell = grid.GetIndex(i);
            slot.store(cell, conserved(material.initial(data, point.x)));
            slot.set_enuc(cell, 0);
        }
    }
}

} // namespace arch::srhd
