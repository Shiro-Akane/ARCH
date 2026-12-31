# Built-in case ID, registration source and initial-state contract. These
# rows select whole case directories, including boundary helpers. They do
# not register cases or provide the independent unit evidence of an Init.
function(arch_select_hydro_cases sources)
    set(builtins
        SrWave:SrWave/SrWave.cpp:Wave
        Sod:Sod/Sod.cpp:Newtonian
        CellularDet:Cellular/Cellular.cpp:Newtonian
        Gaussian:GaussianPulse/Gaussian.cpp:Newtonian
        Sedov:Sedov/Sedov.cpp:Newtonian
        RT:RTinstability/RT_instab.cpp:Newtonian
        SmoothAdvection:SmoothAdvection/SmoothAdvection.cpp:Newtonian
        GravityBox:GravityBox/GravityBox.cpp:Newtonian
        JeansWave:JeansWave/JeansWave.cpp:Newtonian
        ExternalGravity:ExternalGravity/ExternalGravity.cpp:Newtonian
        DiffusionMode:DiffusionMode/DiffusionMode.cpp:Newtonian
        BurnOneZone:BurnOneZone/BurnOneZone.cpp:Burn
        BurnGradient:BurnGradient/BurnGradient.cpp:Burn
        CooperativeHotspots:CooperativeHotspots/CooperativeHotspots.cpp:Newtonian
        UserBoundary:UserBoundary/case.cpp:Newtonian
        UserGravity:UserGravity/case.cpp:Newtonian
        SNIaCoupled:SNIaCoupled/SNIaCoupled.cpp:Newtonian)
    set(entries "")
    set(wave_dirs "")
    set(burn_dirs "")
    foreach(record IN LISTS builtins)
        string(REPLACE ":" ";" fields "${record}")
        list(GET fields 0 id)
        list(GET fields 1 source)
        list(GET fields 2 contract)
        if(NOT "${CMAKE_CURRENT_SOURCE_DIR}/simulation/${source}" IN_LIST ${sources})
            continue()
        endif()
        get_filename_component(dir "${source}" DIRECTORY)
        if(contract STREQUAL "Wave")
            list(APPEND wave_dirs "${dir}")
        elseif(contract STREQUAL "Burn")
            list(APPEND burn_dirs "${dir}")
        endif()
        string(APPEND entries "    {\"${id}\", HydroCase::${contract}},\n")
    endforeach()
    # Only HydroModel.cpp consumes this private table. It does not depend
    # on the selected set, so switching equations cannot change public types.
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/BuiltinHydroCases.inc"
        CONTENT "${entries}" @ONLY)

    set(selected "")
    foreach(source IN LISTS ${sources})
        file(RELATIVE_PATH path "${CMAKE_CURRENT_SOURCE_DIR}/simulation" "${source}")
        string(REGEX REPLACE "/.*$" "" dir "${path}")
        # An unlisted case keeps its normal Newtonian registration. Wave
        # fixtures are also usable by the Newtonian solver in a BOTH build.
        if(dir IN_LIST wave_dirs)
            if(NOT ARCH_HAS_SRHD)
                continue()
            endif()
        elseif(NOT ARCH_HAS_NEWTONIAN AND NOT dir IN_LIST burn_dirs)
            continue()
        endif()
        list(APPEND selected "${source}")
    endforeach()
    set(${sources} "${selected}" PARENT_SCOPE)
endfunction()
