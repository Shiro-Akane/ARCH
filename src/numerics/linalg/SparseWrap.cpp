/**
 * @file SparseWrap.cpp
 * @brief Private SuiteSparse KLU handle lifecycle and CSC factorization bridge.
 *
 * Isolates <klu.h> to a single compiled translation unit so configuration,
 * metadata, and dense-network headers never depend on SuiteSparse headers.
 */
#include "numerics/linalg/SparseWrap.h"

#include "core/CompensatedSum.h"
#include "core/MathClassification.h"
#include "numerics/linalg/SparseResidual.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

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
    bool refactored = false;
    std::vector<double> rhs_copy;
    std::vector<double> row_product;
    std::vector<double> row_scale;
    std::vector<double> correction_rhs;
    std::vector<arch::math::CompensatedSum> row_residual;

    void clear_numeric() noexcept
    {
        if (numeric != nullptr) {
            klu_free_numeric(&numeric, &common);
            numeric = nullptr;
        }
        refactored = false;
    }

    void clear_factors() noexcept
    {
        clear_numeric();
        if (symbolic != nullptr) {
            klu_free_symbolic(&symbolic, &common);
            symbolic = nullptr;
        }
    }

    ~KluFactorState() { clear_factors(); }
#endif
};

#if ARCH_HAS_KLU
namespace {

bool csc_entries_finite(int n, const int* column_pointers,
                        const int* row_indices, const double* csc_values) noexcept
{
    if (n <= 0 || column_pointers == nullptr || row_indices == nullptr
        || csc_values == nullptr || column_pointers[0] != 0) {
        return false;
    }
    for (int col = 0; col < n; ++col) {
        const int begin = column_pointers[col];
        const int end = column_pointers[col + 1];
        if (begin < 0 || end < begin) return false;
        for (int slot = begin; slot < end; ++slot) {
            if (row_indices[slot] < 0 || row_indices[slot] >= n) return false;
            if (!arch::math::isfinite(csc_values[slot])) return false;
        }
    }
    return true;
}

bool numeric_factors_usable(int n, const klu_numeric* numeric,
                            const klu_common& common) noexcept
{
    if (numeric == nullptr || common.status != KLU_OK) return false;
    if (common.structural_rank >= 0 && common.structural_rank != n) return false;
    if (common.numerical_rank >= 0 && common.numerical_rank != n) return false;
    const auto* u_diag = static_cast<const double*>(numeric->Udiag);
    if (u_diag == nullptr) return false;
    for (int i = 0; i < n; ++i) {
        if (!arch::math::isfinite(u_diag[i]) || u_diag[i] == 0.0) return false;
    }
    if (numeric->Rs != nullptr) {
        for (int i = 0; i < n; ++i) {
            if (!arch::math::isfinite(numeric->Rs[i]) || !(numeric->Rs[i] > 0.0))
                return false;
        }
    }
    return true;
}

SparseResidualState evaluate_csc_residual(
    int n, const int* column_pointers, const int* row_indices,
    const double* csc_values, const double* rhs_orig, const double* solution,
    KluFactorState& state)
{
    const auto extent = static_cast<std::size_t>(n);
    state.row_product.assign(extent, 0.0);
    state.row_scale.resize(extent);
    state.correction_rhs.resize(extent);
    state.row_residual.assign(extent, arch::math::CompensatedSum{});
    for (int i = 0; i < n; ++i) {
        const double rhs = rhs_orig[i];
        if (!arch::math::isfinite(rhs) || !arch::math::isfinite(solution[i]))
            return SparseResidualState::Unrefinable;
        state.row_scale[static_cast<std::size_t>(i)] = std::abs(rhs);
        state.row_residual[static_cast<std::size_t>(i)].add(rhs);
    }
    for (int col = 0; col < n; ++col) {
        const double x = solution[col];
        for (int slot = column_pointers[col]; slot < column_pointers[col + 1]; ++slot) {
            const int row = row_indices[slot];
            if (row < 0 || row >= n) return SparseResidualState::Unrefinable;
            const double a = csc_values[slot];
            if (!arch::math::isfinite(a)) return SparseResidualState::Unrefinable;
            const double term = a * x;
            if (!arch::math::isfinite(term)) return SparseResidualState::Unrefinable;
            const auto r = static_cast<std::size_t>(row);
            state.row_product[r] += term;
            state.row_scale[r] += std::abs(term);
            state.row_residual[r].add_product(-a, x);
        }
    }
    auto worst = SparseResidualState::Accurate;
    for (int row = 0; row < n; ++row) {
        const auto r = static_cast<std::size_t>(row);
        const double corr = state.row_residual[r].value();
        if (!arch::math::isfinite(state.row_product[r])
            || !arch::math::isfinite(state.row_scale[r])
            || !arch::math::isfinite(corr)) {
            return SparseResidualState::Unrefinable;
        }
        state.correction_rhs[r] = corr;
        if (!sparse_residual_accurate(
                n, state.row_product[r], rhs_orig[row], state.row_scale[r])) {
            worst = SparseResidualState::Correctable;
        }
    }
    return worst;
}

bool solve_and_verify_with_current_factors(
    int n, const int* column_pointers, const int* row_indices,
    const double* csc_values, double* b, KluFactorState& state)
{
    std::copy(state.rhs_copy.begin(), state.rhs_copy.end(), b);
    if (klu_solve(state.symbolic, state.numeric, n, 1, b, &state.common) == 0
        || state.common.status != KLU_OK) {
        return false;
    }
    auto residual_state = evaluate_csc_residual(
        n, column_pointers, row_indices, csc_values, state.rhs_copy.data(), b, state);
    for (int retry = 0;
         residual_state == SparseResidualState::Correctable && retry < 2;
         ++retry) {
        if (klu_solve(state.symbolic, state.numeric, n, 1,
                      state.correction_rhs.data(), &state.common) == 0
            || state.common.status != KLU_OK) {
            return false;
        }
        for (int i = 0; i < n; ++i) {
            const double next = b[i] + state.correction_rhs[static_cast<std::size_t>(i)];
            if (!arch::math::isfinite(next)) return false;
            b[i] = next;
        }
        residual_state = evaluate_csc_residual(
            n, column_pointers, row_indices, csc_values, state.rhs_copy.data(), b, state);
    }
    return residual_state == SparseResidualState::Accurate;
}

} // namespace
#endif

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
    if (!csc_entries_finite(n, column_pointers, row_indices, csc_values)) {
        if (state != nullptr) state->clear_numeric();
        return false;
    }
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
        if (state->symbolic == nullptr || state->common.status != KLU_OK
            || (state->common.structural_rank >= 0
                && state->common.structural_rank != n)) {
            state->clear_factors();
            return false;
        }
    }
    if (state->numeric != nullptr) {
        if (klu_refactor(
                const_cast<int*>(column_pointers),
                const_cast<int*>(row_indices),
                const_cast<double*>(csc_values),
                state->symbolic, state->numeric, &state->common) != 0
            && numeric_factors_usable(n, state->numeric, state->common)) {
            state->refactored = true;
            return true;
        }
        state->clear_numeric();
    }
    state->numeric = klu_factor(
        const_cast<int*>(column_pointers),
        const_cast<int*>(row_indices),
        const_cast<double*>(csc_values),
        state->symbolic, &state->common);
    state->refactored = false;
    if (!numeric_factors_usable(n, state->numeric, state->common)) {
        state->clear_numeric();
        return false;
    }
    return true;
#else
    (void)n;
    (void)column_pointers;
    (void)row_indices;
    (void)csc_values;
    (void)state;
    throw_klu_unavailable();
#endif
}

bool solve_klu_factored(int n, const int* column_pointers,
                        const int* row_indices, const double* csc_values,
                        double* b, KluFactorState* state)
{
#if ARCH_HAS_KLU
    if (b == nullptr || state == nullptr || state->symbolic == nullptr
        || !numeric_factors_usable(n, state->numeric, state->common)
        || !csc_entries_finite(n, column_pointers, row_indices, csc_values)) {
        return false;
    }
    for (int i = 0; i < n; ++i) {
        if (!arch::math::isfinite(b[i])) return false;
    }
    state->rhs_copy.assign(b, b + n);
    if (solve_and_verify_with_current_factors(
            n, column_pointers, row_indices, csc_values, b, *state)) {
        return true;
    }
    if (state->refactored) {
        state->clear_numeric();
        state->numeric = klu_factor(
            const_cast<int*>(column_pointers),
            const_cast<int*>(row_indices),
            const_cast<double*>(csc_values),
            state->symbolic, &state->common);
        if (!numeric_factors_usable(n, state->numeric, state->common)) {
            state->clear_numeric();
            return false;
        }
        if (solve_and_verify_with_current_factors(
                n, column_pointers, row_indices, csc_values, b, *state)) {
            return true;
        }
    }
    state->clear_numeric();
    return false;
#else
    (void)n;
    (void)column_pointers;
    (void)row_indices;
    (void)csc_values;
    (void)b;
    (void)state;
    throw_klu_unavailable();
#endif
}

} // namespace arch::linalg::detail
