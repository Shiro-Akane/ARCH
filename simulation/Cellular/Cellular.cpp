/**
 * @file Cellular.cpp
 * @brief Initialize a cellular-detonation state with an optional transverse perturbation.
 *
 * Setup resolves the selected network and uses the common EOS to obtain
 * ambient and compressed-state pressures. Init selects the shock direction
 * and perturbs the compressed region; hydro and burn evolution use the common
 * driver and the configured backend.
 */

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

#include <UserInterface.h>
#include <GlobalDefs.h>

class CellularDetonation
{
    // Global State for the Problem (Populated once in Setup, used in Init)
    double rho_amb, p_amb, T_amb;
    double rho_vn, p_vn, T_vn, u_vn;

    // Geometry & Perturbation
    double distance;
    double noise_amp;
    int shock_dir;

    // Species & Pre-calculated Mass Fractions
    std::vector<double> default_X;

public:
    static arch::preview::CasePreviewDeclaration DescribePreview()
    {
        arch::preview::CasePreviewDeclaration preview;
        preview.domain = {arch::preview::plane};
        preview.display_order = 1;
        preview.legacy_sampling = true;
        preview.supported_shock_directions = {0, 1};
        preview.validate_support = [](const SimConfig &config) {
            const int direction = config.Get<int>("shock_dir", 0);
            if (direction != 0 && direction != 1)
                throw std::invalid_argument("CellularDet 2D supports shock_dir=0 or 1 only");
        };
        return preview;
    }

    static arch::config::CaseConfiguration DescribeConfiguration(
        const arch::config::StandardInputResolution& inputs)
    {
        arch::config::CaseConfiguration result;
        result.complete = true;
        result.consumers.needs_network = true;
        result.consumers.needs_temperature_floor = false;
        result.composition = arch::config::DescribeNetworkComposition(inputs);
        if (result.composition->complete)
            result.consumers.needs_composition_floor = !result.composition->keys.empty();
        result.parameters = {
            {"rhoAmbient", "float", "g/cm^3"},
            {"tempAmbient", "float", "K"},
            {"rhoPerturb", "float", "g/cm^3"},
            {"tempPerturb", "float", "K"},
            {"velxPerturb", "float", "cm/s"},
            {"radiusPerturb", "float", "cm"},
            {"noiseAmplitude", "float", "1"},
            {"shock_dir", "int", "1"}};
        return result;
    }

    void Setup(SimConfig &config, SpeciesManager &specs)
    {
        // This planar benchmark uses Cartesian positions and velocity directions.
        // A curved chart is a different physical model, not a coordinate relabel.
        if (config.grid.geometry!="cartesian")
            throw std::invalid_argument("CellularDet requires Cartesian geometry");
        // [1. Read Thermodynamics & Kinematics (Temperature-based)]
        rho_amb = config.Get<double>("rhoAmbient", 1.0e7);
        T_amb = config.Get<double>("tempAmbient", 2.0e8);

        rho_vn = config.Get<double>("rhoPerturb", 4.0e7);
        T_vn = config.Get<double>("tempPerturb", 3.0e9);
        u_vn = config.Get<double>("velxPerturb", 1.0e9);

        // [2. Read Geometry Configuration]
        distance = config.Get<double>("radiusPerturb", 0.5);
        noise_amp = config.Get<double>("noiseAmplitude", 0.0);
        shock_dir = config.Get<int>("shock_dir", 0);
        if (shock_dir < 0 || shock_dir >= config.grid.dim)
            throw std::invalid_argument("CellularDet shock_dir must select an active grid axis");

        // [3. Setup Species & Mass Fractions]
        ProblemHelper::SetupNetworkAndFractions(config, specs, default_X);

        // [4. Thermodynamically Consistent Pressure Calculation]
        p_amb = ProblemHelper::GetPressureFromRhoT(config, specs, rho_amb, T_amb, default_X.data());
        p_vn = ProblemHelper::GetPressureFromRhoT(config, specs, rho_vn, T_vn, default_X.data());

        // [5. Console Output]
        std::cout << "[Problem] Cellular Detonation Setup Complete.\n"
                  << "          Shock Dir  : " << shock_dir << " (0=X, 1=Y, 2=Z)\n"
                  << "          Spike Dist : " << distance << "\n"
                  << "          Amb Press  : " << p_amb << " erg/cm^3\n"
                  << "          VN Press   : " << p_vn << " erg/cm^3\n";
    }

    void Init(const PointCoords &p, PrimitiveData &out) const
    {
        // [1. Coordinate & Perturbation Calculation]
        double r = p.x;
        if (shock_dir == 1)
            r = p.y;
        if (shock_dir == 2)
            r = p.z;

        double noise = 0.0;
        if (noise_amp > 0.0)
        {
            // Use a macroscopic transverse perturbation to avoid numerical dissipation.
            // Assumes a domain transverse length of ~25.6 to fit 4 wavelengths.
            double k_trans = 2.0 * arch::constants::math::pi / (25.6 / 4.0);

            if (shock_dir == 0) {
                noise = noise_amp * std::sin(k_trans * p.y) * std::cos(k_trans * p.z);
            } else if (shock_dir == 1) {
                noise = noise_amp * std::sin(k_trans * p.x) * std::cos(k_trans * p.z);
            } else {
                noise = noise_amp * std::sin(k_trans * p.x) * std::cos(k_trans * p.y);
            }
        }

        // [2. Assign Hydrodynamic State]
        if (r < distance)
        {
            out.rho = rho_vn * (1.0 + noise);
            out.p = p_vn * (1.0 + noise * 1.5);
            out.u = (shock_dir == 0) ? u_vn : 0.0;
            out.v = (shock_dir == 1) ? u_vn : 0.0;
            out.w = (shock_dir == 2) ? u_vn : 0.0;
        }
        else
        {
            out.rho = rho_amb;
            out.p = p_amb;
            out.u = 0.0;
            out.v = 0.0;
            out.w = 0.0;
        }

        // [3. Apply Pre-calculated Mass Fractions]
        out.mass_fractions = default_X;
    }
};

// Registration Macro
REGISTER_PROBLEM_CLASS("CellularDet", CellularDetonation);
