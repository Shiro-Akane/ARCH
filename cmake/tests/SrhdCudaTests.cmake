# Reuse the host fixtures with a device executor. Keep the host CTests
# independent of hardware availability in a dual-backend build.
set(srhd_test_table "${CMAKE_CURRENT_SOURCE_DIR}/EOS_toolkit/tables/helmholtz/helm_table.dat")
add_executable(arch_srhd_device tests/cuda/srhd/test_srhd_device.cpp)
target_include_directories(arch_srhd_device PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ARCH_CUSTOM_REGISTRY_DIR}")
foreach(target arch_srhd_mesh arch_srhd_stellar arch_srhd_device)
    target_compile_definitions(${target} PRIVATE ARCH_TEST_HAS_SRHD_CUDA=1)
    target_link_libraries(${target} PRIVATE arch_cuda_backend arch_driver_runtime arch_physics CUDA::cudart)
endforeach()
add_test(NAME srhd_cuda_mesh COMMAND arch_srhd_mesh)
add_test(NAME srhd_cuda_stellar COMMAND arch_srhd_stellar "${srhd_test_table}")
add_test(NAME srhd_cuda_device COMMAND arch_srhd_device "${srhd_test_table}")
set_tests_properties(srhd_cuda_mesh srhd_cuda_stellar srhd_cuda_device PROPERTIES
    ENVIRONMENT "ARCH_TEST_SRHD_DEVICE=1" SKIP_RETURN_CODE 77 TIMEOUT 300
    RESOURCE_LOCK arch_cuda)
unset(srhd_test_table)
