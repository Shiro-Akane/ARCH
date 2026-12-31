/**
 * @file HDF5Writer.h
 * @brief Shared HDF5 payloads and interfaces for plots and checkpoints.
 *
 * Callers supply host-side fields and metadata. Checkpoint payloads include
 * native composition, controller state and scientific identity so the reader
 * can validate their layout; this interface owns no CPU or CUDA solver state.
 */

#pragma once
#include <cstdint>
#include "data/ProvenanceTypes.h"
#include "numerics/curvilinear/GridGeometryView.h"
#include <array>
#include <map>
#include <string>
#include <vector>

namespace io {

// Linux/WSL candidate: checked close, then atomic replacement. Throws on failure.
// Publication alone supplies no scientific provenance, units or native bounds.
void write_hdf5_plt_impl(const std::string& filepath, double current_time, int dim, const std::string& geom,
                         const std::vector<size_t>& dims,
                         const std::vector<double>& coord_x, const std::vector<double>& coord_y, const std::vector<double>& coord_z,
                         const std::vector<int>& block_levels, const std::vector<std::uint64_t>& block_mortons,
                         const std::map<std::string, std::vector<double>>& data_map,
                         const PlotNativeGrid* native_grid = nullptr,
                         const PlotSourceIdentity* source_identity = nullptr,
                         const std::map<std::string, PlotFieldMetadata>* field_metadata = nullptr,
                         int publication_index = -1);

void write_hdf5_chk_impl(const std::string& filepath, const CheckpointData& checkpoint);
CheckpointData read_hdf5_chk_impl(const std::string& filepath);

} // namespace io
