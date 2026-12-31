# Declare layered static targets and establish the shared compilation contract.
# Target ownership stays in the project directory, including when tests are off.

include(GNUInstallDirs)
find_package(Threads REQUIRED)

set(ARCH_BUILTIN_CUSTOM_NETWORK_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/src/physics/network/custom")
file(REAL_PATH "${ARCH_BUILTIN_CUSTOM_NETWORK_ROOT}"
    ARCH_BUILTIN_CUSTOM_NETWORK_ROOT_REAL)
file(REAL_PATH "${ARCH_CUSTOM_NETWORK_ROOT}"
    ARCH_CUSTOM_NETWORK_ROOT_REAL)
file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}" ARCH_PROJECT_ROOT_REAL)
cmake_path(IS_PREFIX ARCH_PROJECT_ROOT_REAL
    "${ARCH_CUSTOM_NETWORK_ROOT_REAL}" NORMALIZE custom_root_inside_project)
cmake_path(IS_PREFIX ARCH_CUSTOM_NETWORK_ROOT_REAL
    "${ARCH_PROJECT_ROOT_REAL}" NORMALIZE custom_root_contains_project)
cmake_path(IS_PREFIX ARCH_BUILTIN_CUSTOM_NETWORK_ROOT_REAL
    "${ARCH_CUSTOM_NETWORK_ROOT_REAL}" NORMALIZE custom_root_inside_builtin_root)
if(custom_root_contains_project OR
   (custom_root_inside_project AND NOT custom_root_inside_builtin_root))
    message(FATAL_ERROR
        "ARCH_CUSTOM_NETWORK_ROOT must not contain the project and, when it is "
        "inside the source tree, must stay under src/physics/network/custom; "
        "use an external directory for audit builds")
endif()

file(GLOB_RECURSE ARCH_CASE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/simulation/*.cpp")
list(SORT ARCH_CASE_SOURCES)
# An unannotated case keeps its Newtonian registration. Include only the
# reviewed case directories (and their boundary helpers) in an SR-only build.
if(NOT ARCH_HAS_NEWTONIAN)
    list(FILTER ARCH_CASE_SOURCES INCLUDE REGEX "/simulation/(SrWave|BurnGradient|BurnOneZone)/")
elseif(NOT ARCH_HAS_SRHD)
    list(FILTER ARCH_CASE_SOURCES EXCLUDE REGEX "/simulation/SrWave/")
endif()

# Bind reviewed unit evidence to the case source actually compiled. Edits
# invalidate evidence until Core re-audits it; no declarations in user cases.
foreach(case_source IN LISTS ARCH_CASE_SOURCES)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${case_source}")
    file(SHA256 "${case_source}" case_source_sha256)
    set_property(SOURCE "${case_source}" APPEND PROPERTY COMPILE_DEFINITIONS
        ARCH_CASE_SOURCE_SHA256="${case_source_sha256}")
    # Same-directory boundary helpers carry their own digest, kept separate
    # from the case digest so neither literal identity is combined.
    get_filename_component(case_source_name "${case_source}" NAME)
    if(case_source_name STREQUAL "physical_boundary.cpp" OR
       case_source_name STREQUAL "gravity_boundary.cpp")
        file(SHA256 "${case_source}" boundary_source_sha256)
        set_property(SOURCE "${case_source}" APPEND PROPERTY COMPILE_DEFINITIONS
            ARCH_BOUNDARY_SOURCE_SHA256="${boundary_source_sha256}")
    endif()
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/../CustomNetworks.cmake")

set(ARCH_CORE_SOURCES
    src/core/policy/HydroModel.cpp
    src/core/config/CompositionInput.cpp
    src/core/config/ConfigurationIdentity.cpp
    src/core/files/BuildIdentity.cpp
    src/core/files/FileFingerprint.cpp
    src/interface/ProblemGenerator.cpp)

set(ARCH_NUMERICS_SOURCES
    src/numerics/elliptic/CartesianPoisson.cpp
    src/numerics/elliptic/CompositePoisson.cpp
    src/numerics/multigrid/HostMultigrid.cpp
    src/numerics/multigrid/CompositeMultigrid.cpp
    src/numerics/multigrid/CompositeExecution.cpp)

set(ARCH_PHYSICS_SOURCES
    src/physics/eos/eosdispatch.cpp
    src/physics/eos/sources/Tabular3DEOS.cpp
    src/physics/eos/sources/Tabular4DEOS.cpp
    src/physics/eos/sources/TabularBaryonSource.cpp
    src/physics/eos/sources/TabularCompletion.cpp
    src/physics/network/aprox13/NetAprox13.cpp
    src/physics/network/aprox19/NetAprox19.cpp
    src/physics/network/aprox21/NetAprox21.cpp
    src/physics/network/iso7/NetIso7.cpp
    ${ARCH_CUSTOM_NETWORK_SOURCES})

set(ARCH_IO_SOURCES
    src/io/hdf5/HDF5Writer.cpp
    src/io/chk/CheckpointCompatibility.cpp
    src/io/chk/ChkIO.cpp
    src/io/plot/PlotIO.cpp)

# Runtime owns the concrete topology, boundary, and accounting implementations.
# Keep lifecycle consumers independent of the policy-template dispatch archive.
set(ARCH_DRIVER_RUNTIME_SOURCES
    src/driver/runtime/DriverRuntime.cpp
    src/driver/runtime/DriverBoundary.cpp
    src/driver/runtime/DriverBoundaryDiagnostics.cpp
    src/physics/boundary/PhysicalBoundaryHandler.cpp
    src/driver/runtime/DriverRegrid.cpp)

# Model bindings enter this same archive from their selected OBJECT owners.
set(ARCH_DISPATCH_SOURCES
    src/driver/SolverDispatch.cpp
    src/driver/dispatch/ExecutionPreflight.cpp
    src/driver/dispatch/capability/RuntimeProbe.cpp
    src/driver/io/DriverIO.cpp
    src/driver/stages/DriverBackendStartup.cpp)

set(ARCH_API_SOURCES
    src/api/configuration/Configuration.cpp
    src/api/configuration/ParameterMetadata.cpp
    src/api/configuration/PresentationMetadata.cpp
    src/api/inspection/CaseInspection.cpp
    src/api/inspection/CaseUnitEvidence.cpp
    src/api/inspection/Discovery.cpp
    src/api/inspection/ExecutionPreflight.cpp
    src/api/preview/Preview.cpp
    src/api/preview/PreviewCommand.cpp
    src/api/preview/ResourceEstimates.cpp
    src/api/preview/StateSnapshot.cpp
    src/api/resources/WorkerLimits.cpp
    src/api/session/PreviewSession.cpp)

set(ARCH_APPLICATION_SOURCES src/main.cpp)

# Select model-specific implementations before declaring targets, PCHs,
# scheduling, identity and installation. SR-only never instantiates the
# Newtonian driver, flux policies, gravity or time-stepping adapters.
if(NOT ARCH_HAS_NEWTONIAN)
    set(ARCH_NUMERICS_SOURCES "")
    set(ARCH_DRIVER_RUNTIME_SOURCES "")
    set(ARCH_IO_SOURCES src/io/hdf5/HDF5Writer.cpp src/io/chk/CheckpointCompatibility.cpp)
    list(REMOVE_ITEM ARCH_DISPATCH_SOURCES
        src/driver/io/DriverIO.cpp src/driver/stages/DriverBackendStartup.cpp)
endif()
if(ARCH_HAS_SRHD)
    list(APPEND ARCH_NUMERICS_SOURCES src/numerics/srhd/StateAccess.cpp)
    list(APPEND ARCH_DRIVER_RUNTIME_SOURCES
        src/driver/srhd/Host.cpp src/driver/srhd/Executor.cpp
        src/driver/srhd/Step.cpp src/driver/srhd/Regrid.cpp
        src/driver/srhd/Burn.cpp src/driver/srhd/Heat.cpp)
    list(APPEND ARCH_IO_SOURCES src/io/srhd/Publication.cpp src/io/srhd/Checkpoint.cpp)
    list(APPEND ARCH_DISPATCH_SOURCES src/driver/srhd/Evolution.cpp)
endif()
if(ARCH_HAS_SRHD)
    set_property(SOURCE src/core/policy/HydroModel.cpp src/driver/srhd/Evolution.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS
        ARCH_REGISTER_SRHD_CUDA=${ARCH_BUILD_SRHD_CUDA})
endif()
# A build choice must never change the inline definition of a public type.
set_property(SOURCE src/core/policy/HydroModel.cpp src/driver/SolverDispatch.cpp
    src/core/problem/ProblemHelper.cpp src/api/preview/Preview.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS
    ARCH_REGISTER_NEWTONIAN=${ARCH_HAS_NEWTONIAN}
    ARCH_REGISTER_SRHD=${ARCH_HAS_SRHD})

# ==============================================================================
# Shared Strict Floating-Point & Language Contract (Zero Include Directories)
# ==============================================================================
add_library(arch_build_contract INTERFACE)
target_compile_features(arch_build_contract INTERFACE cxx_std_20)
target_compile_definitions(arch_build_contract INTERFACE
    ARCH_CUDA_BUILD_ENABLED=$<BOOL:${ARCH_ENABLE_CUDA}>)
if(WIN32)
    enable_language(RC)
    target_compile_definitions(arch_build_contract INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(arch_build_contract INTERFACE psapi)
    # MSVC's linker embeds .manifest inputs itself. GNU windres instead embeds
    # the same bytes through ARCH.rc; listing both for MSVC duplicates ID 1.
    if(MSVC)
        set(arch_windows_resource_sources "${CMAKE_CURRENT_LIST_DIR}/windows/ARCH.manifest")
    else()
        set(arch_windows_resource_sources
            "${CMAKE_CURRENT_LIST_DIR}/windows/ARCH.rc"
            "${CMAKE_CURRENT_LIST_DIR}/windows/ARCH.manifest")
    endif()
endif()
# One floating-point contract for all users of the shared mathematical headers.
# In particular, reassociation can optimize compensated sums back into naive
# sums.  CUDA host compilation must obey the same contract as ordinary C++;
# these flags change compilation semantics, not the mathematical implementation.
# ARCH validates domains/results explicitly and never consumes libm errno.
# Disable only that side effect; retain finite checks, subnormals, compensation
# and explicit operation order (no fast-math or implicit FMA contraction).
if(MSVC)
    # NVCC uses cl.exe on native Windows. Keep both host languages strict;
    # the device contract below is identical on every supported host.
    target_compile_options(arch_build_contract INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:/fp:strict;/utf-8>
        $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=/fp:strict,/utf-8>)
else()
    target_compile_options(arch_build_contract INTERFACE
        $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-fno-math-errno;-ffp-contract=off>
        $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:-Xcompiler=-fno-fast-math,-fno-math-errno,-ffp-contract=off>)
endif()
target_compile_options(arch_build_contract INTERFACE
    $<$<AND:$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>,$<CONFIG:Debug>>:-Xptxas=-O${ARCH_CUDA_DEBUG_PTXAS_OPT_LEVEL}>
    $<$<COMPILE_LANG_AND_ID:CUDA,NVIDIA>:--fmad=false;--ftz=false;--prec-div=true;--prec-sqrt=true>)
# Global/toolchain fast-math flags can also cause GCC to link crtfastmath.o,
# enabling process-wide FTZ/DAZ even when individual files compiled strictly.
if(NOT MSVC)
    target_link_options(arch_build_contract INTERFACE
        $<$<LINK_LANG_AND_ID:CXX,GNU,Clang,AppleClang>:-fno-fast-math;-fno-math-errno;-ffp-contract=off>
        $<$<LINK_LANG_AND_ID:CUDA,NVIDIA>:$<HOST_LINK:-fno-fast-math;-fno-math-errno;-ffp-contract=off>>)
endif()

# ==============================================================================
# Unidirectional Layered Static Targets
# ==============================================================================
# Run identity has one compiled owner, keeping OS headers out of public headers
# and consumers such as HighFive. It contains no numerical implementation.
add_library(arch_run_identity STATIC src/core/files/RunIdentity.cpp)
target_include_directories(arch_run_identity PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_run_identity PUBLIC arch_build_contract)
if(WIN32)
    target_link_libraries(arch_run_identity PRIVATE bcrypt)
endif()

add_library(arch_core STATIC ${ARCH_CORE_SOURCES})
target_include_directories(arch_core PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_core PUBLIC arch_build_contract arch_run_identity)

# SparseWrap.cpp is the sole translation unit that reads <klu.h>; consumers link
# arch_klu without receiving SuiteSparse headers.
add_library(arch_klu STATIC src/numerics/linalg/SparseWrap.cpp)
target_include_directories(arch_klu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_klu PUBLIC arch_build_contract)

add_library(arch_numerics STATIC ${ARCH_NUMERICS_SOURCES})
target_include_directories(arch_numerics PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_numerics PUBLIC arch_build_contract arch_core arch_klu)

add_library(arch_physics STATIC ${ARCH_PHYSICS_SOURCES})
target_include_directories(arch_physics PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_physics PUBLIC arch_build_contract arch_core arch_numerics)

# This standalone build must not pull in cases, driver, model initialization,
# gravity, diffusion control, or any hydro kernel (including in CUDA builds).
add_custom_target(arch_hydro_common DEPENDS arch_physics)

add_library(arch_io STATIC ${ARCH_IO_SOURCES})
target_include_directories(arch_io PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_io PUBLIC arch_build_contract arch_core arch_numerics arch_physics)

add_library(arch_driver_runtime STATIC ${ARCH_DRIVER_RUNTIME_SOURCES})
target_include_directories(arch_driver_runtime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_driver_runtime PUBLIC arch_build_contract arch_core arch_numerics)

add_library(arch_solver_dispatch STATIC ${ARCH_DISPATCH_SOURCES})
target_include_directories(arch_solver_dispatch PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_solver_dispatch
    PUBLIC arch_build_contract arch_driver_runtime arch_io arch_physics arch_numerics arch_core)

set(ARCH_HYDRO_TARGETS "")
set(ARCH_HYDRO_BINDING_TARGETS "")
set(ARCH_HYDRO_OPENMP_TARGETS "")
set(ARCH_HYDRO_HDF5_TARGETS "")
set(ARCH_HYDRO_DIFFUSION_TARGETS "")
if("NEWTONIAN" IN_LIST ARCH_ENABLED_HYDRO_MODELS)
    include("${CMAKE_CURRENT_LIST_DIR}/Newtonian.cmake")
endif()

if(ARCH_HAS_SRHD)
    include("${CMAKE_CURRENT_LIST_DIR}/Srhd.cmake")
endif()

add_library(arch_api STATIC ${ARCH_API_SOURCES})
target_include_directories(arch_api PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_api
    PUBLIC arch_build_contract arch_solver_dispatch arch_driver_runtime arch_physics arch_core)

# User cases under simulation/ compile exclusively against the public include/
# surface with zero direct visibility into internal src/ directories.
add_library(arch_cases OBJECT ${ARCH_CASE_SOURCES})
target_include_directories(arch_cases PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(arch_cases PRIVATE arch_build_contract)
# Cases include the same inline network IDs and parser as Core through
# UserInterface.h. Supply only the names, never the generated types or the
# private include directory. Empty builds retain their original commands.
if(ARCH_CUSTOM_COUNT GREATER 0)
    target_compile_definitions(arch_cases PRIVATE
        ARCH_CASE_NETWORK_REGISTRY="${ARCH_CUSTOM_REGISTRY_HEADER}")
endif()

add_executable(ARCH ${ARCH_APPLICATION_SOURCES} $<TARGET_OBJECTS:arch_cases>)
target_include_directories(ARCH PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${ARCH_CUSTOM_REGISTRY_DIR}")
if(WIN32)
    # One application entry encoding; numerical and file-format owners are shared.
    target_sources(ARCH PRIVATE ${arch_windows_resource_sources})
    # Node has no Job-object API. This small process primitive serves the same
    # Host runners; it does not link the solver or implement another workflow.
    add_executable(arch_windows_process src/api/resources/WindowsProcess.cpp
        ${arch_windows_resource_sources})
    target_include_directories(arch_windows_process PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(arch_windows_process PRIVATE arch_build_contract advapi32 shell32 ole32 uuid)
    target_compile_definitions(arch_windows_process PRIVATE _WIN32_WINNT=0x0A00)
    target_link_options(arch_windows_process PRIVATE
        $<$<CXX_COMPILER_ID:GNU>:-municode>)
    # Opaque manifest publication stays in Core file primitives, outside the solver.
    add_executable(arch_windows_build_publish src/core/files/WindowsBuildPublish.cpp
        ${arch_windows_resource_sources})
    target_include_directories(arch_windows_build_publish PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(arch_windows_build_publish PRIVATE arch_build_contract ntdll advapi32)
    target_compile_definitions(arch_windows_build_publish PRIVATE _WIN32_WINNT=0x0A00)
    target_link_options(arch_windows_build_publish PRIVATE
        $<$<CXX_COMPILER_ID:GNU>:-municode>)
    install(TARGETS arch_windows_build_publish RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT Runtime)
    install(TARGETS arch_windows_process RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT Runtime)
endif()

# Opt-in provenance for local tooling. This changes link diagnostics only, not
# numerical flags; unsupported linkers fail explicitly instead of claiming coverage.
option(ARCH_EMIT_LINK_DEPENDENCIES "Emit ARCH linker-read dependency file" OFF)
# GNU LTO's plugin normally removes generated linker inputs before tooling can
# fingerprint them. Retention is opt-in; it is not complete dependency evidence.
option(ARCH_RETAIN_LTO_LINK_INPUTS "Retain GNU LTO linker inputs for local provenance" OFF)
if(ARCH_RETAIN_LTO_LINK_INPUTS)
    if(NOT ARCH_EMIT_LINK_DEPENDENCIES OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "LTO input retention requires GNU C++ and ARCH_EMIT_LINK_DEPENDENCIES=ON")
    endif()
    target_link_options(ARCH PRIVATE "LINKER:-plugin-opt=-debug")
endif()
# CMake's stock windres rule declares a Ninja GCC depfile but never emits it.
# Produce actual RC preprocessing dependencies; zero-entry records stay rejected
# by Studio's unchanged Ninja parser. This affects diagnostics, not resource data.
if(WIN32 AND ARCH_EMIT_LINK_DEPENDENCIES AND CMAKE_RC_COMPILER MATCHES "windres(\\.exe)?$")
    set(CMAKE_DEPFILE_FLAGS_RC
        "--preprocessor-arg=-MD --preprocessor-arg=-MF --preprocessor-arg=<DEP_FILE> --preprocessor-arg=-MT --preprocessor-arg=<OBJECT>")
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/windows/ARCH.rc" APPEND PROPERTY
        OBJECT_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/windows/ARCH.manifest")
endif()
if(ARCH_EMIT_LINK_DEPENDENCIES)
    target_link_options(ARCH PRIVATE "LINKER:--dependency-file=ARCH.link.d")
endif()

target_link_libraries(ARCH PRIVATE arch_build_contract arch_api arch_solver_dispatch Threads::Threads)
if(CMAKE_DL_LIBS)
    target_link_libraries(arch_driver_runtime PRIVATE ${CMAKE_DL_LIBS})
    target_link_libraries(arch_solver_dispatch PRIVATE ${CMAKE_DL_LIBS})
endif()

# Keep both existing PCHs. Bindings use Runtime's identical host contract
# without introducing a dependency from Runtime to the dispatch archive.
set(ARCH_DRIVER_COMMON_PCH_HEADERS
    <vector> <string> <memory> <map> <iostream> <cmath>
    <sstream> <stdexcept> <algorithm> <iomanip> <array>
)
foreach(target arch_driver_runtime arch_solver_dispatch)
    target_precompile_headers(${target} PRIVATE ${ARCH_DRIVER_COMMON_PCH_HEADERS})
endforeach()
foreach(target IN LISTS ARCH_HYDRO_BINDING_TARGETS)
    target_precompile_headers(${target} REUSE_FROM arch_driver_runtime)
endforeach()

set_target_properties(ARCH PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ARCH_RUNTIME_OUTPUT_DIRECTORY}")

install(TARGETS ARCH
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    COMPONENT Runtime)

set(ARCH_INSTALL_DATADIR "${CMAKE_INSTALL_DATADIR}/arch")
if(ARCH_HAS_NEWTONIAN)
install(FILES
    simulation/Sod/Sod_beginner.par
    simulation/Sod/Sod.par
    DESTINATION "${ARCH_INSTALL_DATADIR}/simulation/Sod"
    COMPONENT Runtime)
endif()
if(ARCH_HAS_SRHD)
    install(FILES simulation/SrWave/SrWave.par
        DESTINATION "${ARCH_INSTALL_DATADIR}/simulation/SrWave" COMPONENT Runtime)
    install(FILES simulation/BurnGradient/SrBurn.par
        DESTINATION "${ARCH_INSTALL_DATADIR}/simulation/BurnGradient" COMPONENT Runtime)
    if(ARCH_HAS_NEWTONIAN)
        install(FILES simulation/BurnGradient/ModelSwitch.par
            DESTINATION "${ARCH_INSTALL_DATADIR}/simulation/BurnGradient" COMPONENT Runtime)
    endif()
endif()
install(FILES
    EOS_toolkit/tables/helmholtz/helm_table.dat
    DESTINATION "${ARCH_INSTALL_DATADIR}/EOS_toolkit/tables/helmholtz"
    COMPONENT Runtime)
install(FILES
    EOS_toolkit/tables/baryon/eos2.tab
    EOS_toolkit/tables/baryon/eos4.tab
    EOS_toolkit/tables/baryon/LICENSE-CC-BY-4.0.txt
    DESTINATION "${ARCH_INSTALL_DATADIR}/EOS_toolkit/tables/baryon"
    COMPONENT Runtime)
install(FILES
    LICENSE
    THIRD_PARTY_NOTICES.md
    THIRD_PARTY_NOTICES.zh-CN.md
    DESTINATION "${ARCH_INSTALL_DATADIR}"
    COMPONENT Runtime)
install(FILES
    LICENSES/README.md
    LICENSES/AMReX-Astro-Microphysics.txt
    LICENSES/LGPL-2.1.txt
    LICENSES/SuiteSparse-KLU.txt
    DESTINATION "${ARCH_INSTALL_DATADIR}/LICENSES"
    COMPONENT Runtime)
