#include "fixtures/core/ArrayFillCases.h"
#include "math/ClassificationCases.h"
#include <bit>
#include <iostream>
#include <limits>

#include <string_view>

namespace {
template<class T> bool check_classification()
{
    const auto& bits = arch::test::ClassificationCases<T>::bits;
    for (std::size_t i = 0; i < bits.size(); ++i) {
        const auto value = std::bit_cast<T>(bits[i]);
        if (arch::test::classify(value) != arch::test::classification_expected[i]) {
            std::cerr << "host classification mismatch size=" << sizeof(T)
                      << " case=" << i << '\n';
            return false;
        }
    }
    return true;
}

template<class T> bool check_fill()
{
    const auto& bits = arch::test::ClassificationCases<T>::bits;
    for (std::size_t index = 0; index < bits.size(); ++index) {
        if (!arch::test::fill_pattern<T>(bits[index])) {
            std::cerr << "array fill mismatch size=" << sizeof(T)
                      << " pattern=" << index << '\n';
            return false;
        }
    }
    return true;
}

int run_classification()
{
    if (!check_classification<float>() || !check_classification<double>()) return 1;
    // Preserve the host's native long-double classification as well.
    for (const auto value : {0.0L, -0.0L, std::numeric_limits<long double>::max(),
             std::numeric_limits<long double>::infinity(),
             std::numeric_limits<long double>::quiet_NaN()}) {
        const auto expected = (std::isfinite(value) ? 1u : 0u)
            | (std::isnan(value) ? 2u : 0u) | (std::signbit(value) ? 4u : 0u);
        if (arch::test::classify(value) != expected) return 1;
    }
    std::cout << "MATH_CLASSIFICATION_PASS float=16 double=16 host-long-double\n";
    return 0;
}

int run_fill()
{
    if (!check_fill<float>() || !check_fill<double>()
        || !arch::test::fill_aliased_value()) return 1;
    std::cout << "FIXED_ARRAY_FILL_PASS float=16 double=16 elements=448 alias=1\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 2) {
        const std::string_view mode = argv[1];
        if (mode == "classification") return run_classification();
        if (mode == "fill") return run_fill();
    }
    std::cerr << "Expected classification or fill\n";
    return 2;
}
