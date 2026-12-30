/** Same-directory staging and checked HDF5 closure, shared by output owners. */
#pragma once

#include <functional>
#include <string>

namespace HighFive { class File; }

namespace io {
void write_atomic_hdf5(const std::string& filepath, const char* label,
                       const std::function<void(HighFive::File&)>& populate);
} // namespace io
