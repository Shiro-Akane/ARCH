/**
 * @file BurnOneZone.cpp
 * @brief Initialize a uniform one-zone state for the production burn driver.
 *
 * Setup resolves network composition and pressure through the common EOS.
 * Init supplies constant density, temperature and composition; ODE integration
 * and thermodynamic energy handoff remain in the shared burn implementation.
 */

#include <iostream>
#include <stdexcept>
#include <vector>

#include <UserInterface.h>
#include <GlobalDefs.h>
#include "Configuration.h"

class BurnOneZoneProblem
{
    double density_ = 1.0e7;
    double temperature_ = 3.0e9;
    double pressure_ = 0.0;
    std::vector<double> mass_fractions_;

public:
    static arch::preview::CasePreviewDeclaration DescribePreview()
    {
        return {{arch::preview::line, false, true}};
    }

    static arch::config::CaseConfiguration DescribeConfiguration(
        const arch::config::StandardInputResolution& inputs)
    {
        return arch::cases::BurnOneZoneConfiguration(inputs);
    }

    void Setup(SimConfig& config, SpeciesManager& species)
    {
        if (config.grid.dim != 1 || config.grid.geometry != "cartesian") {
            throw std::invalid_argument("BurnOneZone requires one-dimensional Cartesian geometry.");
        }
        if (!config.physics.burn.use_burn) {
            throw std::invalid_argument("BurnOneZone requires use_burn=true.");
        }

        density_ = config.Get<double>("rho0", 1.0e7);
        temperature_ = config.Get<double>("temperature0", 3.0e9);
        ProblemHelper::SetupNetworkAndFractions(config, species, mass_fractions_);
        pressure_ = ProblemHelper::GetPressureFromRhoT(
            config, species, density_, temperature_, mass_fractions_.data());

        std::cout << "[Problem] Burn one-zone state: rho=" << density_
                  << ", T=" << temperature_ << ", p=" << pressure_
                  << ", network=" << config.physics.burn.network_name << std::endl;
    }

    void Init(const PointCoords&, PrimitiveData& state) const
    {
        state.rho = density_;
        state.p = pressure_;
        state.SetTemperature(temperature_);
        state.u = 0.0;
        state.v = 0.0;
        state.w = 0.0;
        state.mass_fractions = mass_fractions_;
    }
};

REGISTER_PROBLEM_CLASS("BurnOneZone", BurnOneZoneProblem);
