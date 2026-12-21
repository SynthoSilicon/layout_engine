# The license of every third-party component compiled into le_shell or
# le_tcl.so, or shipped beside them, installed in the bundle's
# licenses/<name>/: most (MIT, BSD, Apache-2.0) require their notice with a
# binary copy. A fetched dependency's comes from the source it was built
# from; one found on the system comes from its package at install time
# (bundle_runtime.cmake, with the shared libraries the bundle carries),
# through LE_BUNDLE_PACKAGE_LICENSES ("name=<a file of the package>").
#
# Included from CMakeLists.txt's bundle block, after every dependency is
# found or fetched.

option(LE_BUNDLE_LICENSES_REQUIRED
    "Fail the bundle install when a bundled library's license can't be found (on for releases)" OFF)

set(le_licenses_dir "${PROJECT_BINARY_DIR}/licenses")
file(REMOVE_RECURSE "${le_licenses_dir}")
set(LE_BUNDLE_PACKAGE_LICENSES "")

# A fetched dependency's license files, relative to its source directory.
# Each must exist: a fetched source without its license is a configure
# error, since the pinned version decides what's there.
function(le_bundle_license name source_dir)
    foreach(relative IN LISTS ARGN)
        set(path "${source_dir}/${relative}")
        if(IS_DIRECTORY "${path}")
            install(DIRECTORY "${path}/" DESTINATION "licenses/${name}/${relative}" COMPONENT bundle)
        elseif(EXISTS "${path}")
            install(FILES "${path}" DESTINATION "licenses/${name}" COMPONENT bundle)
        else()
            message(FATAL_ERROR "bundle licenses: ${name} has no ${relative} in ${source_dir}")
        endif()
    endforeach()
endfunction()

# A dependency found on the system: its license is its package's, looked
# up at install time from `file`, one of the package's files.
function(le_bundle_package_license name file)
    set(LE_BUNDLE_PACKAGE_LICENSES ${LE_BUNDLE_PACKAGE_LICENSES} "${name}=${file}" PARENT_SCOPE)
endfunction()

# A header-only dependency whose license is its leading comment block:
# the comment, without the comment markers, as licenses/<name>/LICENSE.
function(le_bundle_header_license name header)
    file(STRINGS "${header}" lines)
    set(text "")
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "^//")
            break()
        endif()
        string(REGEX REPLACE "^// ?" "" line "${line}")
        string(APPEND text "${line}\n")
    endforeach()
    if(NOT text MATCHES "[Cc]opyright|SPDX")
        message(FATAL_ERROR "bundle licenses: ${header}'s leading comment has no copyright notice")
    endif()
    file(WRITE "${le_licenses_dir}/${name}/LICENSE" "${text}")
    install(FILES "${le_licenses_dir}/${name}/LICENSE" DESTINATION "licenses/${name}" COMPONENT bundle)
endfunction()

# A dependency fetched in another directory's scope (slang fetches
# mimalloc, and may fetch fmt) leaves no <name>_SOURCE_DIR here; the
# populated source directory is a global property.
foreach(dep mimalloc fmt spdlog glfw tracy)
    FetchContent_GetProperties(${dep})
endforeach()

le_bundle_license(lefdef "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef" LICENSE.TXT)
le_bundle_license(slang "${slang_SOURCE_DIR}" LICENSE LICENSES)
if(mimalloc_POPULATED)
    le_bundle_license(mimalloc "${mimalloc_SOURCE_DIR}" LICENSE)
endif()
le_bundle_license(blend2d "${blend2d_SOURCE_DIR}" LICENSE.md)
le_bundle_license(asmjit "${asmjit_SOURCE_DIR}" LICENSE.md)
le_bundle_license(imgui "${imgui_SOURCE_DIR}" LICENSE.txt)
le_bundle_license(zstd "${zstd_SOURCE_DIR}" LICENSE) # zstd is BSD or GPLv2; this is the BSD one
le_bundle_license(nlohmann_json "${nlohmann_json_license_SOURCE_DIR}" LICENSE.MIT)
le_bundle_license(linenoise "${linenoise_SOURCE_DIR}" LICENSE)
le_bundle_header_license(portable_file_dialogs "${portable_file_dialogs_header_SOURCE_DIR}/portable-file-dialogs.h")

# Fetched only when the system has none.
if(fmt_SOURCE_DIR)
    le_bundle_license(fmt "${fmt_SOURCE_DIR}" LICENSE)
else()
    le_bundle_package_license(fmt "${fmt_DIR}/fmt-config.cmake")
endif()
if(spdlog_SOURCE_DIR)
    le_bundle_license(spdlog "${spdlog_SOURCE_DIR}" LICENSE)
else()
    le_bundle_package_license(spdlog "${spdlog_DIR}/spdlogConfig.cmake")
endif()
if(glfw_SOURCE_DIR)
    le_bundle_license(glfw "${glfw_SOURCE_DIR}" LICENSE.md)
endif() # else a shared libglfw the host provides, never bundled
if(LE_ENABLE_TRACY AND tracy_SOURCE_DIR)
    le_bundle_license(tracy "${tracy_SOURCE_DIR}" LICENSE)
endif()

# Boost (headers only): a source tree (BOOST_ROOT) carries its license at
# the top; a system install is its package's.
# Its include directories come from the variables or the Boost::headers
# target.
set(boost_dirs ${Boost_INCLUDE_DIRS} ${Boost_INCLUDE_DIR})
if(TARGET Boost::headers)
    get_target_property(boost_target_dirs Boost::headers INTERFACE_INCLUDE_DIRECTORIES)
    if(boost_target_dirs)
        list(APPEND boost_dirs ${boost_target_dirs})
    endif()
endif()
set(boost_license "")
set(boost_version_header "")
foreach(dir IN LISTS boost_dirs)
    if(EXISTS "${dir}/LICENSE_1_0.txt")
        set(boost_license "${dir}/LICENSE_1_0.txt")
    endif()
    if(NOT boost_version_header AND EXISTS "${dir}/boost/version.hpp")
        set(boost_version_header "${dir}/boost/version.hpp")
    endif()
endforeach()
if(NOT boost_license AND NOT boost_version_header)
    # A system Boost found in config mode may report no include directory
    # (and Boost::headers may be slang's own fallback): search for it.
    find_path(LE_BOOST_HEADERS_DIR boost/version.hpp HINTS ${boost_dirs})
    if(LE_BOOST_HEADERS_DIR)
        set(boost_version_header "${LE_BOOST_HEADERS_DIR}/boost/version.hpp")
    endif()
endif()
if(boost_license)
    install(FILES "${boost_license}" DESTINATION licenses/boost COMPONENT bundle)
elseif(boost_version_header)
    le_bundle_package_license(boost "${boost_version_header}")
else()
    message(FATAL_ERROR "bundle licenses: couldn't find Boost's headers (checked: ${boost_dirs})")
endif()

# oneTBB, installed beside le_shell: built from source here, installed
# from source (its share/doc/TBB), or the system's package.
if(TARGET tbb AND tbb_SOURCE_DIR)
    le_bundle_license(onetbb "${tbb_SOURCE_DIR}" LICENSE.txt)
else()
    set(tbb_license "")
    if(TBB_DIR)
        file(GLOB tbb_license "${TBB_DIR}/../../../share/doc/TBB/LICENSE*" "${TBB_DIR}/../../../share/doc/tbb/LICENSE*")
    endif()
    if(tbb_license)
        install(FILES ${tbb_license} DESTINATION licenses/onetbb COMPONENT bundle)
    else()
        le_bundle_package_license(onetbb "${TBB_DIR}/TBBConfig.cmake")
    endif()
endif()

# The frozen `le` carries CPython and PyInstaller's bootloader.
if(LE_BUILD_LE_BINARY)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} -c [=[
import importlib.metadata, os, re, sys, sysconfig
stdlib = os.path.join(sysconfig.get_path("stdlib"), "LICENSE.txt")
print("python=" + (stdlib if os.path.exists(stdlib) else ""))
print("python_executable=" + os.path.realpath(sys.executable))
dist = importlib.metadata.distribution("pyinstaller")
for f in dist.files or []:
    if re.match(r"(COPYING|LICEN[CS]E)", f.name, re.I):
        print("pyinstaller=" + str(dist.locate_file(f)))
]=]
        OUTPUT_VARIABLE python_licenses RESULT_VARIABLE python_licenses_result OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT python_licenses_result EQUAL 0)
        message(FATAL_ERROR "bundle licenses: couldn't list Python's and PyInstaller's licenses")
    endif()
    string(REPLACE "\n" ";" python_licenses "${python_licenses}")
    set(python_license "")
    set(python_executable "")
    set(pyinstaller_licenses "")
    foreach(line IN LISTS python_licenses)
        if(line MATCHES "^python=(.+)$")
            set(python_license "${CMAKE_MATCH_1}")
        elseif(line MATCHES "^python_executable=(.+)$")
            set(python_executable "${CMAKE_MATCH_1}")
        elseif(line MATCHES "^pyinstaller=(.+)$")
            list(APPEND pyinstaller_licenses "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    if(python_license)
        install(FILES "${python_license}" DESTINATION licenses/python COMPONENT bundle)
    else()
        le_bundle_package_license(python "${python_executable}")
    endif()
    if(NOT pyinstaller_licenses)
        message(FATAL_ERROR "bundle licenses: PyInstaller's distribution lists no COPYING or LICENSE file")
    endif()
    install(FILES ${pyinstaller_licenses} DESTINATION licenses/pyinstaller COMPONENT bundle)
endif()
