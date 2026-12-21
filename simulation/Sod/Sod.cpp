/**
 * @file Sod.cpp
 * @brief Initialize the one-dimensional Cartesian Sod shock tube.
 *
 * Setup validates left/right primitive states and an interior discontinuity.
 * Init chooses the state at each cell location; the common problem adapter
 * performs EOS conversion and the selected hydro driver evolves the Riemann data.
 */

#include <iostream>
#include <stdexcept>

#include <UserInterface.h>
#include <GlobalDefs.h>

class SodProblem
{
    double interface_x_ = 0.5;
    double rho_left_ = 1.0;
    double pressure_left_ = 1.0;
    double velocity_left_ = 0.0;
    double rho_right_ = 0.125;
    double pressure_right_ = 0.1;
    double velocity_right_ = 0.0;
    int gas_id_ = -1;

public:
    static arch::preview::CasePreviewDeclaration DescribePreview()
    {
        arch::preview::CasePreviewDeclaration preview;
        preview.domain = {arch::preview::line};
        preview.display_order = 0;
        preview.legacy_sampling = true;
        preview.legacy_flat_capability = true;
        preview.traced_parameters = {"x_pos"};
        preview.graphical_bindings = {{"Sod.x_pos", "axis-position"}};
        return preview;
    }

    static arch::config::CaseConfiguration DescribeConfiguration(
        const arch::config::StandardInputResolution&)
    {
        arch::config::CaseConfiguration result;
        result.complete = true;
        // Sod registers its own material and does not consume network floors.
        result.consumers.needs_network = false;
        result.consumers.needs_temperature_floor = false;
        result.consumers.needs_composition_floor = false;
        result.parameters = {
            {"x_pos", "float", "cm"}, {"rho_left", "float", "g/cm^3"},
            {"p_left", "float", "erg/cm^3"}, {"u_left", "float", "cm/s"},
            {"rho_right", "float", "g/cm^3"}, {"p_right", "float", "erg/cm^3"},
            {"u_right", "float", "cm/s"}};
        return result;
    }

    std::vector<arch::preview::AxisPosition> PreviewPositions(const SimConfig &config) const
    {
        return {{"Sod.x_pos", "x_pos", "x1", interface_x_,
                 config.grid.x1_min, config.grid.x1_max, false, false}};
    }

    void Setup(SimConfig &config, SpeciesManager &specs)
    {
        if (config.grid.geometry != "cartesian" || config.grid.dim != 1) {
            throw std::invalid_argument(
                "Sod benchmark requires a one-dimensional Cartesian grid "
                "(nblockx2 = nblockx3 = 0).");
        }

        interface_x_ = config.Get<double>("x_pos", 0.5);
        rho_left_ = config.Get<double>("rho_left", 1.0);
        pressure_left_ = config.Get<double>("p_left", 1.0);
        velocity_left_ = config.Get<double>("u_left", 0.0);
        rho_right_ = config.Get<double>("rho_right", 0.125);
        pressure_right_ = config.Get<double>("p_right", 0.1);
        velocity_right_ = config.Get<double>("u_right", 0.0);

        if (PreviewPositions(config).front().outside(interface_x_) ||
            rho_left_ <= 0.0 || rho_right_ <= 0.0 ||
            pressure_left_ <= 0.0 || pressure_right_ <= 0.0) {
            throw std::invalid_argument(
                "Sod requires an interior interface and positive densities/pressures.");
        }

        gas_id_ = specs.add_species(
            "SodGas", config.MaterialConstant(1.0, "SodGas.A"), config.MaterialConstant(1.0, "SodGas.Z"), config.MaterialInput("gamma"), config.MaterialConstant(1.0, "SodGas.Cv"));

        std::cout << "[Problem] Sod shock tube: x0=" << interface_x_
                  << ", left=(" << rho_left_ << ", " << pressure_left_
                  << "), right=(" << rho_right_ << ", "
                  << pressure_right_ << ")\n";
    }

    void Init(const PointCoords &point, PrimitiveData &out) const
    {
        const bool left = point.x < interface_x_;
        out.rho = left ? rho_left_ : rho_right_;
        out.p = left ? pressure_left_ : pressure_right_;
        out.u = left ? velocity_left_ : velocity_right_;
        out.v = 0.0;
        out.w = 0.0;
        out.SetMassFraction(gas_id_, 1.0);
    }
};

REGISTER_PROBLEM_CLASS("Sod", SodProblem);
