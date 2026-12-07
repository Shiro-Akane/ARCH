# Collect application sources and establish the shared compilation contract.
# Target ownership stays in the project directory, including when tests are off.

include(GNUInstallDirs)
find_package(Threads REQUIRED)

set(APP_SRC_DIRS
    "src/api"
    "src/core"
    "src/physics"
    "src/numerics"
    "src/io"
    "simulation"
)

set(ARCH_APPLICATION_SOURCES src/main.cpp)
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
foreach(dir IN LISTS APP_SRC_DIRS)
    file(GLOB_RECURSE dir_srcs CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${dir}/*.cpp")
    foreach(candidate_source IN LISTS dir_srcs)
        file(REAL_PATH "${candidate_source}" candidate_source_real)
        cmake_path(IS_PREFIX ARCH_BUILTIN_CUSTOM_NETWORK_ROOT_REAL
            "${candidate_source_real}" NORMALIZE source_in_builtin_custom_root)
        cmake_path(IS_PREFIX ARCH_CUSTOM_NETWORK_ROOT_REAL
            "${candidate_source_real}" NORMALIZE source_in_configured_custom_root)
        if(NOT source_in_builtin_custom_root AND
           NOT source_in_configured_custom_root)
            list(APPEND ARCH_APPLICATION_SOURCES "${candidate_source}")
        endif()
    endforeach()
endforeach()

# Bind reviewed unit evidence to the case source actually compiled. Edits
# invalidate evidence until Core re-audits it; no declarations in user cases.
foreach(case_source IN LISTS ARCH_APPLICATION_SOURCES)
    if(case_source MATCHES "/simulation/.*\\.cpp$")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${case_source}")
        file(SHA256 "${case_source}" case_source_sha256)
        set_property(SOURCE "${case_source}" APPEND PROPERTY COMPILE_DEFINITIONS
            ARCH_CASE_SOURCE_SHA256="${case_source_sha256}")
    endif()
    # Same-directory boundary helpers carry their own digest, kept separate
    # from the case digest so neither literal identity is combined.
    get_filename_component(case_source_name "${case_source}" NAME)
    if(case_source_name STREQUAL "physical_boundary.cpp" OR
       case_source_name STREQUAL "gravity_boundary.cpp")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${case_source}")
        file(SHA256 "${case_source}" boundary_source_sha256)
        set_property(SOURCE "${case_source}" APPEND PROPERTY COMPILE_DEFINITIONS
            ARCH_BOUNDARY_SOURCE_SHA256="${boundary_source_sha256}")
    endif()
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/../CustomNetworks.cmake")

list(FILTER ARCH_APPLICATION_SOURCES EXCLUDE REGEX
    "/src/physics/boundary/PhysicalBoundaryHandler\\.cpp$")

# Runtime owns the concrete topology, boundary, and accounting implementations.
# Keep lifecycle consumers independent of the policy-template dispatch archive.
set(ARCH_DRIVER_RUNTIME_SOURCES
    src/driver/runtime/DriverRuntime.cpp
    src/driver/runtime/TopologyIdentityRegistry.cpp
    src/driver/runtime/DriverBoundary.cpp
    src/driver/runtime/DriverBoundaryDiagnostics.cpp
    src/physics/boundary/PhysicalBoundaryHandler.cpp
    src/driver/runtime/DriverRegrid.cpp)

# Dispatch sources stay in their own static target for template instantiation.
set(DISPATCH_SRC_DIRS
    "src/driver/dispatch/bindings"
    "src/driver/dispatch/capability"
)
# Policy binding and its I/O/gravity adapters consume the shared Runtime owner.
set(ARCH_DISPATCH_SOURCES
    src/driver/SolverDispatch.cpp
    src/driver/dispatch/ExecutionPreflight.cpp
    src/driver/io/DriverIO.cpp
    src/driver/io/DriverDistributedIO.cpp
    src/driver/stages/GravityStage.cpp
    src/amr/elliptic/EllipticMeshAdapter.cpp)
foreach(dir IN LISTS DISPATCH_SRC_DIRS)
    file(GLOB dir_srcs CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${dir}/*.cpp")
    list(APPEND ARCH_DISPATCH_SOURCES ${dir_srcs})
endforeach()
# DiffFunction is a shared Host authority used by both the CPU driver and the
# production CUDA backend. Compile it once as a narrow math leaf rather than
# changing its language or duplicating it in CUDA targets.
list(FILTER ARCH_APPLICATION_SOURCES EXCLUDE REGEX
    "/src/numerics/diffusion/DiffFunction\\.cpp$")
# ==============================================================================
# Target Definition & Properties
# ==============================================================================
# Provider discovery runs after the consumers are declared. Targets that read
# SparseWrap.h consume the selected KLU package's own usage requirements.
add_library(arch_klu INTERFACE)
add_library(arch_build_contract INTERFACE)
target_compile_features(arch_build_contract INTERFACE cxx_std_20)
target_include_directories(arch_build_contract INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/cases
    ${ARCH_CUSTOM_REGISTRY_DIR})
target_compile_definitions(arch_build_contract INTERFACE
    ARCH_CUDA_BUILD_ENABLED=$<BOOL:${ARCH_ENABLE_CUDA}>
    ARCH_MPI_ENABLED=$<BOOL:${ARCH_ENABLE_MPI}>)
if(ARCH_ENABLE_MPI)
    find_package(MPI REQUIRED COMPONENTS CXX)
    target_link_libraries(arch_build_contract INTERFACE MPI::MPI_CXX)
endif()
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
# Run identity has one compiled owner, keeping OS headers out of public headers
# and consumers such as HighFive. It contains no numerical implementation.
list(FILTER ARCH_APPLICATION_SOURCES EXCLUDE REGEX
    "/src/core/files/RunIdentity\\.cpp$")
add_library(arch_run_identity STATIC src/core/files/RunIdentity.cpp)
target_include_directories(arch_run_identity PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(arch_run_identity PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(arch_run_identity PRIVATE bcrypt)
endif()

# Every ARCH target declared below consumes headers whose policy layout depends
# on this generated registry and the build-feature macros populated later.
# Keep one directory-wide contract instead of maintaining a fragile target list.
link_libraries(arch_build_contract)

add_library(arch_diffusion_math STATIC
    src/numerics/diffusion/DiffFunction.cpp)
target_link_libraries(arch_diffusion_math PUBLIC arch_build_contract)

# One compiled owner for domain gravity; also available to policy/lifecycle tests.
set(ARCH_GRAVITY_CPU_SOURCES
    src/numerics/elliptic/CartesianPoisson.cpp src/numerics/elliptic/CompositePoisson.cpp
    src/numerics/multigrid/HostMultigrid.cpp src/numerics/multigrid/CompositeMultigrid.cpp
    src/numerics/multigrid/CompositeExecution.cpp
    src/physics/gravity/GravityBoundary.cpp
    src/physics/gravity/GravityExecution.cpp
    src/physics/gravity/self/GravityWorkspace.cpp src/physics/gravity/self/SelfGravity.cpp
    src/physics/gravity/self/GravityUserBoundary.cpp)
foreach(source IN LISTS ARCH_GRAVITY_CPU_SOURCES)
    list(REMOVE_ITEM ARCH_APPLICATION_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
endforeach()
add_library(arch_gravity_cpu STATIC ${ARCH_GRAVITY_CPU_SOURCES})
target_link_libraries(arch_gravity_cpu PUBLIC arch_build_contract)
add_library(arch_driver_runtime STATIC ${ARCH_DRIVER_RUNTIME_SOURCES})
target_link_libraries(arch_driver_runtime
    PUBLIC arch_build_contract
    PRIVATE arch_diffusion_math)
add_library(arch_solver_dispatch STATIC ${ARCH_DISPATCH_SOURCES})
target_link_libraries(arch_solver_dispatch
    PUBLIC arch_build_contract
    PRIVATE arch_driver_runtime arch_diffusion_math arch_gravity_cpu arch_run_identity arch_klu)

# The Windows Host process entry point is never part of the numerical CLI.
list(FILTER ARCH_APPLICATION_SOURCES EXCLUDE REGEX
    "/src/api/resources/WindowsProcess\\.cpp$")
list(FILTER ARCH_APPLICATION_SOURCES EXCLUDE REGEX
    "/src/core/files/WindowsBuildPublish\\.cpp$")
add_executable(ARCH ${ARCH_APPLICATION_SOURCES})
if(WIN32)
    # One application entry encoding; numerical and file-format owners are shared.
    target_sources(ARCH PRIVATE ${arch_windows_resource_sources})
    # Node has no Job-object API. This small process primitive serves the same
    # Host runners; it does not link the solver or implement another workflow.
    add_executable(arch_windows_process src/api/resources/WindowsProcess.cpp
        ${arch_windows_resource_sources})
    target_link_libraries(arch_windows_process PRIVATE advapi32 shell32 ole32 uuid)
    target_compile_definitions(arch_windows_process PRIVATE _WIN32_WINNT=0x0A00)
    target_link_options(arch_windows_process PRIVATE
        $<$<CXX_COMPILER_ID:GNU>:-municode>)
    # Opaque manifest publication stays in Core file primitives, outside the solver.
    add_executable(arch_windows_build_publish src/core/files/WindowsBuildPublish.cpp
        ${arch_windows_resource_sources})
    target_link_libraries(arch_windows_build_publish PRIVATE ntdll advapi32)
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

target_link_libraries(ARCH PRIVATE arch_solver_dispatch arch_run_identity arch_klu)
target_link_libraries(ARCH PRIVATE Threads::Threads)
if(CMAKE_DL_LIBS)
    target_link_libraries(arch_driver_runtime PRIVATE ${CMAKE_DL_LIBS})
    target_link_libraries(arch_solver_dispatch PRIVATE ${CMAKE_DL_LIBS})
endif()

foreach(target ARCH arch_driver_runtime arch_solver_dispatch)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/cases
        ${ARCH_CUSTOM_REGISTRY_DIR}
    )
endforeach()

# Each owner gets a private PCH with the existing STL/OpenMP header contract.
# Separate PCH ownership avoids reversing Runtime's dependency on dispatch.
set(ARCH_DRIVER_COMMON_PCH_HEADERS
    <vector> <string> <memory> <map> <iostream> <cmath> <omp.h>
    <sstream> <stdexcept> <algorithm> <iomanip> <array>
)
foreach(target arch_driver_runtime arch_solver_dispatch)
    target_precompile_headers(${target} PRIVATE ${ARCH_DRIVER_COMMON_PCH_HEADERS})
endforeach()

# Runtime and dispatch use the same Release optimization and configuration-specific IPO
# as the application. There is no lower-optimization policy matrix override;
# build concurrency, rather than runtime optimization, bounds build memory.

set_target_properties(ARCH PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${ARCH_RUNTIME_OUTPUT_DIRECTORY}")

install(TARGETS ARCH
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    COMPONENT Runtime)

set(ARCH_INSTALL_DATADIR "${CMAKE_INSTALL_DATADIR}/arch")
install(FILES
    simulation/Sod/Sod_beginner.par
    simulation/Sod/Sod.par
    DESTINATION "${ARCH_INSTALL_DATADIR}/simulation/Sod"
    COMPONENT Runtime)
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
