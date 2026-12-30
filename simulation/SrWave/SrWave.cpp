/** One-dimensional CGS shock tube or periodic entropy wave, with transverse motion. */
#include <cmath>
#include <numbers>
#include <stdexcept>

#include <UserInterface.h>
#include <GlobalDefs.h>

class SrWaveProblem {
    struct Side { double density, pressure, vx, vy, vz; };
    Side left_{}, right_{};
    double x0_{}, lo_{}, length_{}, amplitude_{};

public:
    static arch::preview::CasePreviewDeclaration DescribePreview()
    {
        return {{arch::preview::line}};
    }

    static arch::config::CaseConfiguration DescribeConfiguration(
        const arch::config::StandardInputResolution&)
    {
        arch::config::CaseConfiguration result;
        result.complete = true;
        result.consumers.needs_network = false;
        result.consumers.needs_temperature_floor = false;
        result.consumers.needs_composition_floor = false;
        result.parameters = {
            {"x_pos","float","cm"}, {"amplitude","float","1"},
            {"rho_left","float","g/cm^3"}, {"p_left","float","erg/cm^3"},
            {"u_left","float","cm/s"}, {"v_left","float","cm/s"}, {"w_left","float","cm/s"},
            {"rho_right","float","g/cm^3"}, {"p_right","float","erg/cm^3"},
            {"u_right","float","cm/s"}, {"v_right","float","cm/s"}, {"w_right","float","cm/s"}};
        return result;
    }

    void Setup(SimConfig& config, SpeciesManager&)
    {
        if (config.grid.dim != 1 || config.grid.geometry != "cartesian")
            throw std::invalid_argument("SrWave requires one-dimensional Cartesian geometry.");
        lo_ = config.grid.x1_min;
        length_ = config.grid.x1_max - lo_;
        amplitude_ = config.Get<double>("amplitude", 0.0);
        x0_ = config.Get<double>("x_pos", 0.0);
        if (!(std::abs(amplitude_) < 1 && x0_ >= lo_ && x0_ <= config.grid.x1_max))
            throw std::invalid_argument("Require |amplitude| < 1 and x_pos inside the domain.");
        auto load = [&](const std::string& side) {
            return Side{config.Get<double>("rho_"+side, 0.0), config.Get<double>("p_"+side, 0.0),
                        config.Get<double>("u_"+side, 0.0), config.Get<double>("v_"+side, 0.0),
                        config.Get<double>("w_"+side, 0.0)};
        };
        left_ = load("left");
        right_ = load("right");
    }

    void Init(const PointCoords& point, PrimitiveData& out) const
    {
        const auto& side = point.x < x0_ ? left_ : right_;
        out.rho = side.density * (1 + amplitude_*std::sin(
            2*std::numbers::pi*(point.x-lo_)/length_));
        out.p = side.pressure;
        out.u = side.vx;
        out.v = side.vy;
        out.w = side.vz;
    }
};

REGISTER_PROBLEM_CLASS("SrWave", SrWaveProblem);
