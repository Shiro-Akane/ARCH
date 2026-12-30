cmake_minimum_required(VERSION 3.22)
if(POLICY CMP0144)
    cmake_policy(SET CMP0144 NEW)
endif()

# Reject unsupported equation sets before compiler probes and dependency downloads.
include(cmake/project/HydroModels.cmake)
project(ARCH LANGUAGES C CXX)

# Build order is explicit: layered archives, backend, providers, then I/O tests.
# Modules are included in this directory (not add_subdirectory), preserving
# source properties, output paths and target-explicit numerical contracts.
# See cmake/README.md for module ownership and extension points.
include(cmake/project/BuildOptions.cmake)
if(ARCH_ENABLE_CUDA AND NOT ARCH_HAS_NEWTONIAN)
    message(FATAL_ERROR "SRHD supports CPU only. Reconfigure with -DARCH_ENABLE_CUDA=OFF "
        "or select -DARCH_HYDRO_MODELS=BOTH for Newtonian CUDA and SRHD CPU.")
endif()
include(cmake/project/BuildScheduling.cmake)
if(ARCH_ENABLE_CUDA)
    arch_configure_cuda_pools()
endif()
include(cmake/project/Application.cmake)

include(CTest)
if(BUILD_TESTING)
    if(ARCH_HAS_NEWTONIAN)
        include(cmake/tests/HostTests.cmake)
    endif()
    if(ARCH_HAS_SRHD)
        include(cmake/tests/SrhdTests.cmake)
    endif()
endif()

if(ARCH_ENABLE_CUDA)
    # Newly declared CUDA targets, including tests, start in the heavy pool.
    if(ARCH_CUDA_HEAVY_JOB_POOL)
        set(arch_host_compile_pool "${CMAKE_JOB_POOL_COMPILE}")
        set(CMAKE_JOB_POOL_COMPILE "${ARCH_CUDA_HEAVY_JOB_POOL}")
    endif()
    include(cmake/cuda/CudaBackend.cmake)
    if(BUILD_TESTING)
        include(cmake/tests/CudaTests.cmake)
    endif()
    if(ARCH_CUDA_HEAVY_JOB_POOL)
        set(CMAKE_JOB_POOL_COMPILE "${arch_host_compile_pool}")
    endif()
endif()

include(cmake/dependencies/Dependencies.cmake)
if(WIN32)
    include(cmake/project/WindowsRuntime.cmake)
endif()
include(cmake/studio/Studio.cmake)
include(cmake/project/BuildIdentity.cmake)
if(BUILD_TESTING AND ARCH_HAS_NEWTONIAN)
    arch_register_io_regression_tests()
endif()

include(cmake/project/CapabilitySummary.cmake)
