/**
 * @file SparseWrap.cpp
 * @brief Private SuiteSparse KLU handle lifecycle and CSC factorization bridge.
 *
 * Isolates <klu.h> to a single compiled translation unit so configuration,
 * metadata, and dense-network headers never depend on SuiteSparse headers.
 */
#include "numerics/linalg/SparseWrap.h"

#include <memory>
#include <stdexcept>

#if ARCH_HAS_KLU
#include <klu.h>
#endif

namespace arch::linalg::detail {

struct KluFactorState
{
#if ARCH_HAS_KLU
    klu_common common{};
    klu_symbolic* symbolic = nullptr;
    klu_numeric* numeric = nullptr;
    bool common_initialized = false;

    void clear_factors() noexcept
    {
        if (numeric != nullptr) {
            klu_free_numeric(&numeric, &common);
            numeric = nullptr;
        }
        if (symbolic != nullptr) {
            klu_free_symbolic(&symbolic, &common);
            symbolic = nullptr;
        }
    }

    ~KluFactorState() { clear_factors(); }
#endif
};

void destroy_klu_state(KluFactorState* state) noexcept
{
    delete state;
}

void invalidate_klu_pattern(KluFactorState*& state) noexcept
{
#if ARCH_HAS_KLU
    if (state != nullptr) {
        state->clear_factors();
    }
#else
    (void)state;
#endif
}

bool is_klu_compiled() noexcept
{
#if ARCH_HAS_KLU
    return true;
#else
    return false;
#endif
}

[[noreturn]] void throw_klu_unavailable()
{
    throw std::runtime_error(
        "SparseKLU was selected, but ARCH was built without SuiteSparse KLU");
}

bool factorize_klu_csc(int n, const int* column_pointers,
                       const int* row_indices, const double* csc_values,
                       KluFactorState*& state)
{
#if ARCH_HAS_KLU
    if (state == nullptr) {
        state = std::make_unique<KluFactorState>().release();
    }
    if (!state->common_initialized) {
        if (klu_defaults(&state->common) == 0) return false;
        state->common_initialized = true;
    }
    if (state->symbolic == nullptr) {
        state->symbolic = klu_analyze(
            n, const_cast<int*>(column_pointers),
            const_cast<int*>(row_indices), &state->common);
        if (state->symbolic == nullptr) return false;
    }
    if (state->numeric != nullptr) {
        if (klu_refactor(
                const_cast<int*>(column_pointers),
                const_cast<int*>(row_indices),
                const_cast<double*>(csc_values),
                state->symbolic, state->numeric, &state->common) != 0) {
            return true;
        }
        klu_free_numeric(&state->numeric, &state->common);
        state->numeric = nullptr;
    }
    state->numeric = klu_factor(
        const_cast<int*>(column_pointers),
        const_cast<int*>(row_indices),
        const_cast<double*>(csc_values),
        state->symbolic, &state->common);
    return state->numeric != nullptr;
#else
    (void)n;
    (void)column_pointers;
    (void)row_indices;
    (void)csc_values;
    (void)state;
    throw_klu_unavailable();
#endif
}

bool solve_klu_factored(int n, double* b, KluFactorState* state)
{
#if ARCH_HAS_KLU
    return state != nullptr && state->symbolic != nullptr
        && state->numeric != nullptr
        && klu_solve(state->symbolic, state->numeric, n, 1, b, &state->common) != 0;
#else
    (void)n;
    (void)b;
    (void)state;
    throw_klu_unavailable();
#endif
}

} // namespace arch::linalg::detail
