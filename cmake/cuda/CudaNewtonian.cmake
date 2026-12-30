# Device and host bindings for the current Newtonian evolution equations.
# Keep target names, flux-family definitions and the shared numerical kernels.
arch_configure_cuda_backend_object(arch_cuda_gravity_execution
    src/cuda/runtime/gravity/CudaGravityExecution.cu)
arch_configure_cuda_host_object(arch_cuda_gravity_control
    src/cuda/runtime/gravity/CudaBackendGravity.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_backend_hydro_control
    src/cuda/runtime/hydro/CudaBackendHydroControl.cpp -g1)

# Each canonical Hydro EOS source is compiled in two target-private flux
# families using the same registry and numerical templates. The base owner
# defines the public entries; its Hll/Hllc companion defines a host helper.
# This compiler organization requires workload measurements under the guard.
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_ideal
    src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)
target_compile_definitions(arch_cuda_backend_hydro_ideal PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY1)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_ideal_hll
    src/cuda/runtime/hydro/CudaBackendHydroIdeal.cu)
target_compile_definitions(arch_cuda_backend_hydro_ideal_hll PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY2)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_helm
    src/cuda/runtime/hydro/CudaBackendHydroHelm.cu)
target_compile_definitions(arch_cuda_backend_hydro_helm PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY1)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_helm_hll
    src/cuda/runtime/hydro/CudaBackendHydroHelm.cu)
target_compile_definitions(arch_cuda_backend_hydro_helm_hll PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY2)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular3
    src/cuda/runtime/hydro/CudaBackendHydroTabular3.cu)
target_compile_definitions(arch_cuda_backend_hydro_tabular3 PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY1)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular3_hll
    src/cuda/runtime/hydro/CudaBackendHydroTabular3.cu)
target_compile_definitions(arch_cuda_backend_hydro_tabular3_hll PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY2)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular4
    src/cuda/runtime/hydro/CudaBackendHydroTabular4.cu)
target_compile_definitions(arch_cuda_backend_hydro_tabular4 PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY1)
arch_configure_cuda_backend_object(arch_cuda_backend_hydro_tabular4_hll
    src/cuda/runtime/hydro/CudaBackendHydroTabular4.cu)
target_compile_definitions(arch_cuda_backend_hydro_tabular4_hll PRIVATE
    ARCH_CUDA_HYDRO_FLUX_FAMILY2)
arch_configure_cuda_backend_object(arch_cuda_backend_diffusion
    src/cuda/runtime/diffusion/CudaBackendDiffusion.cu)

if(ARCH_CUDA_REGULAR_JOB_POOL)
    set_property(TARGET
        arch_cuda_gravity_execution
        arch_cuda_backend_hydro_ideal
        arch_cuda_backend_hydro_ideal_hll
        arch_cuda_backend_hydro_helm
        arch_cuda_backend_hydro_helm_hll
        arch_cuda_backend_hydro_tabular3
        arch_cuda_backend_hydro_tabular3_hll
        arch_cuda_backend_hydro_tabular4
        arch_cuda_backend_hydro_tabular4_hll
        arch_cuda_backend_diffusion
        PROPERTY JOB_POOL_COMPILE ${ARCH_CUDA_REGULAR_JOB_POOL})
endif()
