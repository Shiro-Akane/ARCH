# The current host and device diffusion controls share this one implementation.
add_library(arch_diffusion_math STATIC src/numerics/diffusion/DiffFunction.cpp)
target_include_directories(arch_diffusion_math PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(arch_diffusion_math PUBLIC arch_build_contract)
target_link_libraries(arch_driver_runtime PRIVATE arch_diffusion_math)

add_library(arch_gravity_cpu STATIC
    src/physics/gravity/GravityBoundary.cpp
    src/physics/gravity/GravityExecution.cpp
    src/physics/gravity/UniformGravity.cpp
    src/physics/gravity/self/GravityWorkspace.cpp
    src/physics/gravity/self/SelfGravity.cpp
    src/physics/gravity/self/GravityUserBoundary.cpp)
target_link_libraries(arch_gravity_cpu PUBLIC arch_build_contract arch_numerics)

# ProblemHelper currently combines network setup with Newtonian conservative
# initialization. Keep its full TU outside the reusable EOS/network archive.
add_library(arch_newtonian_initialization STATIC src/core/problem/ProblemHelper.cpp)
target_link_libraries(arch_newtonian_initialization PUBLIC arch_build_contract arch_physics)

# DispatchHydro and the stage adapters reference the surrounding driver. Keep
# them in the dispatch archive to preserve static symbol resolution and LTO.
add_library(arch_newtonian_bindings OBJECT
    src/driver/dispatch/bindings/DispatchHydro.cpp
    src/driver/stages/GravityStage.cpp
    src/amr/elliptic/EllipticMeshAdapter.cpp)
target_link_libraries(arch_newtonian_bindings PRIVATE arch_build_contract)
target_sources(arch_solver_dispatch PRIVATE $<TARGET_OBJECTS:arch_newtonian_bindings>)
target_link_libraries(arch_solver_dispatch PRIVATE
    arch_newtonian_initialization arch_gravity_cpu arch_diffusion_math)

set(arch_newtonian_host_targets
    arch_gravity_cpu arch_newtonian_initialization arch_newtonian_bindings)
foreach(target IN LISTS arch_newtonian_host_targets)
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${ARCH_CUSTOM_REGISTRY_DIR}")
endforeach()
list(APPEND ARCH_HYDRO_TARGETS ${arch_newtonian_host_targets} arch_diffusion_math)
list(APPEND ARCH_HYDRO_BINDING_TARGETS arch_newtonian_bindings)
list(APPEND ARCH_HYDRO_OPENMP_TARGETS ${arch_newtonian_host_targets})
list(APPEND ARCH_HYDRO_HDF5_TARGETS arch_newtonian_initialization)
list(APPEND ARCH_HYDRO_DIFFUSION_TARGETS arch_diffusion_math)
