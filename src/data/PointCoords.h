/**
 * @file PointCoords.h
 * @brief Physical point representation across Cartesian, spherical and cylindrical charts.
 */

#pragma once

// One physical point expressed in each supported coordinate system.
struct PointCoords
{
    double x, y, z;            // Cartesian
    double r, theta, phi;      // Spherical
    double r_cy, phi_cy, z_cy; // Cylindrical
};
