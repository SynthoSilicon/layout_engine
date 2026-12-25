# Install-time part of the `bundle` component (install(SCRIPT), after
# le_shell and le_tcl.so are installed): the shared libraries a host can't be
# relied on to provide, each in runtime/<soname>/ for the launcher
# (src/tcl/le_shell_launcher.sh) to use when the host lacks it.
#
# Each bundled library's license, and those of the system-found
# dependencies compiled in (LE_BUNDLE_PACKAGE_LICENSES), go in licenses/:
# the files of the package that owns it, from rpm or dpkg.
#
# Inputs, set by an install(CODE) just before:
#   LE_BUNDLE_SHELL, LE_BUNDLE_TCL_MODULE  the build tree's le_shell and le_tcl.so
#   LE_BUNDLE_TCL_LIBRARY                  Tcl's script library matching the linked libtcl, or empty
#   LE_BUNDLE_TCL_PACKAGE_FILES            the .tm files of Tcl's own packages, which aren't in that library
#   LE_BUNDLE_PACKAGE_LICENSES             "name=file" per system-found dependency (bundle_licenses.cmake)
#   LE_BUNDLE_LICENSES_REQUIRED            fail, rather than warn, when a license can't be found

set(prefix "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")

# The launcher is installed as le_shell next; the binary it starts is le_shell.bin.
file(RENAME "${prefix}/le_shell" "${prefix}/le_shell.bin")

# Exactly $ORIGIN (for libtbb beside them): a toolchain's compiler can add
# its own library directory to the RPATH, which wouldn't exist on another
# machine.
foreach(binary le_shell.bin le_tcl.so)
    file(RPATH_SET FILE "${prefix}/${binary}" NEW_RPATH "$ORIGIN")
endforeach()

# Only these, and only what le_shell or le_tcl.so actually loads: the C++
# runtime, Tcl, zlib, and the GL dispatch (libglvnd) and X11
# client libraries, without which le_shell can't start even for a batch
# script. Never glibc (the ABI everything else depends on) or a GL driver:
# libglvnd loads the host's (Mesa or a vendor's) when a window opens.
# ldd asks the dynamic loader, through the binaries' own RPATH, so each is
# the copy the build tree runs with - not whichever the host's system
# directories happen to hold first.
set(bundled "^(libstdc\\+\\+|libgcc_s|libtcl8\\.6|libz|libGL|libOpenGL|libGLX|libGLdispatch|libX11|libxcb|libXau|libXdmcp|libbsd|libmd)\\.so")
set(resolved "")
foreach(binary "${LE_BUNDLE_SHELL}" "${LE_BUNDLE_TCL_MODULE}")
    execute_process(COMMAND ldd "${binary}" OUTPUT_VARIABLE ldd_output RESULT_VARIABLE ldd_result)
    if(NOT ldd_result EQUAL 0)
        message(FATAL_ERROR "bundle: ldd ${binary} failed:\n${ldd_output}")
    endif()
    string(REPLACE "\n" ";" ldd_lines "${ldd_output}")
    foreach(line IN LISTS ldd_lines)
        if(line MATCHES "^[ \t]*([^ \t]+) => not found")
            message(FATAL_ERROR "bundle: ${binary} needs ${CMAKE_MATCH_1}, which the loader can't find")
        elseif(line MATCHES "^[ \t]*([^ \t]+) => ([^ \t]+) \\(")
            set(soname "${CMAKE_MATCH_1}")
            set(library "${CMAKE_MATCH_2}")
            if(soname MATCHES "${bundled}")
                list(APPEND resolved "${soname}=${library}")
            endif()
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES resolved)

file(REMOVE_RECURSE "${prefix}/runtime" "${prefix}/licenses/runtime")
set(have_tcl FALSE)
foreach(entry IN LISTS resolved)
    string(REGEX MATCH "^([^=]+)=(.*)$" _ "${entry}")
    set(soname "${CMAKE_MATCH_1}")
    set(library "${CMAKE_MATCH_2}")
    file(INSTALL "${library}" DESTINATION "${prefix}/runtime/${soname}" FOLLOW_SYMLINK_CHAIN)
    if(soname MATCHES "^libtcl")
        set(have_tcl TRUE)
    endif()
endforeach()

# Each library's bundled dependencies, in runtime/<soname>/needs: the
# launcher takes those along with it, since a bundled library can need
# symbol versions only its own build of a dependency has (the toolchain's
# Tcl and a host's older zlib). The C++ runtime is left out:
# the launcher always takes the newer of the host's and the bundle's.
foreach(entry IN LISTS resolved)
    string(REGEX MATCH "^([^=]+)=(.*)$" _ "${entry}")
    set(soname "${CMAKE_MATCH_1}")
    set(library "${CMAKE_MATCH_2}")
    execute_process(COMMAND ldd "${library}" OUTPUT_VARIABLE ldd_output RESULT_VARIABLE ldd_result)
    set(needs "")
    if(ldd_result EQUAL 0)
        string(REPLACE "\n" ";" ldd_lines "${ldd_output}")
        foreach(line IN LISTS ldd_lines)
            if(line MATCHES "^[ \t]*([^ \t]+) => ")
                set(needed "${CMAKE_MATCH_1}")
                if(EXISTS "${prefix}/runtime/${needed}" AND NOT needed MATCHES "^(libstdc\\+\\+|libgcc_s)\\.so")
                    string(APPEND needs "${needed}\n")
                endif()
            endif()
        endforeach()
    endif()
    file(WRITE "${prefix}/runtime/${soname}/needs" "${needs}")
endforeach()

# libtcl finds its script library (init.tcl and the rest) where it was
# built to look, which is gone on another machine. Without a matching one,
# the host's Tcl has to do.
if(have_tcl)
    if(LE_BUNDLE_TCL_LIBRARY)
        file(INSTALL "${LE_BUNDLE_TCL_LIBRARY}/" DESTINATION "${prefix}/runtime/tcl-library")
        # le_shell looks for packages in tcl-library/tcl8. A package's name
        # is its path below that: platform/shell-1.1.4.tm is platform::shell.
        foreach(file IN LISTS LE_BUNDLE_TCL_PACKAGE_FILES)
            set(directory "${prefix}/runtime/tcl-library/tcl8")
            if(file MATCHES "/platform/shell-[^/]*$")
                string(APPEND directory "/platform")
            endif()
            file(INSTALL "${file}" DESTINATION "${directory}" FOLLOW_SYMLINK_CHAIN)
        endforeach()
        if(NOT LE_BUNDLE_TCL_PACKAGE_FILES MATCHES "/msgcat-")
            message(WARNING "bundle: Tcl's msgcat package wasn't found at configure time, "
                "so `clock format` won't work on a machine without Tcl 8.6")
        endif()
    else()
        file(GLOB tcl_runtime "${prefix}/runtime/libtcl*")
        file(REMOVE_RECURSE ${tcl_runtime})
        message(WARNING "bundle: no Tcl script library matching the linked libtcl was found at configure time, "
            "so libtcl isn't bundled - the bundle needs the host's Tcl 8.6")
    endif()
endif()

# The license files the rpm packages in ARGN list: each one's %license
# files, else its docs named like a license (tcl's license.terms).
function(le_rpm_license_files out)
    set(files "")
    foreach(package IN LISTS ARGN)
        foreach(query -qL -qd)
            execute_process(COMMAND "${le_rpm}" ${query} "${package}"
                OUTPUT_VARIABLE listed ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
            string(REPLACE "\n" ";" listed "${listed}")
            set(package_files "")
            foreach(file IN LISTS listed)
                get_filename_component(name "${file}" NAME)
                string(TOLOWER "${name}" name)
                if(EXISTS "${file}" AND NOT IS_DIRECTORY "${file}" AND (query STREQUAL "-qL" OR name MATCHES "copying|licen[cs]e|copyright"))
                    list(APPEND package_files "${file}")
                endif()
            endforeach()
            if(package_files)
                list(APPEND files ${package_files})
                break()
            endif()
        endforeach()
    endforeach()
    set(${out} "${files}" PARENT_SCOPE)
endfunction()

# The license files of the package that owns `path`, copied into `dest`;
# `found` says whether there were any. rpm gives a package's license files
# (le_rpm_license_files), else those of the other installed packages built
# from the same source package, whatever its version (libstdc++'s are
# libgcc's, libX11's libX11-common's), else what
# /usr/share/licenses/<package>/ holds without a package listing it, else
# a README of theirs with a copyright notice in it (libglvnd's).
# dpkg gives its /usr/share/doc/<package>/copyright. With a merged /usr,
# the package database may name /usr/lib where ldd says /lib, so both are
# tried.
function(le_copy_package_licenses path dest found)
    set(${found} FALSE PARENT_SCOPE)
    if(NOT EXISTS "${path}")
        return()
    endif()
    file(REAL_PATH "${path}" real)
    set(candidates "${path}" "${real}")
    foreach(candidate "${path}" "${real}")
        if(candidate MATCHES "^/(lib|lib64|bin|sbin)/")
            list(APPEND candidates "/usr${candidate}")
        elseif(candidate MATCHES "^/usr(/(lib|lib64|bin|sbin)/.*)$")
            list(APPEND candidates "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES candidates)
    find_program(le_rpm rpm)
    find_program(le_dpkg_query dpkg-query)
    set(files "")
    foreach(candidate IN LISTS candidates)
        if(le_rpm)
            execute_process(COMMAND "${le_rpm}" -qf --queryformat "%{NAME} %{SOURCERPM}\n" "${candidate}"
                OUTPUT_VARIABLE owners RESULT_VARIABLE result ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(result EQUAL 0 AND owners)
                string(REPLACE "\n" ";" owners "${owners}")
                set(packages "")
                set(sources "")
                foreach(owner IN LISTS owners)
                    if(owner MATCHES "^([^ ]+) (.+)-[^-]+-[^-]+\\.src\\.rpm$")
                        list(APPEND packages "${CMAKE_MATCH_1}")
                        list(APPEND sources "${CMAKE_MATCH_2}")
                    endif()
                endforeach()
                le_rpm_license_files(files ${packages})
                set(siblings "")
                if(NOT files AND sources)
                    execute_process(COMMAND "${le_rpm}" -qa --queryformat "%{NAME} %{SOURCERPM}\n"
                        OUTPUT_VARIABLE installed ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
                    string(REPLACE "\n" ";" installed "${installed}")
                    foreach(entry IN LISTS installed)
                        if(entry MATCHES "^([^ ]+) (.+)-[^-]+-[^-]+\\.src\\.rpm$")
                            set(name "${CMAKE_MATCH_1}")
                            set(source "${CMAKE_MATCH_2}")
                            list(FIND sources "${source}" source_at)
                            list(FIND packages "${name}" package_at)
                            if(source_at GREATER -1 AND package_at EQUAL -1)
                                list(APPEND siblings "${name}")
                            endif()
                        endif()
                    endforeach()
                    le_rpm_license_files(files ${siblings})
                endif()
                if(NOT files)
                    foreach(package IN LISTS packages siblings)
                        file(GLOB unlisted LIST_DIRECTORIES false "/usr/share/licenses/${package}/*")
                        list(APPEND files ${unlisted})
                    endforeach()
                endif()
                if(NOT files)
                    foreach(package IN LISTS packages siblings)
                        execute_process(COMMAND "${le_rpm}" -qd "${package}"
                            OUTPUT_VARIABLE listed ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
                        string(REPLACE "\n" ";" listed "${listed}")
                        foreach(file IN LISTS listed)
                            get_filename_component(name "${file}" NAME)
                            if(name MATCHES "^README" AND EXISTS "${file}" AND NOT IS_DIRECTORY "${file}")
                                file(READ "${file}" text)
                                string(TOLOWER "${text}" text)
                                if(text MATCHES "copyright")
                                    list(APPEND files "${file}")
                                endif()
                            endif()
                        endforeach()
                    endforeach()
                endif()
            endif()
        endif()
        if(NOT files AND le_dpkg_query)
            execute_process(COMMAND "${le_dpkg_query}" -S "${candidate}"
                OUTPUT_VARIABLE owners RESULT_VARIABLE result ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(result EQUAL 0 AND owners MATCHES "^([^\n]*): ")
                string(REPLACE ", " ";" packages "${CMAKE_MATCH_1}")
                foreach(package IN LISTS packages)
                    string(REGEX REPLACE ":.*$" "" package "${package}")
                    if(EXISTS "/usr/share/doc/${package}/copyright")
                        list(APPEND files "/usr/share/doc/${package}/copyright")
                    endif()
                endforeach()
            endif()
        endif()
        if(files)
            break()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES files)
    if(files)
        file(INSTALL ${files} DESTINATION "${dest}" FOLLOW_SYMLINK_CHAIN)
        set(${found} TRUE PARENT_SCOPE)
    endif()
endfunction()

set(missing_licenses "")
foreach(entry IN LISTS resolved)
    string(REGEX MATCH "^([^=]+)=(.*)$" _ "${entry}")
    set(soname "${CMAKE_MATCH_1}")
    if(IS_DIRECTORY "${prefix}/runtime/${soname}")
        le_copy_package_licenses("${CMAKE_MATCH_2}" "${prefix}/licenses/runtime/${soname}" found)
        if(NOT found)
            list(APPEND missing_licenses "${soname} (${CMAKE_MATCH_2})")
        endif()
    endif()
endforeach()
foreach(entry IN LISTS LE_BUNDLE_PACKAGE_LICENSES)
    string(REGEX MATCH "^([^=]+)=(.*)$" _ "${entry}")
    le_copy_package_licenses("${CMAKE_MATCH_2}" "${prefix}/licenses/${CMAKE_MATCH_1}" found)
    if(NOT found)
        list(APPEND missing_licenses "${CMAKE_MATCH_1} (${CMAKE_MATCH_2})")
    endif()
endforeach()
if(missing_licenses)
    list(JOIN missing_licenses ", " missing_text)
    if(LE_BUNDLE_LICENSES_REQUIRED)
        message(FATAL_ERROR "bundle: no license found for ${missing_text} (no rpm or dpkg package owns it)")
    endif()
    message(WARNING "bundle: no license found for ${missing_text}; licenses/ is incomplete")
endif()
