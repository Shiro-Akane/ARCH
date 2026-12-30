include("${CMAKE_CURRENT_LIST_DIR}/BuildResources.cmake")

set(ARCH_CUDA_HEAVY_COMPILE_JOBS "AUTO" CACHE STRING
    "Ninja CUDA scheduling: AUTO uses available memory and CPUs, a positive integer sets one shared CUDA pool")
if(NOT ARCH_CUDA_HEAVY_COMPILE_JOBS STREQUAL "AUTO" AND
   (NOT ARCH_CUDA_HEAVY_COMPILE_JOBS MATCHES "^[1-9][0-9]*$" OR
    ARCH_CUDA_HEAVY_COMPILE_JOBS GREATER 2147483647))
    message(FATAL_ERROR
        "Invalid ARCH_CUDA_HEAVY_COMPILE_JOBS='${ARCH_CUDA_HEAVY_COMPILE_JOBS}'. "
        "Reconfigure with -DARCH_CUDA_HEAVY_COMPILE_JOBS=AUTO or a positive integer "
        "up to 2147483647. Use cmake --build <dir> --parallel 1 for a serial build.")
endif()

# Charge simultaneous Ninja pools to one budget. A zero regular depth
# means all edges share the heavy pool, never an unbounded Ninja pool.
function(arch_cuda_pool_sizes request cpus available out_heavy out_regular out_reason)
    # MiB allowances include compiler children. Re-measure the largest
    # network and hydro translation units before reducing these margins.
    set(reserve 2048)
    set(heavy_mib 2048)
    set(regular_mib 1536)
    math(EXPR budget "${available} - ${reserve}")
    math(EXPR pair "${heavy_mib} + ${regular_mib}")
    set(regular 0)
    if(NOT request STREQUAL "AUTO")
        # A numeric override retains the original shared CUDA/dispatch
        # limit. Only independent host compiles can use leftover slots.
        set(heavy "${request}")
        math(EXPR spare_cpus "${cpus} - ${heavy}")
        math(EXPR spare "${budget} - ${heavy} * ${heavy_mib}")
        math(EXPR spare_jobs "${spare} / ${regular_mib}")
        if(spare_jobs GREATER 0 AND spare_cpus GREATER 0)
            set(regular "${spare_jobs}")
            if(regular GREATER spare_cpus)
                set(regular "${spare_cpus}")
            endif()
        endif()
        set(reason "manual shared CUDA limit")
        if(spare LESS 0 OR spare_cpus LESS 0)
            string(APPEND reason " exceeds the detected budget. Reduce the limit or restore AUTO")
        endif()
    elseif(cpus LESS 2 OR budget LESS pair)
        set(heavy 1)
        math(EXPR minimum "${reserve} + ${pair}")
        set(reason "one shared slot. Two jobs need 2 CPUs and ${minimum} MiB available")
    else()
        # Pair a dense network with a smaller hydro or support job.
        math(EXPR heavy "${budget} / ${pair}")
        math(EXPR cpu_pairs "${cpus} / 2")
        if(heavy GREATER cpu_pairs)
            set(heavy "${cpu_pairs}")
        endif()
        set(regular "${heavy}")
        math(EXPR used_cpus "2 * ${heavy}")
        math(EXPR spare "${budget} - ${heavy} * ${pair}")
        if(used_cpus LESS cpus AND spare GREATER_EQUAL regular_mib)
            math(EXPR regular "${regular} + 1")
        endif()
        set(reason "paired heavy and regular jobs, ${reserve} MiB reserved")
    endif()
    set(${out_heavy} "${heavy}" PARENT_SCOPE)
    set(${out_regular} "${regular}" PARENT_SCOPE)
    set(${out_reason} "${reason}" PARENT_SCOPE)
endfunction()

function(arch_configure_cuda_pools)
    if(NOT CMAKE_GENERATOR MATCHES "Ninja")
        message(STATUS "[BUILD] CUDA job pools require Ninja. With ${CMAKE_GENERATOR}, "
            "set a global limit using cmake --build <dir> --parallel <N>.")
        return()
    endif()
    arch_build_resources(cpus available)
    arch_cuda_pool_sizes("${ARCH_CUDA_HEAVY_COMPILE_JOBS}" "${cpus}" "${available}"
        heavy regular reason)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS arch_cuda_heavy=${heavy})
    set(host_pool arch_cuda_heavy)
    if(regular GREATER 0)
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS arch_cuda_regular=${regular})
        set(host_pool arch_cuda_regular)
    endif()
    set(ARCH_CUDA_HEAVY_JOB_POOL arch_cuda_heavy PARENT_SCOPE)
    if(ARCH_CUDA_HEAVY_COMPILE_JOBS STREQUAL "AUTO")
        set(ARCH_CUDA_REGULAR_JOB_POOL "${host_pool}" PARENT_SCOPE)
    else()
        set(ARCH_CUDA_REGULAR_JOB_POOL arch_cuda_heavy PARENT_SCOPE)
    endif()
    # Set defaults before creating any targets, including host tests,
    # dependencies, precompiled headers and the final IPO link.
    set(CMAKE_JOB_POOL_COMPILE "${host_pool}" PARENT_SCOPE)
    set(CMAKE_JOB_POOL_PRECOMPILE_HEADER arch_cuda_heavy PARENT_SCOPE)
    set(CMAKE_JOB_POOL_LINK arch_cuda_heavy PARENT_SCOPE)
    message(STATUS "[BUILD] CUDA scheduling ${ARCH_CUDA_HEAVY_COMPILE_JOBS}: "
        "CPUs=${cpus}, available=${available} MiB, heavy=${heavy}, regular=${regular} "
        "(${reason}). Use --parallel 1 to serialize.")
endfunction()
