# The prebuilt SDK: what a project needs to build extensions WITHOUT a
# schema_ext.py against this build instead of compiling Layout Engine. An
# extension schema changes the core's generated code, so those still need a
# source build. Included by CMakeLists.txt once le_shell and le_tcl exist.
#
#   cmake --build <tree> --target le_sdk
#   cmake --install <tree> --component bundle --prefix <sdk>/bundle
#   cmake --install <tree> --component sdk --prefix <sdk>
#
# <sdk> then holds:
# - lib/liblayout_engine.a: every static library le_tcl links (api, io,
#   pipelines and the fetched libraries they use) plus le_tcl_shim.cpp,
#   merged into one archive; lib/liblayout_engine_gui.a: what le_shell
#   adds (gui, Dear ImGui, GLFW) plus le_shell.cpp (its main()); GoogleTest
#   for extensions' TESTS.
# - include/: src/'s headers and SWIG files, the generated headers, and the
#   third-party headers extension code may include (nlohmann json, Blend2D,
#   oneTBB, Dear ImGui, GoogleTest), with the include directories a build tree uses.
# - share/layout_engine/: cmake/le_extension_manifests.cmake,
#   cmake/le_extensions.cmake, codegen's extension_manifest.py and
#   scripts/generate_icons.py (GUI_ICONS), which LayoutEngineConfig.cmake
#   reuses.
# - sdk.json: its version and the compiler it needs, for `le`; docs/: the
#   SDK reference and the Tcl command reference.
# - lib/cmake/LayoutEngine/: LayoutEngineConfig.cmake (cmake/LayoutEngineConfig.cmake.in),
#   which checks the compiler matches this one, then builds the project's
#   extensions, le_tcl.so (SWIG run again over le_api.i with their TCL_SWIG
#   files) and le_shell, with bundle/'s runtime files beside them.
#
# A tree with extensions can't make one: their code would be in le_tcl and
# le_shell, and a schema in the generated headers.

if(NOT (SWIG_FOUND AND TCL_FOUND))
    return()
endif()

# le_shell.cpp and le_tcl_shim.cpp compiled for relinking. Their default
# paths name files beside the executable (find_resource looks there
# first), not this build tree's.
add_library(le_sdk_shell STATIC EXCLUDE_FROM_ALL src/tcl/le_shell.cpp)
add_dependencies(le_sdk_shell generate_le_shell_version)
target_include_directories(le_sdk_shell PRIVATE ${TCL_INCLUDE_PATH} ${PROJECT_BINARY_DIR}
    ${nlohmann_json_header_SOURCE_DIR})
target_link_libraries(le_sdk_shell PRIVATE api gui linenoise)
target_compile_definitions(le_sdk_shell PRIVATE
    LE_TCL_MODULE_DEFAULT_PATH="le_tcl.so"
    LE_TCL_PROCS_DEFAULT_PATH="le_tcl_procs.tcl"
    LE_EXTENSIONS_DEFAULT_PATH="extensions.json"
    LE_LAYOUT_ENGINE_VERSION="${PROJECT_VERSION}")
target_compile_options(le_sdk_shell PRIVATE ${LE_COMPILE_OPTIONS})

add_library(le_sdk_tcl_shim STATIC EXCLUDE_FROM_ALL src/tcl/le_tcl_shim.cpp)
target_include_directories(le_sdk_tcl_shim PRIVATE src/api src/tcl ${PROJECT_BINARY_DIR} ${TCL_INCLUDE_PATH})
target_link_libraries(le_sdk_tcl_shim PRIVATE api extension_sdk blend2d::blend2d fmt::fmt spdlog::spdlog)
target_compile_options(le_sdk_tcl_shim PRIVATE ${LE_COMPILE_OPTIONS})

# Every static library reachable from `roots` through their link
# dependencies, and the link items that aren't static libraries of this
# build (shared and system libraries, which the Config finds on the host).
function(le_sdk_link_closure roots out_static out_other)
    set(pending ${roots})
    set(seen "")
    set(static "")
    set(other "")
    while(pending)
        list(POP_FRONT pending item)
        if(item MATCHES "^\\$<LINK_ONLY:(.+)>$")
            set(item "${CMAKE_MATCH_1}")
        endif()
        if(item MATCHES "^::@" OR item STREQUAL "")
            continue()
        endif()
        if(NOT TARGET "${item}")
            if(NOT item IN_LIST other)
                list(APPEND other "${item}")
            endif()
            continue()
        endif()
        get_target_property(aliased "${item}" ALIASED_TARGET)
        if(aliased)
            set(item "${aliased}")
        endif()
        if(item IN_LIST seen)
            continue()
        endif()
        list(APPEND seen "${item}")
        get_target_property(type "${item}" TYPE)
        get_target_property(imported "${item}" IMPORTED)
        if(type STREQUAL "STATIC_LIBRARY")
            list(APPEND static "${item}")
        elseif(NOT type STREQUAL "INTERFACE_LIBRARY")
            list(APPEND other "${item}")
            continue()
        endif()
        get_target_property(interface_links "${item}" INTERFACE_LINK_LIBRARIES)
        if(interface_links)
            list(APPEND pending ${interface_links})
        endif()
        if(NOT imported AND NOT type STREQUAL "INTERFACE_LIBRARY")
            get_target_property(links "${item}" LINK_LIBRARIES)
            if(links)
                list(APPEND pending ${links})
            endif()
        endif()
    endwhile()
    set(${out_static} "${static}" PARENT_SCOPE)
    set(${out_other} "${other}" PARENT_SCOPE)
endfunction()

le_sdk_link_closure("le_sdk_tcl_shim;api;pipelines;io" le_sdk_engine_libs le_sdk_engine_other)
le_sdk_link_closure("le_sdk_shell;gui" le_sdk_gui_all le_sdk_gui_other)
set(le_sdk_gui_libs "")
foreach(lib IN LISTS le_sdk_gui_all)
    if(NOT lib IN_LIST le_sdk_engine_libs)
        list(APPEND le_sdk_gui_libs ${lib})
    endif()
endforeach()
message(STATUS "SDK engine archive: ${le_sdk_engine_libs}")
message(STATUS "SDK GUI archive: ${le_sdk_gui_libs}")
message(STATUS "SDK host libraries: ${le_sdk_engine_other};${le_sdk_gui_other}")

# One archive from several (GNU ar's MRI script, which keeps same-named
# members of different libraries).
set(le_sdk_dir ${PROJECT_BINARY_DIR}/sdk)
function(le_sdk_merged_archive name libs)
    set(script "create ${le_sdk_dir}/lib${name}.a\n")
    foreach(lib IN LISTS libs)
        string(APPEND script "addlib $<TARGET_LINKER_FILE:${lib}>\n")
    endforeach()
    string(APPEND script "save\nend\n")
    file(GENERATE OUTPUT ${le_sdk_dir}/lib${name}.mri CONTENT "${script}")
    add_custom_command(
        OUTPUT ${le_sdk_dir}/lib${name}.a
        COMMAND ${CMAKE_COMMAND} -E rm -f ${le_sdk_dir}/lib${name}.a
        COMMAND ${CMAKE_COMMAND} -DAR=${CMAKE_AR} -DSCRIPT=${le_sdk_dir}/lib${name}.mri -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/le_sdk_merge.cmake
        DEPENDS ${libs} ${le_sdk_dir}/lib${name}.mri
        COMMENT "Merging the SDK's lib${name}.a"
        VERBATIM)
endfunction()
le_sdk_merged_archive(layout_engine "${le_sdk_engine_libs}")
le_sdk_merged_archive(layout_engine_gui "${le_sdk_gui_libs}")

# The compiler and C++ runtime ABI an extension must be built with: the
# archives hold C++ code using the standard library's types across their
# interfaces, so the extension's compiler must be the same family and
# major version, with the same std::string ABI.
string(REGEX MATCH "^[0-9]+" le_sdk_compiler_major "${CMAKE_CXX_COMPILER_VERSION}")
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <string>\n#if !_GLIBCXX_USE_CXX11_ABI\n#error old ABI\n#endif\nint main() {}" LE_SDK_CXX11_ABI)
set(LE_SDK_CXX11_ABI_VALUE 0)
if(LE_SDK_CXX11_ABI)
    set(LE_SDK_CXX11_ABI_VALUE 1)
endif()
configure_file(cmake/LayoutEngineConfig.cmake.in ${le_sdk_dir}/LayoutEngineConfig.cmake @ONLY)
# The same for `le`, which picks a matching compiler before configuring.
file(CONFIGURE OUTPUT ${le_sdk_dir}/sdk.json CONTENT "{
  \"format\": 1,
  \"layout_engine\": \"${PROJECT_VERSION}\",
  \"extension_api\": ${LE_EXTENSION_API_VERSION},
  \"compiler_id\": \"${CMAKE_CXX_COMPILER_ID}\",
  \"compiler_major\": ${le_sdk_compiler_major}
}
")
include(CMakePackageConfigHelpers)
write_basic_package_version_file(${le_sdk_dir}/LayoutEngineConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY ExactVersion ARCH_INDEPENDENT)

add_custom_target(le_sdk DEPENDS ${le_sdk_dir}/liblayout_engine.a ${le_sdk_dir}/liblayout_engine_gui.a
    le_shell le_tcl gtest gtest_main)

# --- install: `cmake --install <tree> --component sdk` after building le_sdk ---
install(CODE "
    if(NOT \"${LE_EXTENSIONS}\" STREQUAL \"\")
        message(FATAL_ERROR \"the SDK must come from a tree without extensions (LE_EXTENSION_DIRS lists ${LE_EXTENSIONS})\")
    endif()
    if(NOT EXISTS \"${le_sdk_dir}/liblayout_engine_gui.a\")
        message(FATAL_ERROR \"build the le_sdk target before installing the sdk component\")
    endif()" COMPONENT sdk)
install(FILES ${le_sdk_dir}/liblayout_engine.a ${le_sdk_dir}/liblayout_engine_gui.a
    $<TARGET_LINKER_FILE:gtest> $<TARGET_LINKER_FILE:gtest_main>
    DESTINATION lib COMPONENT sdk)
install(DIRECTORY src/ DESTINATION include/src COMPONENT sdk
    FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h" PATTERN "*.inc" PATTERN "*.i"
    PATTERN "tests" EXCLUDE PATTERN "lefdef" EXCLUDE)
install(DIRECTORY ${LE_GENERATED_DIR}/ DESTINATION include/generated COMPONENT sdk
    FILES_MATCHING PATTERN "*.hpp" PATTERN "*.inc" PATTERN "*.i"
    PATTERN "extensions" EXCLUDE)
install(FILES ${nlohmann_json_header_SOURCE_DIR}/json.hpp DESTINATION include/third_party/json COMPONENT sdk)
get_target_property(le_sdk_blend2d_includes blend2d INTERFACE_INCLUDE_DIRECTORIES)
foreach(dir IN LISTS le_sdk_blend2d_includes)
    string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" dir "${dir}")
    if(IS_DIRECTORY "${dir}/blend2d")
        install(DIRECTORY ${dir}/ DESTINATION include/third_party/blend2d COMPONENT sdk
            FILES_MATCHING PATTERN "*.h")
    endif()
endforeach()
# oneTBB's headers, the ones the bundled libtbb.so was built with (le::tbb).
get_target_property(le_sdk_tbb_includes TBB::tbb INTERFACE_INCLUDE_DIRECTORIES)
set(le_sdk_tbb_header_dir "")
foreach(dir IN LISTS le_sdk_tbb_includes)
    string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" dir "${dir}")
    if(NOT le_sdk_tbb_header_dir AND EXISTS "${dir}/oneapi/tbb.h")
        set(le_sdk_tbb_header_dir "${dir}")
    endif()
endforeach()
if(NOT le_sdk_tbb_header_dir)
    message(FATAL_ERROR "the SDK needs oneTBB's headers, but TBB::tbb's include directories (${le_sdk_tbb_includes}) have no oneapi/tbb.h")
endif()
install(DIRECTORY ${le_sdk_tbb_header_dir}/oneapi ${le_sdk_tbb_header_dir}/tbb DESTINATION include/third_party/tbb COMPONENT sdk)
install(DIRECTORY ${imgui_SOURCE_DIR}/ DESTINATION include/third_party/imgui COMPONENT sdk
    FILES_MATCHING PATTERN "*.h" PATTERN "examples" EXCLUDE PATTERN "misc" EXCLUDE PATTERN "docs" EXCLUDE)
install(DIRECTORY ${googletest_SOURCE_DIR}/googletest/include/ DESTINATION include/third_party/gtest COMPONENT sdk)
install(FILES cmake/le_extension_manifests.cmake cmake/le_extensions.cmake
    DESTINATION share/layout_engine/cmake COMPONENT sdk)
install(FILES codegen/codegen/__init__.py codegen/codegen/extension_manifest.py
    DESTINATION share/layout_engine/codegen/codegen COMPONENT sdk)
install(FILES scripts/generate_icons.py DESTINATION share/layout_engine/scripts COMPONENT sdk)
install(FILES ${le_sdk_dir}/LayoutEngineConfig.cmake ${le_sdk_dir}/LayoutEngineConfigVersion.cmake
    DESTINATION lib/cmake/LayoutEngine COMPONENT sdk)
install(FILES ${le_sdk_dir}/sdk.json DESTINATION . COMPONENT sdk)
# The extension author's references (an AI agent's too: AGENTS.md points here).
install(FILES docs/EXTENSION_SDK.md docs/SCHEMA.md docs/TCL_COMMANDS.md DESTINATION docs COMPONENT sdk)
