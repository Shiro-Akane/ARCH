# Link optional CPU providers and required I/O dependencies to existing targets.
# This runs after test/backend declaration so their narrow dependencies stay local.

# 1. OpenMP
set(ARCH_HOST_OPENMP_TARGETS
    ARCH arch_core arch_numerics arch_physics arch_io
    arch_driver_runtime arch_solver_dispatch arch_api ${ARCH_HYDRO_OPENMP_TARGETS})
if(ARCH_ENABLE_OPENMP)
    if(MSVC)
        # DenseWrap uses the existing OpenMP SIMD directives. MSVC's plain
        # /openmp mode only implements OpenMP 2.0. FluxRegister also uses atomic
        # update/write, requiring LLVM mode. Keep the common strict-FP contract.
        # MSVC 19.38 still needs experimental explicitly alongside LLVM mode
        # for SIMD. Install its matching libomp runtime for native execution.
        set(OpenMP_CXX_FLAGS "/openmp:llvm /openmp:experimental")
    endif()
    find_package(OpenMP REQUIRED COMPONENTS CXX)
    foreach(target IN LISTS ARCH_HOST_OPENMP_TARGETS)
        target_link_libraries(${target} PRIVATE OpenMP::OpenMP_CXX)
        target_compile_definitions(${target} PRIVATE ARCH_OPENMP_ENABLED=1)
    endforeach()
    if(TARGET arch_reduction_contract)
        target_link_libraries(arch_reduction_contract PRIVATE OpenMP::OpenMP_CXX)
        target_compile_definitions(arch_reduction_contract PRIVATE
            ARCH_OPENMP_ENABLED=1)
    endif()
    # These existing tests instantiate real Host boundary/RK templates in
    # their own TUs; a linked runtime alone cannot enable their OMP pragmas.
    foreach(target arch_boundary_plan arch_gravity_stage_contract)
        if(TARGET ${target})
            target_link_libraries(${target} PRIVATE OpenMP::OpenMP_CXX)
            target_compile_definitions(${target} PRIVATE ARCH_OPENMP_ENABLED=1)
        endif()
    endforeach()
    message(STATUS "[DEP] OpenMP enabled for target ARCH")
else()
    target_compile_definitions(arch_build_contract INTERFACE ARCH_OPENMP_ENABLED=0)
    if(MSVC)
        target_compile_options(arch_build_contract INTERFACE
            $<$<COMPILE_LANGUAGE:CXX>:/openmp->
            $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=/openmp->)
    else()
        target_compile_options(arch_build_contract INTERFACE
            $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-openmp>
            $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=-fno-openmp>)
        target_link_options(arch_build_contract INTERFACE
            $<$<LINK_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-openmp>)
    endif()
    foreach(target IN LISTS ARCH_HOST_OPENMP_TARGETS)
        target_compile_definitions(${target} PRIVATE ARCH_OPENMP_ENABLED=0)
    endforeach()
    if(TARGET arch_reduction_contract)
        target_compile_definitions(arch_reduction_contract PRIVATE
            ARCH_OPENMP_ENABLED=0)
    endif()
    if(TARGET arch_gravity_stage_contract)
        target_compile_definitions(arch_gravity_stage_contract PRIVATE ARCH_OPENMP_ENABLED=0)
    endif()
    message(STATUS "[DEP] OpenMP disabled for target ARCH")
endif()

# 2. HDF5 (C API only) & 3. HighFive header-only adapter
# HighFive consumes only the HDF5 C library; ARCH never uses HDF5 CXX or HL.
# FindHDF5 caches the wrapper-reported parallel flag. Reset only this stale
# cross-configure state so a failed wrapper probe cannot raise a false mismatch.
unset(HDF5_IS_PARALLEL)
unset(HDF5_IS_PARALLEL CACHE)
find_package(HDF5 REQUIRED COMPONENTS C)

include(FetchContent)
FetchContent_Declare(
    highfive
    GIT_REPOSITORY https://github.com/BlueBrain/HighFive.git
    GIT_TAG v2.9.0
    SOURCE_SUBDIR __arch_header_only_highfive__
)
FetchContent_MakeAvailable(highfive)

add_library(arch_hdf5_adapter INTERFACE)
target_include_directories(arch_hdf5_adapter SYSTEM INTERFACE
    "${highfive_SOURCE_DIR}/include"
    ${HDF5_INCLUDE_DIRS})
if(TARGET HDF5::HDF5)
    target_link_libraries(arch_hdf5_adapter INTERFACE HDF5::HDF5)
elseif(HDF5_C_LIBRARIES)
    target_link_libraries(arch_hdf5_adapter INTERFACE ${HDF5_C_LIBRARIES})
else()
    target_link_libraries(arch_hdf5_adapter INTERFACE ${HDF5_LIBRARIES})
endif()

target_link_libraries(arch_physics PRIVATE arch_hdf5_adapter)
foreach(target IN LISTS ARCH_HYDRO_HDF5_TARGETS)
    target_link_libraries(${target} PRIVATE arch_hdf5_adapter)
endforeach()
target_link_libraries(arch_io PRIVATE arch_hdf5_adapter)
message(STATUS "[DEP] HDF5 C library and HighFive headers configured via arch_hdf5_adapter")

# The Host comparison utility reads the production checkpoint schema directly.
# Keep it on the same HDF5Writer implementation as CPU restart rather than
# introducing a CUDA-specific reader or duplicating schema logic in the test.
if(TARGET arch_cuda_single_level_validation)
    target_sources(arch_cuda_single_level_validation PRIVATE
        src/io/hdf5/HDF5Writer.cpp
        src/core/files/FileFingerprint.cpp)
    target_link_libraries(arch_cuda_single_level_validation PRIVATE
        arch_run_identity arch_hdf5_adapter)
endif()
foreach(target arch_cuda_native_tabular arch_cuda_tabular_completion)
    if(TARGET ${target})
        target_link_libraries(${target} PRIVATE arch_hdf5_adapter)
    endif()
endforeach()

# 4. SuiteSparse KLU
# Prefer an installed CMake package. The fallback pins an upstream release and
# builds only KLU plus its minimal SuiteSparse dependencies without FORCE-mutating
# global CMake cache options.
set(ARCH_KLU_TARGET "")
if(ARCH_ENABLE_KLU)
    find_package(KLU CONFIG QUIET)
    if(TARGET SuiteSparse::KLU)
        set(ARCH_KLU_TARGET SuiteSparse::KLU)
    elseif(TARGET KLU::KLU)
        set(ARCH_KLU_TARGET KLU::KLU)
    elseif(ARCH_FETCH_SUITESPARSE)
        foreach(arch_ss_var BUILD_SHARED_LIBS BUILD_STATIC_LIBS BLA_VENDOR)
            if(DEFINED ${arch_ss_var})
                set(arch_saved_${arch_ss_var}_defined TRUE)
                set(arch_saved_${arch_ss_var} "${${arch_ss_var}}")
            else()
                set(arch_saved_${arch_ss_var}_defined FALSE)
            endif()
        endforeach()
        set(SUITESPARSE_ENABLE_PROJECTS "klu;amd;colamd")
        set(KLU_USE_CHOLMOD OFF)
        set(SUITESPARSE_USE_CUDA OFF)
        set(SUITESPARSE_USE_FORTRAN OFF)
        set(SUITESPARSE_REQUIRE_BLAS OFF)
        set(BLA_VENDOR Generic)
        set(SUITESPARSE_USE_OPENMP OFF)
        set(SUITESPARSE_USE_PYTHON OFF)
        set(SUITESPARSE_DEMOS OFF)
        set(BUILD_SHARED_LIBS OFF)
        set(BUILD_STATIC_LIBS ON)
        FetchContent_Declare(
            suitesparse
            GIT_REPOSITORY https://github.com/DrTimothyAldenDavis/SuiteSparse.git
            GIT_TAG v7.13.0
            GIT_SHALLOW TRUE
        )
        # Keep ARCH compile options and feature definitions out of upstream targets.
        get_property(arch_saved_directory_links DIRECTORY PROPERTY LINK_LIBRARIES)
        set_property(DIRECTORY PROPERTY LINK_LIBRARIES "")

        # Each SuiteSparse component prints the same configuration report.
        # Limit only the default dependency chatter; retain notices, warnings
        # and errors, and respect explicit user log levels or verbose builds.
        # Keep FetchContent in this scope so its output variables remain visible.
        set(arch_restore_dependency_log_level FALSE)
        if(NOT ARCH_VERBOSE_BUILD AND NOT DEFINED CMAKE_MESSAGE_LOG_LEVEL)
            set(CMAKE_MESSAGE_LOG_LEVEL NOTICE)
            set(arch_restore_dependency_log_level TRUE)
        endif()
        FetchContent_MakeAvailable(suitesparse)
        if(arch_restore_dependency_log_level)
            unset(CMAKE_MESSAGE_LOG_LEVEL)
        endif()
        unset(arch_restore_dependency_log_level)
        set_property(DIRECTORY PROPERTY LINK_LIBRARIES "${arch_saved_directory_links}")
        foreach(arch_ss_var BUILD_SHARED_LIBS BUILD_STATIC_LIBS BLA_VENDOR)
            if(arch_saved_${arch_ss_var}_defined)
                set(${arch_ss_var} "${arch_saved_${arch_ss_var}}")
            else()
                unset(${arch_ss_var})
            endif()
            unset(arch_saved_${arch_ss_var}_defined)
            unset(arch_saved_${arch_ss_var})
        endforeach()
        set(ARCH_KLU_TARGET SuiteSparse::KLU)
    endif()
endif()

if(ARCH_KLU_TARGET)
    target_compile_definitions(arch_build_contract INTERFACE ARCH_HAS_KLU=1)
    target_link_libraries(arch_klu PRIVATE ${ARCH_KLU_TARGET})
    message(STATUS "[DEP] SuiteSparse KLU enabled for sparse reaction networks")
else()
    target_compile_definitions(arch_build_contract INTERFACE ARCH_HAS_KLU=0)
    if(ARCH_ENABLE_KLU)
        message(FATAL_ERROR
            "ARCH_ENABLE_KLU=ON but KLU was not found and ARCH_FETCH_SUITESPARSE=OFF")
    endif()
    message(STATUS "[DEP] SuiteSparse KLU disabled; SparseKLU selection will be unavailable")
endif()
