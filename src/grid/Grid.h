/**
 * @file Grid.h
 * @brief Block-local grid extents, native coordinates, and padded array indexing.
 *
 * Three-dimensional native axes are Cartesian (x,y,z), cylindrical (R,z,phi),
 * or spherical (r,theta,phi). Two-dimensional spherical grids use the polar
 * plane (r,phi); cylindrical 2D resolves (R,z) at representative phi=0. Angular
 * coordinates are in radians and meridional coordinates are in cm. GridMetrics owns physical
 * volumes, face areas, and orthonormal spacing derived from this geometry.
 *
 * Array offsets are i + j*stride_y + k*stride_z. Axis indices include ghosts;
 * inactive dimensions retain one storage cell rather than ghost planes.
 */

#pragma once

#include <cmath>
#include <limits>
#include "physics/constant/PhysicalConstants.h"
#include <stdexcept>
#include <string>
#include <vector>

#include "amr/topology/AmrDefines.h"
#include "data/GlobalDefs.h"
#include "numerics/curvilinear/GridGeometryView.h"

// One physical point expressed in each supported coordinate system.
struct PointCoords
{
    double x, y, z;            // Cartesian
    double r, theta, phi;      // Spherical
    double r_cy, phi_cy, z_cy; // Cylindrical
};

// Grid Setup
struct Grid
{
    // -- Dimensionality --
    int dim; ///< Number of spatial dimensions (1, 2 or 3)

    // -- Global Domain Block Count (Root level) --
    int nblockx1;
    int nblockx2;
    int nblockx3;

    int ng; ///< Number of ghost cells (guard cells) on each side

    // -- Memory Layout Strides --
    int stride_y;   ///< Stride for moving 1 index in y-direction
    int stride_z;   ///< Stride for moving 1 index in z-direction
    int total_size; ///< Total number of cells allocated in memory

    // Set by AmrTree::UpdateNeighbors.  Flux reconstruction uses this to
    // distinguish true coarse-fine interfaces from ordinary patch faces.
    bool amr_coarse_fine_face[6] = {false, false, false, false, false, false};

    double dx1; ///< Spatial step size (cell width in x1)
    double dx2; ///< Spatial step size (cell width in x2)
    double dx3; ///< Spatial step size (cell width in x3)

    // -- Physical Domain Boundaries --
    double x1_min; ///< Coordinate of the left physical boundary (x1)
    double x2_min; ///< Coordinate of the left physical boundary (x2)
    double x3_min; ///< Coordinate of the left physical boundary (x3)
    double x1_max; ///< Coordinate of the right physical boundary (x1)
    double x2_max; ///< Coordinate of the right physical boundary (x2)
    double x3_max; ///< Coordinate of the right physical boundary (x3)

    // Native coordinate system used by coordinate conversion and metric views.
    std::string geometry = "cartesian"; ///< "cartesian", "cylindrical", "spherical"


    Grid() : dim(3), nblockx1(1), nblockx2(1), nblockx3(1), ng(0), x1_min(0), x2_min(0), x3_min(0), x1_max(0), x2_max(0), x3_max(0), geometry("cartesian") {}

    Grid(int ng_in,
         double x1_min_in, double x1_max_in,
         double x2_min_in = 0.0, double x2_max_in = 0.0,
         double x3_min_in = 0.0, double x3_max_in = 0.0,
         int nb1 = 1, int nb2 = 1, int nb3 = 1)
        : ng(ng_in),
          x1_min(x1_min_in), x1_max(x1_max_in),
          x2_min(x2_min_in), x2_max(x2_max_in),
          x3_min(x3_min_in), x3_max(x3_max_in),
          nblockx1(nb1), nblockx2(nb2), nblockx3(nb3),
          geometry("cartesian")
    {
        // dim is expected to be explicitly set before InitializeTopology() is called manually
        // Or InitializeTopology() uses the externally set dim.
    }


private:
    /** Validate native extents; configuration and solvers own capability gates. */
    void ValidateDomain() const
    {
        // Both axisymmetric coordinates are lengths. A finite, nonnegative
        // radial domain and finite axial bounds are required before a view is
        // lent; zero radius belongs to a face, never a centered active cell.
        if (dim == 2 && geometry == "cylindrical" &&
            (!std::isfinite(x1_min) || !std::isfinite(x1_max) ||
             !std::isfinite(x2_min) || !std::isfinite(x2_max)))
            throw std::invalid_argument("Domain Error: cylindrical radial and axial bounds must be finite.");
        // 0. Dimensionality and topology checks
        if (amr::BLOCK_NX < 1 || amr::BLOCK_NY < 1 || amr::BLOCK_NZ < 1)
            throw std::invalid_argument("Grid Error: BLOCK dimensions must be >= 1.");
        if (amr::BLOCK_NY == 1 && amr::BLOCK_NZ > 1)
            throw std::invalid_argument("Grid Error: Cross-dimensional topology anomaly. NY == 1 but NZ > 1 is not allowed.");

        // Every active coordinate must have a strictly positive extent.
        if (amr::BLOCK_NX > 0 && x1_max <= x1_min)
            throw std::invalid_argument("Grid Error: x1_max must be strictly greater than x1_min.");
        if (dim >= 2 && amr::BLOCK_NY > 1 && x2_max <= x2_min)
            throw std::invalid_argument("Grid Error: x2_max must be strictly greater than x2_min.");
        if (dim == 3 && amr::BLOCK_NZ > 1 && x3_max <= x3_min)
            throw std::invalid_argument("Grid Error: x3_max must be strictly greater than x3_min.");

        // 1e-10 absorbs decimal-to-binary rounding at angular bounds such as pi.
        const double eps = 1e-10;

        // Apply coordinate-system-specific physical bounds.
        if (geometry == "spherical")
        {
            if (x1_min < 0.0)
                throw std::invalid_argument("Domain Error: r_min cannot be negative.");

            if (dim == 2)
            {
                // Two-dimensional spherical geometry uses the polar (r, phi) plane.
                if ((x2_max - x2_min) > 2.0 * arch::constants::math::pi + eps)
                    throw std::invalid_argument("Domain Error (2D Polar): Azimuthal angle phi (y bounds) cannot exceed 2*pi.");
            }
            else if (dim == 3)
            {
                // In 3D spherical coordinates, x2 is theta in [0,pi] and x3 is phi in [0,2pi].
                if (x2_min < -eps || x2_max > arch::constants::math::pi + eps)
                    throw std::invalid_argument("Domain Error (Spherical): Polar angle theta (y bounds) must be within [0, pi].");
                if ((x3_max - x3_min) > 2.0 * arch::constants::math::pi + eps)
                    throw std::invalid_argument("Domain Error (Spherical): Azimuthal angle phi range cannot exceed 2*pi.");
            }
        }
        else if (geometry == "cylindrical")
        {
            if (x1_min < 0.0)
                throw std::invalid_argument("Domain Error: R_min cannot be negative.");

            // x2 is an unrestricted axial length; only 3D has an active phi axis.
            if (dim == 3)
            {
                if ((x3_max - x3_min) > 2.0 * arch::constants::math::pi + eps)
                    throw std::invalid_argument("Domain Error (Cylindrical): Azimuthal angle phi (z bounds) cannot exceed 2*pi.");
            }
        }
    }
public:
    /**
     * @brief Computes dimensions, steps, and memory strides.
     * Centralized to avoid duplicated code in constructors.
     */
    void InitializeTopology()
    {
        // Step Length
        dx1 = (amr::BLOCK_NX > 0) ? (x1_max - x1_min) / amr::BLOCK_NX : 0.0;
        dx2 = (amr::BLOCK_NY > 1 && dim >= 2) ? (x2_max - x2_min) / amr::BLOCK_NY : 0.0;
        dx3 = (amr::BLOCK_NZ > 1 && dim == 3) ? (x3_max - x3_min) / amr::BLOCK_NZ : 0.0;

        // Total length including NG cells (only for logical info if needed, memory is fixed)
        total_x_ = amr::BLOCK_NX + 2 * ng;
        total_y_ = (dim >= 2) ? amr::BLOCK_NY + 2 * ng : 1;
        total_z_ = (dim == 3) ? amr::BLOCK_NZ + 2 * ng : 1;

        // Calculate strides (USING AMR CONSTANTS)
        stride_y = amr::PAD_NX;
        stride_z = amr::PAD_NX * total_y_;
        total_size = amr::PAD_NX * total_y_ * total_z_;

        // Check Domain
        ValidateDomain();
    }

    int GetTotalX() const { return total_x_; }
    int GetTotalY() const { return total_y_; }
    int GetTotalZ() const { return total_z_; }

private:
    int total_x_, total_y_, total_z_;
public:
    /**
     * @brief Return physical axis names for HDF5/XDMF post-processing.
     */
    std::vector<std::string> GetAxisNames() const
    {
        if (geometry == "spherical")
        {
            if (dim == 1)
                return {"r"};
            if (dim == 2)
                return {"r", "phi"}; // The 2D spherical case is a polar plane.
            return {"r", "theta", "phi"};
        }
        else if (geometry == "cylindrical")
        {
            if (dim == 1)
                return {"r_cy"};
            if (dim == 2)
                return {"r_cy", "z_cy"};
            return {"r_cy", "z_cy", "phi_cy"};
        }

        // Cartesian axis names are the default.
        if (dim == 1)
            return {"x"};
        if (dim == 2)
            return {"x", "y"};
        return {"x", "y", "z"};
    }

    /**
     * @brief Return {x,y,z,r,theta,phi} for one cell center.
     * The result exposes a common physical-coordinate view independent of the
     * grid's native Cartesian, cylindrical, or spherical coordinates.
     */
    PointCoords GetPhysicalCoords(int i, int j = 0, int k = 0) const
    {
        return PhysicalCoordsFromNative(dim, geometry, GetCellCenterX(i),
                                        GetCellCenterY(j), GetCellCenterZ(k));
    }

    /**
     * @brief Unravel a padded linear cell offset (i + j*stride_y + k*stride_z) into (i, j, k).
     */
    void UnravelIndex(int linear_cell, int& i, int& j, int& k) const noexcept
    {
        k = linear_cell / stride_z;
        const int remainder = linear_cell - k * stride_z;
        j = remainder / stride_y;
        i = remainder - j * stride_y;
    }

    /**
     * @brief Return physical coordinates for one padded linear cell offset.
     */
    PointCoords GetPhysicalCoordsFromLinearIndex(int linear_cell) const
    {
        int i = 0;
        int j = 0;
        int k = 0;
        UnravelIndex(linear_cell, i, j, k);
        return GetPhysicalCoords(i, j, k);
    }

    // Shared coordinate expansion for grid cells and initial-preview samples.
    // This does not allocate a grid or change sampling resolution.
    static PointCoords PhysicalCoordsFromNative(int dim, const std::string &geometry,
                                                double cx, double cy = 0.0, double cz = 0.0)
    {
        PointCoords coords{};

        // Supply deterministic inactive-coordinate values for 1D and 2D grids.
        if (dim == 1)
        {
            cy = (geometry == "spherical") ? arch::constants::math::pi / 2.0 : 0.0;
        } // A 1D spherical radial line is represented in the equatorial plane.
        if (dim <= 2)
        {
            cz = 0.0;
        }

        // Expand native coordinates into the complete physical-coordinate view.
        if (geometry == "cartesian")
        {
            coords.x = cx;
            coords.y = cy;
            coords.z = cz;

            coords.r = std::sqrt(cx * cx + cy * cy + cz * cz);
            // Existing coordinate-query convention: choose theta=0 within
            // 1e-14 cm of the origin, where the exact zero-radius angle is
            // undefined. Radius and finite-volume measures are not floored.
            coords.theta = (coords.r > 1e-14) ? std::acos(cz / coords.r) : 0.0;
            coords.phi = std::atan2(cy, cx);

            // Derive cylindrical coordinates from Cartesian coordinates.
            coords.r_cy = std::sqrt(cx * cx + cy * cy);
            coords.phi_cy = coords.phi;
            coords.z_cy = cz;
        }
        else if (geometry == "spherical")
        {
            coords.r = cx;
            // In two dimensions, cy is the azimuthal angle phi.
            if (dim == 2)
            {
                coords.theta = arch::constants::math::pi / 2.0; // Two-dimensional spherical grids lie in the equatorial plane.
                coords.phi = cy;           // The second native coordinate is azimuth phi.
            }
            else
            {
                coords.theta = cy;
                coords.phi = cz;
            }

            coords.x = coords.r * std::sin(coords.theta) * std::cos(coords.phi);
            coords.y = coords.r * std::sin(coords.theta) * std::sin(coords.phi);
            coords.z = coords.r * std::cos(coords.theta);

            // Derive cylindrical coordinates for geometry-independent case shapes.
            coords.r_cy = coords.r * std::sin(coords.theta);
            coords.phi_cy = coords.phi;
            coords.z_cy = coords.z;
        }
        else if (geometry == "cylindrical")
        {
            // The unresolved phi of an axisymmetric sample is zero; its
            // second native coordinate remains z, including negative z.
            coords.r_cy = cx;
            coords.z_cy = cy;
            coords.phi_cy = cz;

            coords.x = coords.r_cy * std::cos(coords.phi_cy);
            coords.y = coords.r_cy * std::sin(coords.phi_cy);
            coords.z = coords.z_cy;

            // Derive spherical coordinates from cylindrical coordinates.
            if (dim == 2) {
                // atan2(r,z) preserves the polar angle of an arbitrarily small
                // nonzero sample and avoids dividing by a rounded radius.
                coords.r = std::hypot(coords.r_cy, coords.z_cy);
                coords.theta = coords.r > 0.0 ? std::atan2(coords.r_cy, coords.z_cy) : 0.0;
            } else {
                coords.r = std::sqrt(coords.r_cy * coords.r_cy + coords.z_cy * coords.z_cy);
                // Same 1e-14 cm angle convention as the Cartesian embedding;
                // the native 2D branch above instead uses nonzero-radius atan2.
                coords.theta = (coords.r > 1e-14) ? std::acos(coords.z_cy / coords.r) : 0.0;
            }
            coords.phi = coords.phi_cy;
        }

        return coords;
    }
    /**
     * @brief Core 1D mapping: converts 3D (i, j, k) indices to flattened 1D array index.
     * Provides default arguments so GetIndex(i) still works for 1D.
     */
    int GetIndex(int i, int j = 0, int k = 0) const
    {
        return k * stride_z + j * stride_y + i;
    }

    /**
     * @brief Returns the total allocation size required for data arrays.
     * Includes both physical cells and ghost cells on both sides.
     */
    int GetTotalSize() const { return total_size; }

    /**
     * @brief Computes the physical coordinate (center) of a cell given its global index.
     * @param i Block-local x1 index, including ghost cells (not a flat offset).
     * @return The physical x-coordinate.
     */
    double GetCellCenterX(int i) const
    {
        // Formula: x1_min + (local_index * dx1) + half_cell
        return x1_min + (i - ng) * dx1 + 0.5 * dx1;
    }
    double GetCellCenterY(int j) const
    {
        if (dim < 2)
            return 0.0;
        return x2_min + (j - ng) * dx2 + 0.5 * dx2;
    }

    double GetCellCenterZ(int k) const
    {
        if (dim < 3)
            return 0.0;
        return x3_min + (k - ng) * dx3 + 0.5 * dx3;
    }
    /// Left face position of cell i in x-direction (r_{i-1/2})
    double GetFacePosL(int i) const
    {
        return x1_min + (i - ng) * dx1;
    }
    /// Right face position of cell i in x-direction (r_{i+1/2})
    double GetFacePosR(int i) const
    {
        return x1_min + (i - ng + 1) * dx1;
    }

    /** Axial cell bounds in x2 for the ordinary band/curvilinear metrics. */
    double GetAxialFacePosL(int j) const
    {
        return x2_min + (j - ng) * dx2;
    }
    double GetAxialFacePosR(int j) const
    {
        return x2_min + (j - ng + 1) * dx2;
    }

    /** Cell length along one axis; dx1/dx2/dx3 stay representative. */
    double CellWidth(int axis,int index) const
    {
        return axis==0?dx1:axis==1?dx2:axis==2?dx3:
            std::numeric_limits<double>::quiet_NaN();
    }
    // -- Loop Bounds for Physical Domain --

    // X-direction bounds
    int Is() const { return ng; }
    int Ie() const { return amr::BLOCK_NX + ng; }

    // Y-direction bounds (if 1D, loop will run exactly once: from 0 to 1)
    int Js() const { return (dim >= 2) ? ng : 0; }
    int Je() const { return (dim >= 2) ? amr::BLOCK_NY + ng : 1; }

    // Z-direction bounds
    int Ks() const { return (dim == 3) ? ng : 0; }
    int Ke() const { return (dim == 3) ? amr::BLOCK_NZ + ng : 1; }
};
