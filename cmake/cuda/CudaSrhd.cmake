# Active in SRHD and BOTH device builds only. Heavy task limits apply to
# each owner, independently of which Newtonian providers were configured.
arch_configure_cuda_host_object(arch_cuda_srhd_step
    src/cuda/srhd/DeviceStep.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_srhd_transfer
    src/cuda/srhd/Transfer.cpp -g1)
arch_configure_cuda_host_object(arch_cuda_srhd_regrid
    src/cuda/srhd/Regrid.cpp -g1)
arch_configure_cuda_backend_object(arch_cuda_srhd_transport
    src/cuda/srhd/Transport.cu)
arch_configure_cuda_backend_object(arch_cuda_srhd_reaction
    src/cuda/srhd/Reaction.cu)
target_sources(arch_cuda_backend PRIVATE
    $<TARGET_OBJECTS:arch_cuda_srhd_step>
    $<TARGET_OBJECTS:arch_cuda_srhd_transfer>
    $<TARGET_OBJECTS:arch_cuda_srhd_regrid>
    $<TARGET_OBJECTS:arch_cuda_srhd_transport>
    $<TARGET_OBJECTS:arch_cuda_srhd_reaction>)

# A staged SRHD build in BOTH must not pull the Newtonian NVCC chain.
add_dependencies(arch_cuda_srhd_reaction arch_cuda_srhd_transport)
add_custom_target(arch_cuda_srhd DEPENDS
    arch_cuda_backend_eos_utils arch_cuda_backend_eos_species arch_cuda_backend_eos_helm
    arch_cuda_srhd_step arch_cuda_srhd_transfer arch_cuda_srhd_regrid
    arch_cuda_srhd_transport arch_cuda_srhd_reaction)
