# The SRHD-only build needs its own ProblemHelper owner. In BOTH the
# Newtonian target already supplies the same registration and Init entry.
if(NOT ARCH_HAS_NEWTONIAN)
    add_library(arch_srhd_initialization STATIC src/core/problem/ProblemHelper.cpp)
    target_include_directories(arch_srhd_initialization PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ARCH_CUSTOM_REGISTRY_DIR}")
    target_link_libraries(arch_srhd_initialization PUBLIC arch_build_contract arch_physics)
    target_link_libraries(arch_solver_dispatch PRIVATE arch_srhd_initialization)
    list(APPEND ARCH_HYDRO_TARGETS arch_srhd_initialization)
    list(APPEND ARCH_HYDRO_OPENMP_TARGETS arch_srhd_initialization)
    list(APPEND ARCH_HYDRO_HDF5_TARGETS arch_srhd_initialization)
endif()
