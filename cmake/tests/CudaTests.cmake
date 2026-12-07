# The probe-only executable does not retain the application's direct Windows
# imports. Its fixture loads those same configured DLLs before checking them.
if(WIN32 AND TARGET arch_cuda_sparse_provider)
    target_compile_definitions(arch_runtime_probe_capabilities PRIVATE
        ARCH_TEST_CUDSS_RUNTIME_LIBRARY="${CuDSS_RUNTIME_LIBRARY}"
        ARCH_TEST_CUBLAS_RUNTIME_LIBRARY="${CUDA_cublas_RUNTIME_LIBRARY}"
        ARCH_TEST_CUBLASLT_RUNTIME_LIBRARY="${CUDA_cublasLt_RUNTIME_LIBRARY}")
endif()

# Focused CUDA tests. Included only after the production CUDA targets exist.
# Target-specific language, numerical options and ownership are intentional.

# The burn witness deliberately disables host inlining/vectorization. Express
# that same witness contract in the selected host compiler's own vocabulary.
if(MSVC)
    # /Od also disables the host auto-vectorizer; use documented MSVC switches
    # instead of relying on GNU or undocumented vectorization controls.
    set(arch_cuda_burn_host_options "-Xcompiler=/Od,/Ob0")
    set(arch_cuda_host_language_option "/TP")
else()
    set(arch_cuda_burn_host_options
        "-Xcompiler=-fno-inline,-fno-tree-vectorize,-fno-tree-slp-vectorize")
    set(arch_cuda_host_language_option "-x c++")
endif()

# These helpers change compile properties only: sources, owners, libraries and
# test registration remain visible at their individual declarations.
function(arch_configure_cuda_math_test target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    set(cuda_options --expt-relaxed-constexpr)
    list(APPEND cuda_options ${ARGN})
    target_compile_options(${target} PRIVATE
        "$<$<COMPILE_LANGUAGE:CUDA>:${cuda_options}>")
    set_target_properties(${target} PROPERTIES
        CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON)
endfunction()

# Leaf witnesses inherit host features from their original dependencies.
# Keep their explicit IPO-off contract distinct from the broader math tests.
function(arch_configure_cuda_leaf_test target)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr>)
    set_target_properties(${target} PROPERTIES
        CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON INTERPROCEDURAL_OPTIMIZATION OFF)
endfunction()

function(arch_configure_generated_cuda_test target custom_id)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_options(${target} PRIVATE
        $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr>
        "-include" "${ARCH_CUSTOM_HEADER_${custom_id}}")
    target_compile_definitions(${target} PRIVATE
        ARCH_TEST_NETWORK_TYPE=${ARCH_CUSTOM_TYPE_${custom_id}})
    set_target_properties(${target} PROPERTIES
        CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON INTERPROCEDURAL_OPTIMIZATION OFF)
    if(ARCH_CUDA_HEAVY_JOB_POOL)
        set_property(TARGET ${target} PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
    endif()
endfunction()

# Host staging uses production header kernels and the existing build contract.
if(ARCH_ENABLE_MPI)
    add_executable(arch_cuda_mpi_runtime tests/cuda/amr/test_cuda_mpi_runtime.cpp)
    target_link_libraries(arch_cuda_mpi_runtime PRIVATE
        arch_driver_runtime arch_cuda_backend CUDA::cudart)
    add_test(NAME mpi_cuda_runtime_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS})
    set_tests_properties(mpi_cuda_runtime_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 300 PROCESSORS 2 LABELS "mpi;cuda")
    add_test(NAME mpi_cuda_mixed_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --mixed)
    set_tests_properties(mpi_cuda_mixed_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 300 PROCESSORS 2 LABELS "mpi;cuda")
    add_test(NAME mpi_cuda_flux_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --flux)
    set_tests_properties(mpi_cuda_flux_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 300 PROCESSORS 2 LABELS "mpi;cuda")
    add_test(NAME mpi_cuda_macro_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --macro)
    set_tests_properties(mpi_cuda_macro_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 600 PROCESSORS 2 LABELS "mpi;cuda")
    add_test(NAME mpi_cuda_ownership_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --ownership)
    set_tests_properties(mpi_cuda_ownership_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 600 PROCESSORS 2 LABELS "mpi;cuda")
    add_test(NAME mpi_cuda_regrid_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --regrid)
    set_tests_properties(mpi_cuda_regrid_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 1200 PROCESSORS 2 LABELS "mpi;cuda")
    foreach(ranks IN ITEMS 2 4)
        add_test(NAME mpi_cuda_root_startup_${ranks}
            COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${ranks}
                ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS} --root)
        set_tests_properties(mpi_cuda_root_startup_${ranks} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 1800 PROCESSORS ${ranks} LABELS "mpi;cuda"
            ENVIRONMENT "OMP_NUM_THREADS=1;OMP_DYNAMIC=FALSE")
        foreach(dimension IN ITEMS 1 2)
            add_test(NAME mpi_cuda_root_depth_d${dimension}_${ranks}
                COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${ranks}
                    ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS}
                    --root-depth ${dimension} 3)
            set_tests_properties(mpi_cuda_root_depth_d${dimension}_${ranks} PROPERTIES
                SKIP_RETURN_CODE 77 TIMEOUT 2400 PROCESSORS ${ranks} LABELS "mpi;cuda"
                ENVIRONMENT "OMP_NUM_THREADS=1;OMP_DYNAMIC=FALSE")
        endforeach()
        # Debug 3-D layouts are long enough that one 18-layout group can
        # exceed the watchdog. Keep every layout and its numerical checks,
        # but give each invocation its own result and existing timeout.
        foreach(method IN ITEMS 0 1 2)
            foreach(species IN ITEMS 1 4 37)
                foreach(periodic IN ITEMS 0 1)
                    set(test_name mpi_cuda_root_depth_d3_${ranks}_m${method}_n${species}_p${periodic})
                    add_test(NAME ${test_name}
                        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${ranks}
                            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS}
                            --root-depth-case 3 3 ${method} ${species} ${periodic})
                    set_tests_properties(${test_name} PROPERTIES
                        SKIP_RETURN_CODE 77 TIMEOUT 14400 PROCESSORS ${ranks} LABELS "mpi;cuda"
                        ENVIRONMENT "OMP_NUM_THREADS=1;OMP_DYNAMIC=FALSE")
                endforeach()
            endforeach()
        endforeach()
        add_test(NAME mpi_cuda_checkpoint_${ranks}
            COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} ${ranks}
                ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_runtime> ${MPIEXEC_POSTFLAGS}
                --io "${CMAKE_CURRENT_BINARY_DIR}/Testing/cuda-checkpoint-r${ranks}")
        set_tests_properties(mpi_cuda_checkpoint_${ranks} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT 1800 PROCESSORS ${ranks} LABELS "mpi;cuda;io"
            ENVIRONMENT "OMP_NUM_THREADS=1;OMP_DYNAMIC=FALSE")
    endforeach()
    add_executable(arch_cuda_mpi_staging
        tests/cuda/amr/test_cuda_mpi_staging.cu
        tests/cuda/amr/CudaMpiStagingPlan.cpp)
    arch_configure_cuda_math_test(arch_cuda_mpi_staging)
    target_link_libraries(arch_cuda_mpi_staging PRIVATE arch_build_contract CUDA::cudart)
    add_test(NAME mpi_cuda_staging_2
        COMMAND ${MPIEXEC_EXECUTABLE} ${MPIEXEC_NUMPROC_FLAG} 2
            ${MPIEXEC_PREFLAGS} $<TARGET_FILE:arch_cuda_mpi_staging> ${MPIEXEC_POSTFLAGS})
    set_tests_properties(mpi_cuda_staging_2 PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 180 PROCESSORS 2 LABELS "mpi;cuda")
    if(ARCH_CUDA_HEAVY_JOB_POOL)
        foreach(target IN ITEMS arch_cuda_mpi_runtime arch_cuda_mpi_staging)
            set_property(TARGET ${target} PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
            set_property(TARGET ${target} PROPERTY JOB_POOL_LINK ${ARCH_CUDA_HEAVY_JOB_POOL})
        endforeach()
    endif()
endif()

# Generated-network mathematical and trajectory witnesses.
foreach(custom_id IN LISTS ARCH_CUSTOM_CUDA_IDS)
    set(custom_test "arch_cuda_generated_math_${custom_id}")
    add_executable(${custom_test} tests/cuda/generated/test_generated_network_math.cu)
    arch_configure_generated_cuda_test(${custom_test} "${custom_id}")
    target_link_libraries(${custom_test} PRIVATE CUDA::cudart)
    add_test(NAME cuda_generated_math_${custom_id} COMMAND ${custom_test})
    set_tests_properties(cuda_generated_math_${custom_id} PROPERTIES SKIP_RETURN_CODE 77)
    if(ARCH_CUSTOM_EQUATIONS_${custom_id} GREATER 31
       AND ARCH_ENABLE_KLU AND TARGET arch_cuda_sparse_provider)
        # Real generated trajectories through the production sparse owner.
        # State/duration/composition are validation inputs, never network-ID
        # dependent defaults or a substitute manufactured matrix.
        set(sparse_test "arch_cuda_generated_sparse_burn_${custom_id}")
        add_executable(${sparse_test}
            tests/cuda/generated/test_generated_sparse_burn.cpp
            tests/cuda/generated/test_generated_sparse_burn_factory.cu)
        arch_configure_generated_cuda_test(${sparse_test} "${custom_id}")
        target_link_libraries(${sparse_test} PRIVATE arch_klu arch_cuda_sparse_provider)
    endif()
    if(ARCH_CUSTOM_AUXILIARY_${custom_id} EQUAL 1
       AND ARCH_CUSTOM_EQUATIONS_${custom_id} LESS_EQUAL 31)
        # These controls require explicit physical state arguments supplied
        # by the module's validation recipe, not arbitrary universal CTest
        # defaults for every possible user-generated reaction network.
        foreach(weak_control trajectory factory)
            set(weak_test "arch_cuda_generated_weak_${weak_control}_${custom_id}")
            add_executable(${weak_test}
                "tests/cuda/generated/test_generated_weak_${weak_control}.cu")
            arch_configure_generated_cuda_test(${weak_test} "${custom_id}")
            target_link_libraries(${weak_test} PRIVATE arch_build_contract CUDA::cudart)
            if(weak_control STREQUAL "trajectory")
                # Consume table owners through their canonical archive;
                # do not publish the same OBJECT ownership in a second target.
                target_link_libraries(${weak_test} PRIVATE arch_cuda_backend)
                target_compile_definitions(${weak_test} PRIVATE ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
            endif()
            if(weak_control STREQUAL "factory" AND TARGET arch_cuda_sparse_provider)
                target_link_libraries(${weak_test} PRIVATE arch_cuda_sparse_provider)
            endif()
        endforeach()
    endif()
endforeach()

# Backend resource ownership, AMR transactions and geometric leaves.
add_executable(arch_cuda_floating_point_bits tests/cuda/numerics/test_floating_point_bits.cu)
arch_configure_cuda_math_test(arch_cuda_floating_point_bits)
target_link_libraries(arch_cuda_floating_point_bits PRIVATE arch_build_contract CUDA::cudart)
add_test(NAME cuda_math_classification COMMAND arch_cuda_floating_point_bits classification)
add_test(NAME cuda_fixed_array_fill COMMAND arch_cuda_floating_point_bits fill)
set_tests_properties(cuda_math_classification cuda_fixed_array_fill PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_conservative_acceptance
    tests/cuda/numerics/test_conservative_acceptance.cu)
target_link_libraries(arch_cuda_conservative_acceptance PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_conservative_acceptance)
add_test(NAME cuda_conservative_acceptance COMMAND arch_cuda_conservative_acceptance)

add_executable(arch_cuda_ppm_limiter tests/cuda/numerics/test_ppm_limiter.cu)
target_link_libraries(arch_cuda_ppm_limiter PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_ppm_limiter)
add_test(NAME cuda_ppm_limiter_math COMMAND arch_cuda_ppm_limiter)

add_executable(arch_cuda_flux_limiter tests/cuda/numerics/test_flux_limiter.cu)
target_link_libraries(arch_cuda_flux_limiter PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_flux_limiter)
add_test(NAME cuda_flux_limiter COMMAND arch_cuda_flux_limiter)

add_executable(arch_cuda_regrid_transaction tests/cuda/amr/test_cuda_regrid_transaction.cpp)
target_include_directories(arch_cuda_regrid_transaction PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
# BCHandler now has one compiled owner shared with the production driver.
target_link_libraries(arch_cuda_regrid_transaction PRIVATE
    arch_cuda_backend arch_solver_dispatch CUDA::cudart)
add_test(NAME cuda_regrid_transaction COMMAND arch_cuda_regrid_transaction)
set_tests_properties(cuda_regrid_transaction PROPERTIES SKIP_RETURN_CODE 77)
# Exercise the same setup kernel owned by the production backend without
# compiling its unrelated hydro/burn instantiation matrix.
add_executable(arch_cuda_grid_metrics_cache
    tests/cuda/grid/test_grid_metrics_cache.cu
    $<TARGET_OBJECTS:arch_cuda_backend_grid_metrics>)
target_link_libraries(arch_cuda_grid_metrics_cache PRIVATE
    arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_grid_metrics_cache)
if(ARCH_CUDA_HEAVY_JOB_POOL)
    set_property(TARGET arch_cuda_grid_metrics_cache PROPERTY
        JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
    set_property(TARGET arch_cuda_grid_metrics_cache PROPERTY
        JOB_POOL_LINK ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
add_test(NAME cuda_grid_metrics_cache COMMAND arch_cuda_grid_metrics_cache)
set_tests_properties(cuda_grid_metrics_cache PROPERTIES SKIP_RETURN_CODE 77)
if(TARGET arch_cuda_sparse_provider)
    add_executable(arch_cuda_sparse_burn_factory tests/cuda/microphysics/linalg/test_cuda_sparse_burn_factory.cpp)
    target_link_libraries(arch_cuda_sparse_burn_factory PRIVATE arch_klu arch_cuda_backend CUDA::cudart)
    add_test(NAME cuda_sparse_burn_factory COMMAND arch_cuda_sparse_burn_factory)
    set_tests_properties(cuda_sparse_burn_factory PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(arch_cuda_sparse_be_nr_batch tests/cuda/microphysics/linalg/test_sparse_be_nr_batch.cu)
    target_link_libraries(arch_cuda_sparse_be_nr_batch PRIVATE arch_cuda_sparse_provider)
    arch_configure_cuda_leaf_test(arch_cuda_sparse_be_nr_batch)
    add_test(NAME cuda_sparse_be_nr_batch COMMAND arch_cuda_sparse_be_nr_batch)
    set_tests_properties(cuda_sparse_be_nr_batch PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(arch_cuda_cudss_sparse_solver tests/cuda/microphysics/linalg/test_cudss_sparse_solver.cpp)
    target_link_libraries(arch_cuda_cudss_sparse_solver PRIVATE arch_cuda_sparse_provider)
    add_test(NAME cuda_cudss_sparse_solver COMMAND arch_cuda_cudss_sparse_solver)
    set_tests_properties(cuda_cudss_sparse_solver PROPERTIES SKIP_RETURN_CODE 77)

endif()
# Shared dense/ODE EOS recovery must run in ordinary CUDA builds too.
# The existing sparse-provider checks join the same entry when cuDSS is present.
add_executable(arch_cuda_burn_eos_failure tests/cuda/microphysics/burn/test_burn_eos_failure.cu)
target_link_libraries(arch_cuda_burn_eos_failure PRIVATE arch_cuda_backend)
if(TARGET arch_cuda_sparse_provider)
    target_link_libraries(arch_cuda_burn_eos_failure PRIVATE arch_cuda_sparse_provider)
    target_compile_definitions(arch_cuda_burn_eos_failure PRIVATE ARCH_TEST_CUDSS=1)
endif()
arch_configure_cuda_leaf_test(arch_cuda_burn_eos_failure)
if(ARCH_CUDA_HEAVY_JOB_POOL)
    set_property(TARGET arch_cuda_burn_eos_failure PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
add_test(NAME cuda_burn_eos_failure COMMAND arch_cuda_burn_eos_failure)
set_tests_properties(cuda_burn_eos_failure PROPERTIES SKIP_RETURN_CODE 77)
if(ARCH_REQUIRE_CUDSS)
    set(arch_cudss_checks cuda_cudss_sparse_solver cuda_sparse_burn_factory
        cuda_sparse_be_nr_batch cuda_burn_eos_failure)
    # Qualification requires a real GPU pass: code 77 is a failure here.
    set_property(TEST ${arch_cudss_checks} PROPERTY SKIP_RETURN_CODE)
    add_custom_target(arch-check-cudss
        COMMAND "${CMAKE_CTEST_COMMAND}" --test-dir "${CMAKE_BINARY_DIR}"
            --output-on-failure --no-tests=error -C "$<CONFIG>"
            -R "^(cuda_cudss_sparse_solver|cuda_sparse_burn_factory|cuda_sparse_be_nr_batch|cuda_burn_eos_failure)$"
        DEPENDS arch_cuda_cudss_sparse_solver arch_cuda_sparse_burn_factory
            arch_cuda_sparse_be_nr_batch arch_cuda_burn_eos_failure
        USES_TERMINAL VERBATIM)
endif()
add_executable(arch_cuda_regrid_migration
    tests/cuda/amr/test_cuda_regrid_migration.cu
    $<TARGET_OBJECTS:arch_cuda_backend_amr_migration>)
target_link_libraries(arch_cuda_regrid_migration PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_regrid_migration)
add_test(NAME cuda_regrid_migration COMMAND arch_cuda_regrid_migration)
set_tests_properties(cuda_regrid_migration PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_curvilinear_geometry_smoke
    tests/cuda/grid/test_curvilinear_geometry_smoke.cu)
target_link_libraries(arch_cuda_curvilinear_geometry_smoke PRIVATE
    arch_build_contract CUDA::cudart arch_diffusion_math)
arch_configure_cuda_leaf_test(arch_cuda_curvilinear_geometry_smoke)
add_test(NAME cuda_curvilinear_geometry_smoke COMMAND arch_cuda_curvilinear_geometry_smoke)
set_tests_properties(cuda_curvilinear_geometry_smoke PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_hydro_eos_failure tests/cuda/hydro/test_hydro_eos_failure.cu)
target_link_libraries(arch_cuda_hydro_eos_failure PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_hydro_eos_failure)
if(ARCH_CUDA_HEAVY_JOB_POOL)
    set_property(TARGET arch_cuda_hydro_eos_failure PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
add_test(NAME cuda_hydro_eos_failure COMMAND arch_cuda_hydro_eos_failure)
set_tests_properties(cuda_hydro_eos_failure PROPERTIES SKIP_RETURN_CODE 77)
# Host-only registry execution compiled by NVCC: catches closure-lowering
# regressions without instantiating the full Hydro numerical route matrix.
add_executable(arch_cuda_hydro_dispatch tests/cuda/hydro/test_hydro_dispatch.cu)
target_link_libraries(arch_cuda_hydro_dispatch PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_hydro_dispatch)
if(ARCH_CUDA_HEAVY_JOB_POOL)
    set_property(TARGET arch_cuda_hydro_dispatch PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
    set_property(TARGET arch_cuda_hydro_dispatch PROPERTY JOB_POOL_LINK ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
add_test(NAME cuda_hydro_dispatch COMMAND arch_cuda_hydro_dispatch)
# A test-only kernel archive extends the existing AMR witness. Production
# indicator OBJECT ownership and the CTest entrypoint remain unchanged.
add_library(arch_cuda_jeans_witness STATIC tests/cuda/amr/test_jeans_resolution.cu)
target_link_libraries(arch_cuda_jeans_witness PRIVATE arch_build_contract CUDA::cudart)
arch_configure_cuda_leaf_test(arch_cuda_jeans_witness)
if(ARCH_CUDA_HEAVY_JOB_POOL)
    set_property(TARGET arch_cuda_jeans_witness PROPERTY
        JOB_POOL_COMPILE ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
add_executable(arch_cuda_refinement_indicators
    tests/cuda/amr/test_refinement_indicators.cpp
    $<TARGET_OBJECTS:arch_cuda_backend_amr_indicators>)
target_link_libraries(arch_cuda_refinement_indicators PRIVATE
    arch_cuda_jeans_witness arch_build_contract CUDA::cudart)
add_test(NAME cuda_refinement_indicators COMMAND arch_cuda_refinement_indicators)
set_tests_properties(cuda_refinement_indicators PROPERTIES SKIP_RETURN_CODE 77)

# These mathematical regressions use the same build contract as production
# without requiring the complete template-heavy backend archive.
add_executable(arch_cuda_compensated_sum tests/cuda/numerics/test_compensated_sum.cu)
target_compile_features(arch_cuda_compensated_sum PRIVATE cxx_std_20)
arch_configure_cuda_leaf_test(arch_cuda_compensated_sum)
add_test(NAME cuda_compensated_sum COMMAND arch_cuda_compensated_sum)
set_tests_properties(cuda_compensated_sum PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_amr_composition
    tests/cuda/amr/test_cuda_amr_composition.cu)
target_compile_features(arch_cuda_amr_composition PRIVATE cxx_std_20)
arch_configure_cuda_leaf_test(arch_cuda_amr_composition)
target_link_libraries(arch_cuda_amr_composition PRIVATE CUDA::cudart)
add_test(NAME cuda_amr_composition COMMAND arch_cuda_amr_composition)
set_tests_properties(cuda_amr_composition PROPERTIES SKIP_RETURN_CODE 77)

# Mathematical policy witnesses and immutable EOS resource owners.
add_executable(arch_cuda_compile_probe tests/cuda/runtime/test_cuda_compile_probe.cu)
arch_configure_cuda_math_test(arch_cuda_compile_probe)
add_executable(arch_cuda_eos_host_device_parity
    tests/cuda/microphysics/eos/test_eos_host_device_parity.cu)
arch_configure_cuda_math_test(arch_cuda_eos_host_device_parity)
target_compile_definitions(arch_cuda_eos_host_device_parity PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(arch_cuda_eos_host_device_parity PRIVATE
    arch_cuda_backend)
add_executable(arch_cuda_tabular_free_energy_owner
    tests/cuda/microphysics/eos/test_tabular_free_energy_owner.cu)
arch_configure_cuda_math_test(arch_cuda_tabular_free_energy_owner)
target_link_libraries(arch_cuda_tabular_free_energy_owner PRIVATE
    arch_cuda_backend)
add_executable(arch_cuda_network_nse_device
    tests/cuda/microphysics/network/test_network_nse_device.cu)
arch_configure_cuda_math_test(arch_cuda_network_nse_device)
add_executable(arch_cuda_generated_nse tests/cuda/generated/test_generated_nse_device.cu)
arch_configure_cuda_math_test(arch_cuda_generated_nse)
target_link_libraries(arch_cuda_generated_nse PRIVATE arch_build_contract CUDA::cudart)
add_test(NAME generated_nse_device COMMAND arch_cuda_generated_nse)
add_executable(arch_cuda_native_tabular
    tests/cuda/microphysics/eos/test_native_tabular_owner.cu
    src/core/files/FileFingerprint.cpp
    src/physics/eos/sources/Tabular3DEOS.cpp
    src/physics/eos/eosdispatch.cpp
    src/physics/eos/sources/TabularBaryonSource.cpp
    src/physics/eos/sources/TabularCompletion.cpp
    src/cuda/microphysics/eos/owners/tabular3_eos_device_owner.cpp
    src/cuda/microphysics/eos/device_eos_owner_utils.cpp
    src/cuda/microphysics/network/device_species_owner.cpp)
arch_configure_cuda_math_test(arch_cuda_native_tabular)
target_include_directories(arch_cuda_native_tabular PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(arch_cuda_native_tabular PRIVATE
    arch_build_contract CUDA::cudart)
# HDF5/HighFive are attached by Dependencies.cmake after provider discovery.
add_test(NAME native_tabular_device COMMAND arch_cuda_native_tabular
    "${CMAKE_CURRENT_BINARY_DIR}/native-tabular-device-data")
add_executable(arch_cuda_tabular_completion
    tests/cuda/microphysics/eos/test_tabular_completion_device.cu
    src/core/files/FileFingerprint.cpp src/physics/eos/eosdispatch.cpp
    src/physics/eos/sources/Tabular3DEOS.cpp src/physics/eos/sources/Tabular4DEOS.cpp
    src/physics/eos/sources/TabularBaryonSource.cpp src/physics/eos/sources/TabularCompletion.cpp
    src/cuda/microphysics/eos/owners/tabular3_eos_device_owner.cpp
    src/cuda/microphysics/eos/owners/tabular4_eos_device_owner.cpp
    src/cuda/microphysics/eos/device_eos_owner_utils.cpp
    src/cuda/microphysics/network/device_species_owner.cpp)
arch_configure_cuda_math_test(arch_cuda_tabular_completion)
target_include_directories(arch_cuda_tabular_completion PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(arch_cuda_tabular_completion PRIVATE arch_build_contract CUDA::cudart)
add_test(NAME tabular_completion_device COMMAND arch_cuda_tabular_completion
    "${CMAKE_CURRENT_SOURCE_DIR}/EOS_toolkit/tables/helmholtz/helm_table.dat"
    "${CMAKE_CURRENT_BINARY_DIR}/component-completion-test-data/partial-3d-00.h5"
    "${CMAKE_CURRENT_BINARY_DIR}/component-completion-test-data/partial-4d-00.h5")
set_tests_properties(tabular_completion_device PROPERTIES
    FIXTURES_REQUIRED tabular_completion_tables)
add_executable(arch_cuda_hydro_leaf_parity
    tests/cuda/hydro/test_hydro_leaf_parity.cu)
arch_configure_cuda_math_test(arch_cuda_hydro_leaf_parity)
target_link_libraries(arch_cuda_hydro_leaf_parity PRIVATE
    arch_build_contract)
add_executable(arch_cuda_reduction_contract
    tests/cuda/runtime/test_cuda_reduction_contract.cu)
arch_configure_cuda_math_test(arch_cuda_reduction_contract)
target_link_libraries(arch_cuda_reduction_contract PRIVATE arch_cuda_gravity_execution arch_gravity_cpu)
add_executable(arch_cuda_burn_policy_parity
    tests/cuda/microphysics/burn/test_burn_policy_parity.cu
    src/core/files/FileFingerprint.cpp)
arch_configure_cuda_math_test(arch_cuda_burn_policy_parity
    "${arch_cuda_burn_host_options}")
target_compile_definitions(arch_cuda_burn_policy_parity PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
# This mathematical policy witness instantiates the shared headers and
# needs only the production immutable Helmholtz resource owners. Reuse
# their actual objects without requiring the unrelated runtime/Hydro
# matrix or compiling a second copy of any owner implementation.
target_link_libraries(arch_cuda_burn_policy_parity PRIVATE
    arch_klu arch_cuda_backend_eos_helm
    arch_cuda_backend_eos_species
    arch_cuda_backend_eos_utils
    arch_build_contract CUDA::cudart)
add_executable(arch_cuda_burn_controller_parity
    tests/cuda/microphysics/burn/test_burn_controller_parity.cu
    src/core/config/CompositionInput.cpp)
arch_configure_cuda_math_test(arch_cuda_burn_controller_parity)
target_include_directories(arch_cuda_burn_controller_parity PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/simulation")
target_compile_definitions(arch_cuda_burn_controller_parity PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(arch_cuda_burn_controller_parity PRIVATE
    arch_klu arch_cuda_backend_eos_helm arch_cuda_backend_eos_species
    arch_cuda_backend_eos_utils arch_build_contract CUDA::cudart)
add_test(NAME burn_controller_parity COMMAND arch_cuda_burn_controller_parity)
set_tests_properties(burn_controller_parity PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_network_derivative tests/cuda/microphysics/network/test_network_derivative.cu)
arch_configure_cuda_math_test(arch_cuda_network_derivative)
target_link_libraries(arch_cuda_network_derivative PRIVATE arch_build_contract CUDA::cudart)
add_test(NAME cuda_network_derivative COMMAND arch_cuda_network_derivative)
set_tests_properties(cuda_network_derivative PROPERTIES SKIP_RETURN_CODE 77)
add_executable(arch_cuda_burn_thermal_math tests/cuda/microphysics/burn/test_burn_thermal_math.cu)
arch_configure_cuda_math_test(arch_cuda_burn_thermal_math)
target_link_libraries(arch_cuda_burn_thermal_math PRIVATE arch_build_contract CUDA::cudart)
add_test(NAME cuda_burn_thermal_math COMMAND arch_cuda_burn_thermal_math)
set_tests_properties(cuda_burn_thermal_math PROPERTIES SKIP_RETURN_CODE 77)

# Host scheduler witnesses reuse the production backend; these .cu files stay C++.
add_executable(arch_cuda_hydro_block
    tests/cuda/hydro/test_cuda_hydro_block.cu)
# This is a Host scheduler/controller witness linked to the one
# production CUDA backend.  It intentionally owns no device code, so
# compile the .cu-named focused fixture as ordinary C++ and keep all
# kernels in arch_cuda_backend.
set_source_files_properties(tests/cuda/hydro/test_cuda_hydro_block.cu
    PROPERTIES
        LANGUAGE CXX
        COMPILE_FLAGS "${arch_cuda_host_language_option}")
arch_configure_cuda_math_test(arch_cuda_hydro_block)
target_compile_definitions(arch_cuda_hydro_block PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(arch_cuda_hydro_block PRIVATE
    arch_klu arch_cuda_backend arch_solver_dispatch CUDA::cudart)
add_executable(arch_cuda_multiblock_hydro
    tests/cuda/hydro/test_cuda_multiblock_hydro.cu)
set_source_files_properties(tests/cuda/hydro/test_cuda_multiblock_hydro.cu
    PROPERTIES LANGUAGE CXX COMPILE_FLAGS "${arch_cuda_host_language_option}")
target_compile_features(arch_cuda_multiblock_hydro PRIVATE cxx_std_20)
target_include_directories(arch_cuda_multiblock_hydro PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
set_target_properties(arch_cuda_multiblock_hydro PROPERTIES
    CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON)
target_link_libraries(arch_cuda_multiblock_hydro PRIVATE
    arch_cuda_backend arch_solver_dispatch arch_driver_runtime CUDA::cudart)
target_compile_definitions(arch_cuda_multiblock_hydro PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_executable(arch_cuda_multiblock_diffusion
    tests/cuda/numerics/test_cuda_multiblock_diffusion.cu)
set_source_files_properties(tests/cuda/numerics/test_cuda_multiblock_diffusion.cu
    PROPERTIES LANGUAGE CXX COMPILE_FLAGS "${arch_cuda_host_language_option}")
target_compile_features(arch_cuda_multiblock_diffusion PRIVATE cxx_std_20)
target_include_directories(arch_cuda_multiblock_diffusion PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_cuda_multiblock_diffusion PRIVATE
    arch_cuda_backend arch_solver_dispatch)
add_executable(arch_cuda_multiblock_burn
    tests/cuda/microphysics/burn/test_cuda_multiblock_burn.cu)
set_source_files_properties(tests/cuda/microphysics/burn/test_cuda_multiblock_burn.cu
    PROPERTIES LANGUAGE CXX COMPILE_FLAGS "${arch_cuda_host_language_option}")
target_compile_features(arch_cuda_multiblock_burn PRIVATE cxx_std_20)
target_include_directories(arch_cuda_multiblock_burn PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(arch_cuda_multiblock_burn PRIVATE
    ARCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(arch_cuda_multiblock_burn PRIVATE
    arch_klu arch_cuda_backend arch_solver_dispatch arch_driver_runtime)
add_executable(arch_cuda_store_lifecycle
    tests/cuda/runtime/test_cuda_store_lifecycle.cpp)
target_compile_features(arch_cuda_store_lifecycle PRIVATE cxx_std_20)
target_include_directories(arch_cuda_store_lifecycle PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_cuda_store_lifecycle PRIVATE
    arch_cuda_backend arch_solver_dispatch CUDA::cudart)
add_executable(arch_cuda_amr_exchange
    tests/cuda/amr/test_cuda_amr_exchange.cpp)
target_compile_features(arch_cuda_amr_exchange PRIVATE cxx_std_20)
target_include_directories(arch_cuda_amr_exchange PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_cuda_amr_exchange PRIVATE
    arch_cuda_backend arch_solver_dispatch CUDA::cudart)
add_executable(arch_cuda_diffusion_rkl_parity
    tests/cuda/numerics/test_diffusion_rkl_parity.cu
    tests/cuda/numerics/test_diffusion_rkl_tabular.cu)
arch_configure_cuda_math_test(arch_cuda_diffusion_rkl_parity)
target_link_libraries(arch_cuda_diffusion_rkl_parity PRIVATE
    arch_cuda_backend)
add_executable(arch_cuda_boundary_plan_parity
    tests/cuda/grid/test_boundary_plan_parity.cu)
arch_configure_cuda_math_test(arch_cuda_boundary_plan_parity)
add_executable(arch_cuda_policy_resolution
    tests/cuda/runtime/test_cuda_policy_resolution.cu)
arch_configure_cuda_math_test(arch_cuda_policy_resolution)
target_link_libraries(arch_cuda_policy_resolution PRIVATE arch_klu)
# Bound test compiler/linker concurrency independently of registration below.
if(ARCH_CUDA_HEAVY_JOB_POOL)
    # Focused CUDA validation is outside the production ARCH target,
    # but a default test build may schedule it at the same time.  Use
    # the same bounded lane for every CUDA-facing test compiler and
    # linker.  In testing builds ARCH joins that lane as well, avoiding
    # an ordinary application compile alongside a multi-GiB NVCC edge.
    foreach(target IN ITEMS
            arch_burn_mainline_reference
            arch_cuda_compensated_sum
            arch_cuda_amr_composition
            arch_cuda_compile_probe
            arch_cuda_eos_host_device_parity
            arch_cuda_tabular_free_energy_owner
            arch_cuda_network_nse_device
            arch_cuda_generated_nse
            arch_cuda_native_tabular
            arch_cuda_tabular_completion
            arch_cuda_hydro_leaf_parity
            arch_cuda_reduction_contract
            arch_cuda_burn_policy_parity
            arch_cuda_burn_controller_parity
            arch_cuda_network_derivative
            arch_cuda_burn_thermal_math
            arch_cuda_hydro_block
            arch_cuda_multiblock_hydro
            arch_cuda_multiblock_diffusion
            arch_cuda_multiblock_burn
            arch_cuda_store_lifecycle
            arch_cuda_amr_exchange
            arch_cuda_diffusion_rkl_parity
            arch_cuda_boundary_plan_parity
            arch_cuda_policy_resolution)
        set_property(TARGET ${target} PROPERTY JOB_POOL_COMPILE
            ${ARCH_CUDA_HEAVY_JOB_POOL})
        set_property(TARGET ${target} PROPERTY JOB_POOL_LINK
            ${ARCH_CUDA_HEAVY_JOB_POOL})
    endforeach()
    set_property(TARGET ARCH PROPERTY JOB_POOL_COMPILE
        ${ARCH_CUDA_HEAVY_JOB_POOL})
    set_property(TARGET ARCH PROPERTY JOB_POOL_LINK
        ${ARCH_CUDA_HEAVY_JOB_POOL})
endif()
# Runtime gates preserve their registration order and explicit prerequisites.
add_test(NAME cuda_compile_probe COMMAND arch_cuda_compile_probe)
add_test(NAME hydro_leaf_parity COMMAND arch_cuda_hydro_leaf_parity)
add_test(NAME eos_host_device_parity COMMAND arch_cuda_eos_host_device_parity)
add_test(NAME tabular_free_energy_owner
    COMMAND arch_cuda_tabular_free_energy_owner)
set_tests_properties(tabular_free_energy_owner PROPERTIES
    SKIP_RETURN_CODE 77)
add_test(NAME network_nse_device COMMAND arch_cuda_network_nse_device)
add_test(NAME burn_policy_parity_helpers
    COMMAND arch_cuda_burn_policy_parity helpers)
add_test(NAME diffusion_rkl_parity
    COMMAND arch_cuda_diffusion_rkl_parity)
add_test(NAME boundary_plan_parity
    COMMAND arch_cuda_boundary_plan_parity)
add_test(NAME cuda_policy_resolution
    COMMAND arch_cuda_policy_resolution)
add_test(NAME cuda_reduction_contract
    COMMAND arch_cuda_reduction_contract)
# This is the first real-device gate: the default witness allocates a
# CUDA backend, transfers state, launches Hydro and RKL kernels, and
# materializes the result.  Keep the result validator below out of
# CTest because it requires explicit trace/checkpoint inputs.
add_test(NAME cuda_single_level_smoke COMMAND arch_cuda_hydro_block)
add_test(NAME cuda_multiblock_hydro
    COMMAND arch_cuda_multiblock_hydro)
add_test(NAME cuda_multiblock_diffusion
    COMMAND arch_cuda_multiblock_diffusion)
add_test(NAME cuda_multiblock_burn
    COMMAND arch_cuda_multiblock_burn)
# Production batch boundaries: compare every stored bit with the scalar API.
# The wider species case must serialize its shared global scratch, not alias it.
foreach(blocks IN ITEMS 3 1024 1025)
    foreach(module IN ITEMS burn diffusion)
        add_test(NAME "cuda_multiblock_${module}_b${blocks}"
            COMMAND "arch_cuda_multiblock_${module}" "${blocks}")
        set_tests_properties("cuda_multiblock_${module}_b${blocks}" PROPERTIES
            LABELS "cuda;microphysics;batch-boundary" RUN_SERIAL TRUE TIMEOUT 600)
    endforeach()
endforeach()
add_test(NAME cuda_multiblock_diffusion_global_species
    COMMAND arch_cuda_multiblock_diffusion 3 33)
set_tests_properties(cuda_multiblock_diffusion_global_species PROPERTIES
    LABELS "cuda;microphysics;batch-boundary" RUN_SERIAL TRUE TIMEOUT 600)
add_test(NAME cuda_store_lifecycle
    COMMAND arch_cuda_store_lifecycle)
set_tests_properties(cuda_store_lifecycle PROPERTIES
    SKIP_RETURN_CODE 77)
add_test(NAME cuda_amr_exchange COMMAND arch_cuda_amr_exchange)
set_tests_properties(cuda_amr_exchange PROPERTIES
    SKIP_RETURN_CODE 77)
add_test(NAME cuda_hydro_route_matrix
    COMMAND arch_cuda_hydro_block hydro-matrix)
add_test(NAME cuda_hydro_integrator_matrix
    COMMAND arch_cuda_hydro_block hydro-integrators)
add_test(NAME cuda_backend_eos_owner_matrix
    COMMAND arch_cuda_hydro_block eos-matrix)
add_test(NAME cuda_backend_diffusion_rkl1
    COMMAND arch_cuda_hydro_block rkl1)
add_test(NAME cuda_backend_diffusion_rkl2
    COMMAND arch_cuda_hydro_block rkl2)
foreach(route IN ITEMS
        aprox13.be_nr aprox13.bd aprox13.ros4
        aprox19.be_nr aprox19.bd aprox19.ros4
        aprox21.be_nr aprox21.bd aprox21.ros4
        iso7.be_nr iso7.bd iso7.ros4)
    string(REPLACE "." "_" backend_route_test "${route}")
    add_test(NAME "cuda_backend_burn_${backend_route_test}"
        COMMAND arch_cuda_hydro_block "${route}")
endforeach()
# Grouped burn policy witnesses: one entry per network matrix and one for the
# controller status matrix.  Each matrix runs every original route through the
# same single-route dispatch, each in its own fresh CUDA context; a failing
# subcase names its original route while the remaining routes still run.  The
# helpers entry and the single-route CLI
# (`arch_cuda_burn_policy_parity <route>`) stay available unchanged.
foreach(network IN ITEMS aprox13 aprox19 aprox21 iso7)
    add_test(NAME "burn_policy_parity_matrix_${network}"
        COMMAND arch_cuda_burn_policy_parity "matrix.${network}")
    set_tests_properties("burn_policy_parity_matrix_${network}" PROPERTIES
        DEPENDS burn_mainline_reference)
endforeach()
add_test(NAME burn_policy_parity_status_matrix
    COMMAND arch_cuda_burn_policy_parity "matrix.status")
