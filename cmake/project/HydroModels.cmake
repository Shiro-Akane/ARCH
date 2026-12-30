# A cache choice selects target owners. Public headers and the shared numerical
# contract must never depend on the set of model implementations being built.
set(ARCH_HYDRO_MODELS "NEWTONIAN" CACHE STRING "Hydrodynamics models to compile")
set_property(CACHE ARCH_HYDRO_MODELS PROPERTY STRINGS NEWTONIAN SRHD BOTH)

if("${ARCH_HYDRO_MODELS}" STREQUAL "NEWTONIAN")
    set(ARCH_ENABLED_HYDRO_MODELS NEWTONIAN)
elseif("${ARCH_HYDRO_MODELS}" STREQUAL "SRHD" OR "${ARCH_HYDRO_MODELS}" STREQUAL "BOTH")
    message(FATAL_ERROR
        "ARCH_HYDRO_MODELS=${ARCH_HYDRO_MODELS} requires SRHD, which is not implemented "
        "in this revision. Only Newtonian hydrodynamics is available. "
        "Reconfigure with -DARCH_HYDRO_MODELS=NEWTONIAN.")
else()
    message(FATAL_ERROR
        "Invalid ARCH_HYDRO_MODELS='${ARCH_HYDRO_MODELS}'. Use one case-sensitive "
        "value. This revision supports only -DARCH_HYDRO_MODELS=NEWTONIAN. "
        "SRHD and BOTH are reserved.")
endif()
