# Newtonian CUDA routes, selected before declaring any kernel targets.
# Keep the archive sequence stable for the existing build scheduler.
arch_configure_cuda_backend_object(arch_cuda_backend_burn_ideal
    src/cuda/runtime/burn/routes/CudaBackendBurnIdeal.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_helm
    src/cuda/runtime/burn/routes/CudaBackendBurnHelm.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular3d
    src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3D.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular3d_aprox13
    src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3DAprox13.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular3d_aprox19
    src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3DAprox19.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular3d_aprox21
    src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3DAprox21.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular3d_iso7
    src/cuda/runtime/burn/routes/tabular3/CudaBackendBurnTabular3DIso7.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular4d
    src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4D.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular4d_aprox13
    src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4DAprox13.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular4d_aprox19
    src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4DAprox19.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular4d_aprox21
    src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4DAprox21.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_burn_tabular4d_iso7
    src/cuda/runtime/burn/routes/tabular4/CudaBackendBurnTabular4DIso7.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_exchange
    src/cuda/runtime/amr/CudaBackendExchange.cu)
target_sources(arch_cuda_backend_exchange PRIVATE
    src/cuda/runtime/boundary/CudaBackendBoundary.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_amr_flux
    src/cuda/runtime/amr/CudaBackendAmrFlux.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_amr_indicators
    src/cuda/amr/RefinementIndicators.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_amr_migration
    src/cuda/amr/RegridMigration.cu)
arch_configure_cuda_backend_object(arch_cuda_backend_grid_metrics
    src/cuda/common/GridMetricsCache.cu)

if(ARCH_CUDA_REGULAR_JOB_POOL)
    set_property(TARGET
        arch_cuda_backend_burn_ideal
        arch_cuda_backend_burn_helm
        arch_cuda_backend_burn_tabular3d
        arch_cuda_backend_burn_tabular3d_iso7
        arch_cuda_backend_burn_tabular4d
        arch_cuda_backend_burn_tabular4d_iso7
        arch_cuda_backend_exchange
        arch_cuda_backend_amr_flux
        arch_cuda_backend_amr_indicators
        arch_cuda_backend_amr_migration
        arch_cuda_backend_grid_metrics
        PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_REGULAR_JOB_POOL})
endif()

arch_configure_cuda_host_object(arch_cuda_backend_eos_tabular3
    src/cuda/microphysics/eos/owners/tabular3_eos_device_owner.cpp -g0)
arch_configure_cuda_host_object(arch_cuda_backend_eos_tabular4
    src/cuda/microphysics/eos/owners/tabular4_eos_device_owner.cpp -g0)
arch_configure_cuda_host_object(arch_cuda_backend_resources
    src/cuda/runtime/control/CudaBackendResources.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_core
    src/cuda/runtime/control/CudaBackendCore.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_factory
    src/cuda/runtime/CudaBackendFactory.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_microphysics_control
    src/cuda/runtime/control/CudaBackendMicrophysicsControl.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_store
    src/cuda/runtime/control/CudaBackendStore.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_indicators
    src/cuda/runtime/amr/CudaBackendIndicators.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_migration
    src/cuda/runtime/amr/CudaBackendMigration.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_coordinate_seam
    src/cuda/runtime/amr/CudaBackendCoordinateSeam.cpp -g1)

# Gravity and AMR support have independent scheduling.
# Keep the literal archive members visible to the source ownership audit.
include("${CMAKE_CURRENT_LIST_DIR}/CudaNewtonian.cmake")
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_gravity_execution>
    $<TARGET_OBJECTS:arch_cuda_gravity_control>)
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_backend_grid_metrics>
    $<TARGET_OBJECTS:arch_cuda_backend_migration>
    $<TARGET_OBJECTS:arch_cuda_backend_coordinate_seam>
    $<TARGET_OBJECTS:arch_cuda_backend_amr_migration>
    $<TARGET_OBJECTS:arch_cuda_backend_amr_indicators>
    $<TARGET_OBJECTS:arch_cuda_backend_indicators>)
get_target_property(arch_cuda_support_objects arch_cuda_backend SOURCES)

# Archive the selected heavy owners in compilation order. Keep one chain from
# the EOS uploads through store control into the first selected device owner.
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_backend_eos_utils>
    $<TARGET_OBJECTS:arch_cuda_backend_eos_species>
    $<TARGET_OBJECTS:arch_cuda_backend_eos_helm>
    $<TARGET_OBJECTS:arch_cuda_backend_eos_tabular3>
    $<TARGET_OBJECTS:arch_cuda_backend_eos_tabular4>
    $<TARGET_OBJECTS:arch_cuda_backend_resources>
    $<TARGET_OBJECTS:arch_cuda_backend_core>
    $<TARGET_OBJECTS:arch_cuda_backend_factory>)
if(TARGET arch_cuda_backend_hydro_control)
    target_sources(arch_cuda_backend PRIVATE
        $<TARGET_OBJECTS:arch_cuda_backend_hydro_control>)
endif()
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_backend_microphysics_control>
    $<TARGET_OBJECTS:arch_cuda_backend_store>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_ideal>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_helm>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d_aprox13>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d_aprox19>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d_aprox21>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular3d_iso7>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d_aprox13>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d_aprox19>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d_aprox21>
    $<TARGET_OBJECTS:arch_cuda_backend_burn_tabular4d_iso7>)
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_ideal>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_ideal_hll>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_helm>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_helm_hll>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular3>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular3_hll>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular4>
    $<TARGET_OBJECTS:arch_cuda_backend_hydro_tabular4_hll>
    $<TARGET_OBJECTS:arch_cuda_backend_diffusion>)
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_backend_exchange>
    $<TARGET_OBJECTS:arch_cuda_backend_amr_flux>)
