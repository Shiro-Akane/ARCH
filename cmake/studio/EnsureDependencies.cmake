# node_modules belongs to the source checkout, even when several build trees use it.
# Coordinate concurrent installs via an OS-temp lock keyed by the canonical checkout
# path so out-of-source builds do not create studio/.local inside the source tree.
file(REAL_PATH "${STUDIO_ROOT}" studio_real_root)
string(SHA256 studio_lock_key "${studio_real_root}")
if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(studio_lock_dir "$ENV{TMPDIR}")
elseif(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    set(studio_lock_dir "$ENV{TEMP}")
elseif(DEFINED ENV{TMP} AND NOT "$ENV{TMP}" STREQUAL "")
    set(studio_lock_dir "$ENV{TMP}")
elseif(WIN32 AND DEFINED ENV{LOCALAPPDATA} AND NOT "$ENV{LOCALAPPDATA}" STREQUAL "")
    set(studio_lock_dir "$ENV{LOCALAPPDATA}/Temp")
else()
    set(studio_lock_dir "/tmp")
endif()
file(MAKE_DIRECTORY "${studio_lock_dir}")
file(LOCK "${studio_lock_dir}/arch-studio-npm-${studio_lock_key}.lock" GUARD PROCESS TIMEOUT 120)
file(SHA256 "${STUDIO_ROOT}/package.json" manifest_sha)
file(SHA256 "${STUDIO_ROOT}/package-lock.json" lock_sha)
file(SHA256 "${STUDIO_NODE}" node_sha)
file(SHA256 "${CMAKE_CURRENT_LIST_FILE}" installer_sha)
string(SHA256 identity "${manifest_sha};${lock_sha};${node_sha};${installer_sha};${CMAKE_HOST_SYSTEM_NAME}")
set(stamp "${STUDIO_ROOT}/node_modules/.arch-dependencies")
if(STUDIO_NPM_CLI)
    set(npm_command "${STUDIO_NODE}" "${STUDIO_NPM_CLI}")
else()
    set(npm_command "${STUDIO_NPM}")
endif()
set(studio_dependencies_installed FALSE)
if(EXISTS "${stamp}")
    file(READ "${stamp}" installed_identity)
    if(installed_identity STREQUAL identity AND
            EXISTS "${STUDIO_ROOT}/node_modules/.package-lock.json" AND
            EXISTS "${STUDIO_ROOT}/node_modules/typescript/bin/tsc" AND
            EXISTS "${STUDIO_ROOT}/node_modules/vite/package.json" AND
            EXISTS "${STUDIO_ROOT}/node_modules/electron/package.json")
        return()
    endif()
endif()
# npm ci may partly replace the old tree before returning a failure.
file(REMOVE "${stamp}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env --unset=ELECTRON_SKIP_BINARY_DOWNLOAD
    ${npm_command} ci --ignore-scripts --no-audit --no-fund
    WORKING_DIRECTORY "${STUDIO_ROOT}" RESULT_VARIABLE npm_result)
if(NOT npm_result EQUAL 0)
    message(FATAL_ERROR "Studio dependency installation failed")
endif()
file(WRITE "${stamp}" "${identity}")
set(studio_dependencies_installed TRUE)
