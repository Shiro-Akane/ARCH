# Select implementations at target boundaries only. Keep the language,
# numerical contract, public headers and user registration surface identical.
set(ARCH_HYDRO_MODELS "NEWTONIAN" CACHE STRING "Hydrodynamics models to compile")
set_property(CACHE ARCH_HYDRO_MODELS PROPERTY STRINGS NEWTONIAN SRHD BOTH)
if("${ARCH_HYDRO_MODELS}" STREQUAL "BOTH")
    set(ARCH_ENABLED_HYDRO_MODELS NEWTONIAN SRHD)
elseif("${ARCH_HYDRO_MODELS}" STREQUAL "NEWTONIAN" OR "${ARCH_HYDRO_MODELS}" STREQUAL "SRHD")
    set(ARCH_ENABLED_HYDRO_MODELS "${ARCH_HYDRO_MODELS}")
else()
    message(FATAL_ERROR "Invalid ARCH_HYDRO_MODELS='${ARCH_HYDRO_MODELS}'. "
        "Use -DARCH_HYDRO_MODELS=NEWTONIAN, SRHD or BOTH (case-sensitive).")
endif()
foreach(model NEWTONIAN SRHD)
    if("${model}" IN_LIST ARCH_ENABLED_HYDRO_MODELS)
        set(ARCH_HAS_${model} 1)
    else()
        set(ARCH_HAS_${model} 0)
    endif()
endforeach()
