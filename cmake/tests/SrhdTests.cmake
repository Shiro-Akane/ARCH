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
add_test(NAME srhd_execution COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/api/srhd/test_execution.py"
    $<TARGET_FILE:ARCH> "${CMAKE_CURRENT_SOURCE_DIR}/simulation/SrWave/SrWave.par" "${ARCH_HYDRO_MODELS}")
set_tests_properties(srhd_execution PROPERTIES TIMEOUT 180)
add_test(NAME srhd_exact_reference COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/validation/srhd/exact_riemann.py")
