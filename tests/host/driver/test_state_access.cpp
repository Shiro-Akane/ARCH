/** Contract tests for short-lived Newtonian slot access. */
#include "amr/storage/Block.h"
#include "numerics/state/NewtonianThermodynamics.h"

#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace {
using namespace arch::state;
using arch::dispatch::HydroModelId;

// Same number of components, deliberately different physical quantities.
struct OtherConserved { double d, sx, sy, sz, tau; };

template<class V, class U>
concept CanStore = requires(V view, const U& value) { view.store(0, value); };
template<class V>
concept CanChangeComposition = requires(V view) { view.set_fraction(0, 0, 0.5); };
template<class V>
concept CanChangeDiagnostic = requires(V view) { view.set_enuc(0, 1.0); };
template<class S>
concept CanRead = requires(NewtonianState model, S&& slot) {
    model.read(std::forward<S>(slot), 1, 0);
};
template<class S>
concept CanWrite = requires(NewtonianState model, S&& slot) {
    model.write(std::forward<S>(slot), 1, 0);
};
template<class U>
concept CanRecover = requires(const U& value) { recover(value); };

static_assert(!std::is_default_constructible_v<NewtonianState>);
static_assert(!std::is_constructible_v<NewtonianRead, const FluidState&>);
static_assert(!std::is_constructible_v<NewtonianWrite, FluidState&>);
static_assert(sizeof(NewtonianRead) == sizeof(void*) && sizeof(NewtonianWrite) == sizeof(void*));
static_assert(sizeof(FluidVector) == 5 * sizeof(double));
static_assert(CanRead<const FluidState&> && !CanRead<FluidState>);
static_assert(CanWrite<FluidState&> && !CanWrite<const FluidState&> && !CanWrite<FluidState>);
static_assert(!CanStore<NewtonianRead, FluidVector> && !CanChangeComposition<NewtonianRead>);
static_assert(!CanChangeDiagnostic<NewtonianRead> && CanChangeDiagnostic<NewtonianWrite>);
static_assert(CanStore<NewtonianWrite, FluidVector> && CanRecover<FluidVector>);
static_assert(!CanStore<NewtonianWrite, OtherConserved> && !CanRecover<OtherConserved>);

void require(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

template<class F>
void reject(F operation)
{
    try { operation(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("Invalid model or layout admitted a Newtonian view.");
}

void test_binding()
{
    using enum HydroModelId;
    for (auto other : {Srhd, Unknown, static_cast<HydroModelId>(77)}) {
        reject([&] { (void)NewtonianState::bind(other); });
        reject([&] { (void)NewtonianState::bind(Newtonian, other); });
        reject([&] { (void)NewtonianState::bind(other, Newtonian); });
        reject([&] { (void)NewtonianState::bind(other, other); });
    }
    const auto model = NewtonianState::bind(Newtonian, Newtonian);
    FluidState slot;
    reject([&] { (void)model.read(slot, 0, 0); });
    slot.Preallocate(7);
    const auto empty = model.write(slot, 7, 0);
    empty.set_composition(2, {});
    empty.read().composition(2, {});
    slot.InitSpecies(2);
    const auto output = model.write(slot, 7, 2);
    std::array<double, 2> pair{0.75, 0.25};
    output.set_composition(3, pair);
    std::array<double, 1> short_buffer{0.5};
    std::array<double, 3> long_buffer{};
    reject([&] { output.read().composition(3, short_buffer); });
    reject([&] { output.set_composition(3, short_buffer); });
    reject([&] { output.read().composition(3, long_buffer); });
    reject([&] { output.set_composition(3, long_buffer); });
    require(slot.X(0, 3) == pair[0] && slot.X(1, 3) == pair[1] && short_buffer[0] == 0.5,
            "Rejected composition copy changed the destination.");
    reject([&] { (void)model.read(slot, 7, 1); });
    reject([&] { (void)model.write(slot, 6, 2); });
    reject([&] { (void)model.read(slot, 7, -1); });
    for (auto* plane : {&slot.rho, &slot.mom_u, &slot.mom_v, &slot.mom_w,
                        &slot.eng, &slot.enuc_rate, &slot.mass_fractions}) {
        plane->pop_back();
        reject([&] { (void)model.read(slot, 7, 2); });
        reject([&] { (void)model.write(slot, 7, 2); });
        plane->push_back(0.);
    }
    slot.block_total_size_ = 6;
    reject([&] { (void)model.write(slot, 7, 2); });
}

void test_rotation()
{
    const auto model = NewtonianState::bind(HydroModelId::Newtonian);
    amr::Block block;
    const std::array slots{&block.fluid_state, &block.state_next, &block.state_scratch};
    constexpr int cells = 11, index = 7;
    for (int i = 0; i < 3; ++i) {
        auto& slot = *slots[i];
        slot.InitSpecies(2);
        slot.Preallocate(cells);
        const auto output = model.write(slot, cells, 2);
        output.store(index, {2. + i, -0., -3., 4., 9.});
        output.set_fraction(0, index, 0.125 * i);
        output.set_fraction(1, index, 1. - 0.125 * i);
        output.set_enuc(index, -2. - i);
        require(slot.mass_fractions[index + cells] == 1. - 0.125 * i,
                "Mass fractions lost the full ghosted stride.");
        require(slot.enuc_rate[index - 1] == 0. && slot.rho[index + 1] == 0.,
                "Writing one cell changed a neighbor.");
    }
    auto check = [&](int expected) {
        const auto input = model.read(block.fluid_state, cells, 2);
        const auto u = input.load(index);
        require(u.rho == 2. + expected && u.mom_v == -3. && u.mom_w == 4. && u.eng == 9.
                && std::bit_cast<std::uint64_t>(u.mom_u) == std::bit_cast<std::uint64_t>(-0.),
                "Conserved fields changed during a slot round trip.");
        require(std::bit_cast<std::uint64_t>(input.native_u(index)) == std::bit_cast<std::uint64_t>(-0.)
                && input.native_v(index) == -3. / (2. + expected)
                && input.native_w(index) == 4. / (2. + expected),
                "Native velocity must use the stored component and density.");
        std::array<double, 2> x{};
        input.composition(index, x);
        require(x[0] == 0.125 * expected && x[1] == 1. - x[0] && input.enuc(index) == -2. - expected,
                "A rotated slot returned stale composition or ENUC.");
    };
    const auto* original = block.fluid_state.rho.data();
    check(0);
    std::swap(block.fluid_state, block.state_next);
    check(1);
    std::swap(block.fluid_state, block.state_scratch);
    check(2);
    std::swap(block.fluid_state, block.state_next);
    check(0);
    require(block.fluid_state.rho.data() == original, "Slot rotation replaced the original storage.");
}
} // namespace

int main()
{
    test_binding();
    test_rotation();
    std::cout << "Newtonian slot access passed.\n";
}
