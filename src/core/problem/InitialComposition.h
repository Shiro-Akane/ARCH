/** Validate the case-owned vector before any model converts or caches an Init sample. */
#pragma once

#include <cstddef>
#include <stdexcept>

#include "data/UserTypes.h"

namespace ProblemHelper::detail {

inline void RequireInitialCompositionExtent(const PrimitiveData& data, int species)
{
    if (species < 0 || data.mass_fractions.size() != static_cast<std::size_t>(species))
        throw std::invalid_argument(
            "Init must supply one mass fraction per registered species. "
            "Do not resize the composition to a different length.");
}

} // namespace ProblemHelper::detail
