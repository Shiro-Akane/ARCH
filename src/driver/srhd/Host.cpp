/** Initialize the same user-supplied primitive data used by the sampling API. */
#include "driver/srhd/Host.h"

#include <algorithm>
#include <sstream>
#include "physics/eos/HelmEos.h"
#include "numerics/srhd/Reaction.h"
#include "numerics/srhd/HeatMixture.h"
#include <stdexcept>
#include "amr/AMRControl.h"
#include "core/config/ConfigValidation.h"
#include "interface/ProblemGenerator.h"

namespace arch::srhd {

Material::Material(const SimConfig& config, const SpeciesManager& species, const HelmEosHostView* table)
    : transport(DiffFlux::make_diffusion_config_view(config)),
      relaxation(config.physics.diffusion.sr_heat_relaxation_time),
      helm(table), minimum_density(config.numerics.sml_rho), minimum_energy(config.numerics.min_eint),
      maximum_energy(config.numerics.max_eint)
{
    if (conducting() && (!(relaxation>0) || !std::isfinite(relaxation)
        || !transport.use_thermal_diffusion || transport.use_species_diffusion || transport.use_viscous_diffusion))
        throw std::invalid_argument("SRHD requires thermal transport alone with a positive sr_heat_relaxation_time in seconds.");
    if (helm) {
        if (species.count() != Fractions::count || helm->specs.count != Fractions::count
            || !config.physics.burn.use_burn || config.physics.burn.network_name != "aprox13")
            throw std::invalid_argument("SRHD Helmholtz matter requires use_burn=true and network_name=aprox13.");
        for (int k=0; k<Fractions::count; ++k)
            if (species.get_name(k) != NetAprox13::SPECIES_NAMES[k]
                || species.get_A(k)!=NetAprox13::aion(k) || species.get_Z(k)!=NetAprox13::zion(k))
                throw std::invalid_argument("SRHD requires the registered aprox13 species order, A and Z.");
        return;
    }
    if (species.count() != 0 || config.physics.eos_type != "ideal")
        throw std::invalid_argument("This SRHD material requires eos_type=ideal with no species.");
    const IdealGas ideal(config.physics.gamma, species);
    gas = {ideal.get_gamma(nullptr), ideal.get_mixture_Cv(nullptr)};
    if (!gas.valid()) throw std::invalid_argument("SRHD ideal gas requires 1 < gamma <= 2 and positive Cv.");
}

Fractions Material::composition(const PrimitiveData& data) const
{
    if (data.mass_fractions.size() != (helm ? Fractions::count : 0))
        throw std::invalid_argument("The SRHD initial composition must match the registered species.");
    Fractions x;
    if (helm) {
        std::copy(data.mass_fractions.begin(),data.mass_fractions.end(),x.x);
        if (!x.valid()) throw std::invalid_argument("SRHD requires normalized, nonnegative mass fractions.");
    }
    return x;
}

SrPrimitive Material::initial(const PrimitiveData& data, double x, const Fractions& fractions) const
{
    Recovery result;
    if (helm) {
        if (!data.has_temperature)
            throw std::invalid_argument("Supply the proper temperature for SRHD Helmholtz initial data.");
        result = Stellar<HelmEosHostView>{*helm}.primitive(
            data.rho,data.u,data.v,data.w,data.temperature,fractions);
    } else {
        const double p = data.has_temperature
            ? (gas.gamma-1)*data.rho*gas.cv*data.temperature : data.p;
        result = gas.primitive(data.rho, data.u, data.v, data.w, p);
    }
    if (!result) {
        std::ostringstream message;
        message.precision(17);
        message << "Invalid SRHD initial state at x=" << x << " cm (" << failure_reason(result.failure)
                << "). Check the EOS domain. Require positive finite density "
                << "and pressure and |v| < " << c << " cm/s. Received v=("
                << data.u << ", " << data.v << ", " << data.w << ") cm/s.";
        throw std::invalid_argument(message.str());
    }
    if (conducting() && (data.v!=0 || data.w!=0))
        throw std::invalid_argument("SRHD heat transport requires both transverse velocities to be zero.");
    (void)recover(conserved(result.point),fractions);
    return result.point;
}

Recovery Material::face(const SrPrimitive& v, const Fractions& x) const
{
    if (helm) return Stellar<HelmEosHostView>{*helm}.from_pressure(v,x);
    return gas.primitive(v.rho,v.vx,v.vy,v.vz,v.pressure);
}

ReactionResult Material::reaction(SrConserved u,const Fractions& x,double dt,
                                   const BurnConfigView& cfg,BurnWorkspace& workspace,double Q) const
{
    if (!helm) throw std::logic_error("SRHD reaction requires a Helmholtz table binding.");
    const Stellar<HelmEosHostView> eos{*helm};
    if (conducting()) return react(ReactingHeat<HelmEosHostView>{eos,transport,relaxation},
                                   u,x,dt,cfg,workspace,Q);
    return react(eos,u,x,dt,cfg,workspace);
}

HeatMaterial Material::coefficients(const SrPrimitive& v, const Fractions& x) const
{
    return helm ? stellar_heat(Stellar<HelmEosHostView>{*helm},v,x,transport)
                : ideal_heat(v,gas.cv,transport);
}

Recovery Material::try_recover(SrConserved u, const Fractions& x, double Q) const
{
    if (!conducting() && Q!=0) return {{},Failure::transport};
    auto result = helm ? Stellar<HelmEosHostView>{*helm}.recover(u,x,Q)
                       : conducting() ? recover_ideal_heat(gas,u,Q) : gas.recover(u);
    if (result && conducting()) {
        HeatPoint heat;
        if (!heat.prepare(result.point,Q,coefficients(result.point,x),relaxation))
            result.failure = Failure::transport;
    }
    if (result && !within_limits(result.point))
        result.failure = Failure::limits;
    return result;
}

SrPrimitive Material::recover(SrConserved u, const Fractions& x,double Q) const
{
    const auto result = try_recover(u,x,Q);
    if (result.failure == Failure::transport)
        throw std::domain_error("SRHD heat transport requires zero transverse velocity, positive conductivity "
            "and separated subluminal modes. Check sr_heat_relaxation_time (s), the material and Q.");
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
    const Material material(config, species, context.helm);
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
            const auto x = material.composition(data);
            slot.store(cell, conserved(material.initial(data, point.x,x)));
            if (material.helm) x.store(slot,cell);
            slot.set_enuc(cell, 0);
        }
    }
}

} // namespace arch::srhd
