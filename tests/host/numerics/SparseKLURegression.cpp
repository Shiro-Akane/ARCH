/**
 * @file SparseKLURegression.cpp
 * @brief Recover a manufactured solution with the CPU sparse linear solver.
 *
 * Assemble b = A x for a tridiagonal matrix with diagonal 4 and off-diagonal
 * entries -1. The known x_i = sin(0.17 (i + 1)) checks the solve independently
 * of a dense solver and also exercises sparse matrix indexing and storage.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include "numerics/linalg/SparseResidual.h"
#include "numerics/linalg/SparseWrap.h"

namespace {

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void verify_tridiagonal_161()
{
    constexpr int n = 161;
    SparseMatrixData<n> matrix;
    std::array<double, n> expected{};
    double rhs[n]{};
    for (int i = 0; i < n; ++i) expected[i] = std::sin(0.17 * (i + 1));
    for (int i = 0; i < n; ++i) {
        matrix.set(i + 1, i + 1, 4.0);
        rhs[i] = 4.0 * expected[i];
        if (i > 0) {
            matrix.set(i + 1, i, -1.0);
            rhs[i] -= expected[i - 1];
        }
        if (i + 1 < n) {
            matrix.set(i + 1, i + 2, -1.0);
            rhs[i] -= expected[i + 1];
        }
    }
    double rhs_orig[n]{};
    std::copy(rhs, rhs + n, rhs_orig);
    require(SparseKLUSolver::solve<n, n>(matrix, rhs), "KLU factorization failed");
    double worst = 0.0;
    for (int i = 0; i < n; ++i) {
        worst = std::max(worst, std::abs(rhs[i] - expected[i]));
        double product = 4.0 * rhs[i];
        double scale = std::abs(rhs_orig[i]) + std::abs(4.0 * rhs[i]);
        if (i > 0) {
            product -= rhs[i - 1];
            scale += std::abs(rhs[i - 1]);
        }
        if (i + 1 < n) {
            product -= rhs[i + 1];
            scale += std::abs(rhs[i + 1]);
        }
        require(arch::linalg::sparse_residual_accurate(n, product, rhs_orig[i], scale),
                "KLU 161x161 solution failed backward residual check");
    }
    std::cout << "KLU 161x161 sparse solve max absolute error: " << worst
              << ", structural nnz=" << matrix.values.size() << std::endl;
    require(worst <= 1.0e-11, "KLU regression exceeded tolerance");
}

void verify_nonfinite_and_singular_rejection()
{
    // Non-finite matrix coefficient must fail factorization.
    {
        SparseMatrixData<3> nan_matrix;
        nan_matrix.set(1, 1, 2.0);
        nan_matrix.set(2, 2, std::numeric_limits<double>::quiet_NaN());
        nan_matrix.set(3, 3, 2.0);
        int pivots[3]{};
        require(!SparseKLUSolver::factorize<3, 3>(nan_matrix, pivots),
                "KLU factorize accepted a NaN matrix coefficient");
    }

    // Non-finite RHS must be rejected and converted to NaN by solve_with_factors.
    {
        SparseMatrixData<3> diag;
        diag.set(1, 1, 2.0);
        diag.set(2, 2, 3.0);
        diag.set(3, 3, 4.0);
        int pivots[3]{};
        require(SparseKLUSolver::factorize<3, 3>(diag, pivots),
                "KLU diagonal factorization failed");
        double bad_rhs[3]{1.0, std::numeric_limits<double>::infinity(), 1.0};
        SparseKLUSolver::solve_with_factors<3, 3>(diag, pivots, bad_rhs);
        require(std::isnan(bad_rhs[0]) && std::isnan(bad_rhs[1]) && std::isnan(bad_rhs[2]),
                "KLU solve_with_factors accepted a non-finite RHS");
    }

    // BTF 1x1 zero-diagonal singleton block (both fresh factor and refactor).
    {
        SparseMatrixData<3> btf_singleton;
        btf_singleton.set(1, 1, 4.0);
        btf_singleton.set(2, 2, 2.0);
        btf_singleton.set(3, 3, 5.0);
        double rhs[3]{4.0, 2.0, 5.0};
        require(SparseKLUSolver::solve<3, 3>(btf_singleton, rhs),
                "Initial nonsingular BTF singleton solve failed");
        // Keep identical sparsity pattern so KLU attempts klu_refactor first,
        // where upstream klu_refactor leaves Udiag[1] == 0.0 with KLU_OK.
        btf_singleton.set(2, 2, 0.0);
        double singular_rhs[3]{4.0, 2.0, 5.0};
        require(!SparseKLUSolver::solve<3, 3>(btf_singleton, singular_rhs),
                "KLU refactor/factor accepted a zero BTF 1x1 singleton block");
    }
}

void verify_refactor_pivot_shift_recovery()
{
    // Step 1: establish diagonal pivot order on a fixed 2x2 sparsity pattern.
    SparseMatrixData<2> matrix;
    matrix.set(1, 1, 1.0);
    matrix.set(1, 2, 1.0);
    matrix.set(2, 1, 1.0);
    matrix.set(2, 2, 2.0);
    int pivots[2]{};
    require(SparseKLUSolver::factorize<2, 2>(matrix, pivots),
            "Initial 2x2 KLU factorization failed");
    double rhs1[2]{3.0, 5.0};
    SparseKLUSolver::solve_with_factors<2, 2>(matrix, pivots, rhs1);
    require(std::abs(rhs1[0] - 1.0) < 1.0e-14 && std::abs(rhs1[1] - 2.0) < 1.0e-14,
            "Initial 2x2 KLU solution mismatch");

    // Step 2: collapse (1,1) to 1e-20 without changing the sparsity pattern.
    // klu_refactor reuses frozen pivot (1,1), losing all precision in U(2,2);
    // solve_with_factors must detect the residual failure and re-pivot via klu_factor.
    matrix.set(1, 1, 1.0e-20);
    matrix.set(1, 2, 1.0);
    matrix.set(2, 1, 1.0);
    matrix.set(2, 2, 2.0);
    require(SparseKLUSolver::factorize<2, 2>(matrix, pivots),
            "Refactorization of shifted-pivot 2x2 matrix failed");
    double rhs2[2]{1.0e-20 * 1.0 + 2.0, 1.0 + 4.0};
    SparseKLUSolver::solve_with_factors<2, 2>(matrix, pivots, rhs2);
    require(std::isfinite(rhs2[0]) && std::isfinite(rhs2[1])
                && std::abs(rhs2[0] - 1.0) < 1.0e-13
                && std::abs(rhs2[1] - 2.0) < 1.0e-13,
            "KLU failed to re-factor after frozen-pivot loss of accuracy");

    // Step 3: exact zero on the former diagonal pivot also recovers via klu_factor.
    matrix.set(1, 1, 0.0);
    require(SparseKLUSolver::factorize<2, 2>(matrix, pivots),
            "KLU failed to re-pivot when former diagonal pivot became zero");
    double rhs3[2]{2.0, 5.0};
    SparseKLUSolver::solve_with_factors<2, 2>(matrix, pivots, rhs3);
    require(std::abs(rhs3[0] - 1.0) < 1.0e-14 && std::abs(rhs3[1] - 2.0) < 1.0e-14,
            "KLU re-pivoted solution after zero diagonal mismatch");
}

} // namespace

int main()
{
    verify_tridiagonal_161();
    verify_nonfinite_and_singular_rejection();
    verify_refactor_pivot_shift_recovery();
    return 0;
}
