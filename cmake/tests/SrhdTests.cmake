add_executable(arch_srhd_ideal tests/host/srhd/test_srhd_ideal.cpp)
target_include_directories(arch_srhd_ideal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_srhd_ideal PRIVATE arch_build_contract)
add_test(NAME srhd_ideal COMMAND arch_srhd_ideal)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_executable(arch_srhd_line tests/host/srhd/test_srhd_line.cpp)
target_include_directories(arch_srhd_line PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_srhd_line PRIVATE arch_build_contract)
add_test(NAME srhd_convergence COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/validation/srhd/ideal.py" $<TARGET_FILE:arch_srhd_line>)
add_test(NAME srhd_plot_publication COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/api/inspection/test_plot_publication.py"
    $<TARGET_FILE:ARCH> SrWave "${CMAKE_CURRENT_SOURCE_DIR}/simulation/SrWave/SrWave.par")
add_test(NAME srhd_execution COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/api/srhd/test_execution.py"
    $<TARGET_FILE:ARCH> "${CMAKE_CURRENT_SOURCE_DIR}/simulation/SrWave/SrWave.par" "${ARCH_HYDRO_MODELS}" "${ARCH_BUILD_SRHD_CUDA}")
set_tests_properties(srhd_execution PROPERTIES TIMEOUT 180)
add_test(NAME srhd_exact_reference COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/validation/srhd/exact_riemann.py")

add_executable(arch_srhd_mesh tests/host/srhd/test_srhd_mesh.cpp)
target_include_directories(arch_srhd_mesh PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_srhd_mesh PRIVATE arch_driver_runtime arch_physics)
add_test(NAME srhd_mesh COMMAND arch_srhd_mesh)

add_executable(arch_srhd_stellar tests/host/srhd/test_srhd_stellar.cpp)
target_include_directories(arch_srhd_stellar PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_srhd_stellar PRIVATE arch_driver_runtime arch_physics)
add_test(NAME srhd_stellar COMMAND arch_srhd_stellar
    "${CMAKE_CURRENT_SOURCE_DIR}/EOS_toolkit/tables/helmholtz/helm_table.dat")
set_tests_properties(srhd_stellar PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

add_executable(arch_srhd_heat tests/host/srhd/test_srhd_heat.cpp)
target_include_directories(arch_srhd_heat PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src" "${ARCH_CUSTOM_REGISTRY_DIR}")
target_link_libraries(arch_srhd_heat PRIVATE arch_build_contract)
add_test(NAME srhd_heat COMMAND arch_srhd_heat)
