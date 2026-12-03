# Source-checkout desktop entry. Scientific builds stay independent of npm.
option(ARCH_BUILD_STUDIO "Build the desktop alongside the scientific executable" OFF)
if(NOT ARCH_BUILD_STUDIO)
    return()
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT WIN32)
    message(FATAL_ERROR "ARCH_BUILD_STUDIO supports Linux/WSL and native Windows")
endif()
find_program(ARCH_STUDIO_NODE NAMES node node.exe REQUIRED)
get_filename_component(ARCH_STUDIO_NODE_DIRECTORY "${ARCH_STUDIO_NODE}" DIRECTORY)
if(WIN32)
    find_file(ARCH_STUDIO_NPM_CLI NAMES npm-cli.js
        HINTS "${ARCH_STUDIO_NODE_DIRECTORY}/node_modules/npm/bin" REQUIRED)
    set(studio_path "${ARCH_STUDIO_NODE_DIRECTORY};$ENV{PATH}")
    set(studio_platform "win32")
else()
    find_program(ARCH_STUDIO_NPM NAMES npm HINTS "${ARCH_STUDIO_NODE_DIRECTORY}" REQUIRED)
    set(studio_path "${ARCH_STUDIO_NODE_DIRECTORY}:$ENV{PATH}")
    set(studio_platform "linux")
endif()
execute_process(COMMAND "${ARCH_STUDIO_NODE}" --print "process.versions.node.split('.')[0]"
    OUTPUT_VARIABLE studio_node_major OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE studio_node_result)
if(NOT studio_node_result EQUAL 0 OR NOT studio_node_major MATCHES "^[0-9]+$"
        OR studio_node_major LESS 24)
    message(FATAL_ERROR "Studio requires native Node 24+. Set ARCH_STUDIO_NODE to its absolute executable.")
endif()
execute_process(COMMAND "${ARCH_STUDIO_NODE}" --print "process.platform"
    OUTPUT_VARIABLE studio_node_platform OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE studio_node_platform_result)
if(NOT studio_node_platform_result EQUAL 0 OR NOT studio_node_platform STREQUAL studio_platform)
    message(FATAL_ERROR "Studio Node must run on ${studio_platform}; a bridge or cross-platform runtime is not native.")
endif()

set(studio_source "${CMAKE_SOURCE_DIR}/studio")
# Dependencies and Vite output belong to this checkout, across all generators.
set(studio_prepare_command
    "${CMAKE_COMMAND}" "-DSTUDIO_ROOT=${studio_source}" "-DSTUDIO_NODE=${ARCH_STUDIO_NODE}"
    "-DSTUDIO_NPM=${ARCH_STUDIO_NPM}" "-DSTUDIO_NPM_CLI=${ARCH_STUDIO_NPM_CLI}")
add_custom_target(arch-studio-dependencies
    COMMAND "${CMAKE_COMMAND}" -E env "PATH=${studio_path}"
        ${studio_prepare_command} -P "${CMAKE_CURRENT_LIST_DIR}/EnsureDependencies.cmake"
    COMMENT "Check locked Studio dependencies"
    VERBATIM)
add_custom_target(arch-studio-assets
    COMMAND "${CMAKE_COMMAND}" -E env "PATH=${studio_path}"
        ${studio_prepare_command} -P "${CMAKE_CURRENT_LIST_DIR}/EnsureAssets.cmake"
    COMMENT "Check and build Studio assets"
    VERBATIM)
add_custom_target(arch-studio-runtime
    COMMAND "${CMAKE_COMMAND}" "-DSTUDIO_NODE=${ARCH_STUDIO_NODE}"
        "-DSTUDIO_ROOT=${studio_source}" -P "${CMAKE_SOURCE_DIR}/cmake/studio/EnsureElectron.cmake"
    COMMENT "Prepare the locked native Electron desktop runtime"
    VERBATIM)
add_dependencies(arch-studio-runtime arch-studio-assets)
add_custom_target(arch-studio ALL)
add_dependencies(arch-studio arch-studio-runtime)
add_dependencies(arch-studio ARCH)
if(WIN32)
    add_dependencies(arch-studio arch_windows_process arch_windows_build_publish)
endif()
add_custom_target(arch-studio-package
    COMMAND "${CMAKE_COMMAND}" -E env "PATH=${studio_path}"
        "${ARCH_STUDIO_NODE}" "${studio_source}/desktop/package.mjs"
    WORKING_DIRECTORY "${studio_source}"
    COMMENT "Package the native Electron window, Host Node and read-only HDF5 worker"
    VERBATIM)
add_dependencies(arch-studio-package arch-studio)
if(NOT WIN32 AND NOT EXISTS "/usr/bin/xterm")
    message(WARNING "Studio Run/Restart requires /usr/bin/xterm; editing and Preview can run without it.")
endif()

file(MAKE_DIRECTORY "${ARCH_RUNTIME_OUTPUT_DIRECTORY}")
if(WIN32)
    include("${CMAKE_CURRENT_LIST_DIR}/WindowsTools.cmake")
    # Batch files need literal percent signs doubled; delayed expansion is off.
    string(REPLACE "%" "%%" ARCH_STUDIO_NODE_QUOTED "${ARCH_STUDIO_NODE}")
    string(REPLACE "%" "%%" ARCH_STUDIO_ENTRY_QUOTED "${studio_source}/desktop/arch-studio.cmd")
    string(REPLACE "%" "%%" ARCH_STUDIO_WINDOWS_TOOLS_FILE_QUOTED "${ARCH_STUDIO_WINDOWS_TOOLS_FILE}")
    configure_file("${CMAKE_SOURCE_DIR}/cmake/studio/arch-studio.cmd.in"
        "${ARCH_RUNTIME_OUTPUT_DIRECTORY}/arch-studio.cmd" @ONLY NEWLINE_STYLE CRLF)
    message(STATUS "[STUDIO] Windows entry: ${ARCH_RUNTIME_OUTPUT_DIRECTORY}/arch-studio.cmd")
else()
    string(REPLACE "'" "'\"'\"'" ARCH_STUDIO_NODE_QUOTED "${ARCH_STUDIO_NODE}")
    string(REPLACE "'" "'\"'\"'" ARCH_STUDIO_ENTRY_QUOTED "${studio_source}/desktop/arch-studio")
    configure_file("${CMAKE_SOURCE_DIR}/cmake/studio/arch-studio.in"
        "${ARCH_RUNTIME_OUTPUT_DIRECTORY}/arch-studio" @ONLY)
    file(CHMOD "${ARCH_RUNTIME_OUTPUT_DIRECTORY}/arch-studio"
        PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    message(STATUS "[STUDIO] Linux entry: ${ARCH_RUNTIME_OUTPUT_DIRECTORY}/arch-studio")
endif()
