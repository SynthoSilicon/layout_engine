cmake_minimum_required(VERSION 3.21)

project(layout_engine_backend VERSION 0.3.1 LANGUAGES C CXX)

# The extension SDK's version (src/extension/le/extension.hpp): bumped on any
# breaking change to it, and checked against each extension's manifest.
set(LE_EXTENSION_API_VERSION 1)
set(LE_EXTENSION_DIRS "" CACHE STRING
    "Extension directories (each with an le_extension.toml) to build into le_shell/le_tcl, ;-separated")

# Profile: a Release build with debug info and Tracy instrumentation
# (LE_ENABLE_TRACY below defaults ON only for it), for profiling with the
# Tracy viewer. Release and Debug builds carry no instrumentation.
# project() leaves an empty entry for a custom build type, so fill it in
# while it's still empty, keeping any value set on the command line.
foreach(lang C CXX)
    if(NOT CMAKE_${lang}_FLAGS_PROFILE)
        set(CMAKE_${lang}_FLAGS_PROFILE "${CMAKE_${lang}_FLAGS_RELEASE} -g" CACHE STRING "${lang} flags for the Profile build type" FORCE)
    endif()
endforeach()
foreach(kind EXE SHARED MODULE)
    if(NOT CMAKE_${kind}_LINKER_FLAGS_PROFILE)
        set(CMAKE_${kind}_LINKER_FLAGS_PROFILE "${CMAKE_${kind}_LINKER_FLAGS_RELEASE}" CACHE STRING "Linker flags for the Profile build type" FORCE)
    endif()
endforeach()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Nothing here or in the fetched dependencies uses C++ modules; scanning for
# them would make a Clang build need clang-scan-deps.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Compile options for Layout Engine's own code and extensions' (never its
# fetched dependencies'): a non-void function falling off its end is an
# error, since an optimised build can drop its epilogue and crash far from
# the cause. Applied PRIVATE to every target this file defines, at its end,
# and by le_add_extension().
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(LE_COMPILE_OPTIONS -Werror=return-type)
else()
    set(LE_COMPILE_OPTIONS "")
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
cmake_policy(SET CMP0135 NEW)

# A sanitizer tree: LE_SANITIZER=thread, address or undefined instruments
# everything this build compiles, fetched dependencies included (set before
# any of them). A thread tree also builds oneTBB from source with TSan (see
# the oneTBB block below): a prebuilt libtbb hides its synchronization from
# TSan, which then reports every hand-off through the flow graph as a race.
set(LE_SANITIZER "" CACHE STRING "Sanitizer to build with: thread, address or undefined (empty for none)")
set_property(CACHE LE_SANITIZER PROPERTY STRINGS "" thread address undefined)
if(LE_SANITIZER)
    if(NOT LE_SANITIZER MATCHES "^(thread|address|undefined)$")
        message(FATAL_ERROR "LE_SANITIZER must be thread, address or undefined, not '${LE_SANITIZER}'")
    endif()
    add_compile_options(-fsanitize=${LE_SANITIZER} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${LE_SANITIZER})
endif()

# le_tcl (below) is a shared module (le_tcl.so) that statically links
# io/render/api/lef_lib - on Linux, a static library linked into a .so
# needs to have been compiled with -fPIC, or the final link fails with
# "relocation ... can not be used when making a shared object; recompile
# with -fPIC". Applying it globally is simplest.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(ENABLE_COVERAGE "Instrument every first-party target with Clang source-based line+branch coverage" OFF)

if(ENABLE_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ENABLE_COVERAGE uses -fprofile-instr-generate, which requires Clang; found ${CMAKE_CXX_COMPILER_ID}. On GCC/Linux use --coverage + gcov/lcov instead.")
    endif()

    find_program(LLVM_PROFDATA_EXE llvm-profdata)
    find_program(LLVM_COV_EXE llvm-cov)
    if(NOT LLVM_PROFDATA_EXE OR NOT LLVM_COV_EXE)
        message(FATAL_ERROR "ENABLE_COVERAGE requires llvm-profdata and llvm-cov (on PATH)")
    endif()

    # Clang's profiling runtime is a separate package on some distributions
    # (Ubuntu's libclang-rt-<N>-dev); without it every link fails. Another
    # copy of the same LLVM version's runtime can stand in, through
    # -resource-dir=<its lib/clang/N> in the CMAKE_*_LINKER_FLAGS. Linking
    # a program finds it wherever that Clang's layout puts it; the check
    # reruns on every configure, so installing the runtime is enough.
    include(CheckCXXSourceCompiles)
    unset(LE_CLANG_PROFILE_RUNTIME_LINKS CACHE)
    set(CMAKE_REQUIRED_LINK_OPTIONS -fprofile-instr-generate)
    check_cxx_source_compiles("int main() { return 0; }" LE_CLANG_PROFILE_RUNTIME_LINKS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NOT LE_CLANG_PROFILE_RUNTIME_LINKS)
        message(FATAL_ERROR "ENABLE_COVERAGE: ${CMAKE_CXX_COMPILER} can't link with -fprofile-instr-generate, so its profiling runtime is missing - install it (e.g. libclang-rt-<version>-dev) or link with -resource-dir=<another copy's lib/clang/<version>>")
    endif()
endif()

function(le_enable_coverage_instrumentation target)
    if(ENABLE_COVERAGE)
        target_compile_options(${target} PRIVATE -fprofile-instr-generate -fcoverage-mapping -g -O0)
        target_link_options(${target} PRIVATE -fprofile-instr-generate)
    endif()
endfunction()

include(ExternalProject)
include(FetchContent)
include(cmake/le_fetch_cache.cmake)

# The vendored LEF/DEF parsers build in source, so ExternalProject's stamps
# in the build tree can outlive what they built: a replaced or cleaned source
# tree has no outputs, yet the stamps say the build is done. With any output
# missing, forget the stamps so the next build runs those steps again.
foreach(lefdef_lib lef def)
    set(lefdef_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/${lefdef_lib}")
    foreach(lefdef_output lib/lib${lefdef_lib}.a bin/${lefdef_lib}diff include/${lefdef_lib}rReader.hpp)
        if(NOT EXISTS "${lefdef_dir}/${lefdef_output}")
            file(REMOVE_RECURSE "${CMAKE_CURRENT_BINARY_DIR}/${lefdef_lib}_lib-prefix/src/${lefdef_lib}_lib-stamp")
            break()
        endif()
    endforeach()
endforeach()

# --- Vendored LEF parser (src/lefdef/lef) ---
# Built via its own Makefile; produces liblef.a and generates lefdef/lef/include/*.h.
# The DEF parser (src/lefdef/def) is vendored alongside it - see def_lib below.
ExternalProject_Add(
    lef_lib
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef
    CONFIGURE_COMMAND ""
    # -j1 and a cleared MAKEFLAGS are required: this vendored recursive
    # Makefile's `all: install release` traverses the same subdirectories
    # twice and isn't safe under an inherited parallel jobserver (races on
    # shared bison-generated lef.tab.c and on liblef.a itself).
    # CXXFLAGS/CFLAGS=-fPIC: template.mk's Linux branch doesn't set either,
    # so they pass through from this env untouched, same as the
    # CMAKE_POSITION_INDEPENDENT_CODE setting above and for the same
    # reason - le_tcl.so statically links liblef.a, which GNU ld (Linux)
    # refuses without -fPIC object code.
    # CC/CXX/AR on make's command line override template.mk's hard-coded
    # gcc/g++ and make's default ar, so these libraries build with the same
    # toolchain as the rest.
    BUILD_COMMAND ${CMAKE_COMMAND} -E env --unset=MAKEFLAGS --unset=MFLAGS CXXFLAGS=-fPIC CFLAGS=-fPIC make -j1 CC=${CMAKE_C_COMPILER} CXX=${CMAKE_CXX_COMPILER} AR=${CMAKE_AR}
    INSTALL_COMMAND ""
    BUILD_IN_SOURCE 1
    # lefdiff (the LEF round-trip fidelity check) is also a
    # side effect of this same build - the vendored top-level Makefile's
    # own BUILD_ORDER already includes it (and lefwrite) alongside lef/
    # clef/lefrw, so no separate build step is needed, just tracking it as
    # a real byproduct.
    BYPRODUCTS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/lib/liblef.a"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/bin/lefdiff"
)

# Wrapping liblef.a as a proper IMPORTED target (rather than a raw file path
# in target_link_libraries) lets CMake re-order/re-emit it correctly for
# each generator's actual linker - a raw path is just inserted verbatim
# wherever it falls in topological order. GNU ld does one left-to-right
# pass, so an archive placed before the objects that need its symbols fails
# with "undefined reference" for every LefDefParser:: symbol.
add_library(lef_static STATIC IMPORTED)
set_target_properties(lef_static PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/lib/liblef.a")
add_dependencies(lef_static lef_lib)

# --- Vendored DEF parser (src/lefdef/def) ---
# Mirrors lef_lib above exactly - same vendored Si2 distribution shape
# (def/def/Makefile's own LIBTARGET = libdef.a, installed to
# def/lib/libdef.a + def/include/*.hpp, same -j1/cleared-MAKEFLAGS/-fPIC
# gotcha, same BUILD_ORDER-driven defdiff byproduct at def/bin/defdiff
# for round-trip fidelity testing, same reason for IMPORTED wrapping
# over a raw archive path).
ExternalProject_Add(
    def_lib
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def
    CONFIGURE_COMMAND ""
    BUILD_COMMAND ${CMAKE_COMMAND} -E env --unset=MAKEFLAGS --unset=MFLAGS CXXFLAGS=-fPIC CFLAGS=-fPIC make -j1 CC=${CMAKE_C_COMPILER} CXX=${CMAKE_CXX_COMPILER} AR=${CMAKE_AR}
    INSTALL_COMMAND ""
    BUILD_IN_SOURCE 1
    BYPRODUCTS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/lib/libdef.a"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/bin/defdiff"
)

add_library(def_static STATIC IMPORTED)
set_target_properties(def_static PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/lib/libdef.a")
add_dependencies(def_static def_lib)

# --- Third-party dependencies ---
# fmt is pinned via a hard-required exact-version find_package (not the
# "prefer system, else fetch" pattern spdlog below still uses) -
# required by the slang dependency further down (SystemVerilog/Verilog
# reader): a CMake target name
# is process-global, so this project's own fmt::fmt and slang's own
# internal fmt::fmt lookup (it declares its own FetchContent dependency
# on fmt, gated at >= 12.1) must resolve to the *same* target or one
# add_library() collides with the other. An unversioned/loosely-versioned
# find_package(fmt) is at the mercy of whatever happens to be installed
# system-wide (this dev machine's system fmt is 9.1.0) - EXACT here
# guarantees this project's own fmt::fmt is always *this* FetchContent-
# built 11.0.2, regardless of host environment, which is what lets the
# FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER override on the slang block
# below correctly dedupe slang's own fmt redeclaration against this one
# rather than either silently using a wrong system version or trying to
# build a second, colliding copy.
find_package(fmt 11.0.2 EXACT CONFIG QUIET)
if(NOT fmt_FOUND)
    le_fetch_declare(fmt URL https://github.com/fmtlib/fmt/archive/refs/tags/11.0.2.zip)
    FetchContent_MakeAvailable(fmt)
endif()

# spdlog falls back to FetchContent (same pattern as googletest/
# googlebenchmark below) when no system install is found - it doesn't
# ship in RHEL8 BaseOS/AppStream/CRB by default. Ubuntu (where find_package
# already succeeds via apt) is unaffected - this only activates when the
# system copy is missing.
#
# Version-gated at >= 1.14 (not a plain unversioned find_package) for a
# reason discovered only after fmt above was pinned EXACT/deterministic
# (see that block's own comment): a *precompiled* system spdlog package
# (this dev machine's is 1.12.0, a real .so) bakes in whichever fmt ABI
# it happened to be built against (this machine's system fmt 9.1.0) into
# its own compiled symbol names (fmt::v9::... vs our fmt::v11::...) -
# linking it against this project's own, differently-versioned fmt::fmt
# fails at *link* time (undefined reference to spdlog::details::log_msg
# constructors, header-level usage compiled fine) even though it never
# had this problem before fmt's own version was pinned deterministically.
# Requiring a floor the system package doesn't meet forces this project's
# own FetchContent-built spdlog every time, built fresh against whatever
# fmt::fmt this project actually uses (SPDLOG_FMT_EXTERNAL=ON below) -
# consistent, reproducible, and no longer at the mercy of whatever
# unrelated fmt version happened to compile the host's system package.
find_package(spdlog 1.14 CONFIG QUIET)
if(NOT spdlog_FOUND)
    # Without this, spdlog vendors its own internal fmt copy, conflicting
    # with the many targets in this file that link fmt::fmt directly.
    set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)
    le_fetch_declare(spdlog URL https://github.com/gabime/spdlog/archive/refs/tags/v1.14.1.zip)
    FetchContent_MakeAvailable(spdlog)
endif()

# --- slang (SystemVerilog/Verilog frontend for io's netlist/RTL
# reader, src/io/sv_reader.cpp). Pinned to the v11.0 tagged release (not
# master) - unlike Blend2D/AsmJit above, slang publishes real tags, so it
# follows fmt/spdlog's pin-to-release-zip convention instead. No
# find_package fallback of our own (unlikely to be a preinstalled system
# package on any target platform, including the Rocky 8 rootless build) -
# straight to FetchContent, same as Blend2D. slang builds one single
# CMake target, slang::slang (its own source/CMakeLists.txt does
# add_library(slang_slang ...) + ALIAS) - there is no separate
# syntax-only sub-target; "syntax-only vs full elaboration" is a choice
# of which slang API the reader calls, not a link-time one.
#
# slang's own external/CMakeLists.txt declares its *own* "fmt"
# FetchContent dependency, gated at >= 12.1 via FIND_PACKAGE_ARGS (CMake
# 3.24+'s FetchContent+find_package integration - tries find_package()
# first, falling back to fetching its own copy). Bumping this whole
# project's fmt to 12.1 to satisfy that floor was tried and reverted: fmt
# 12.x renamed/removed fmt::basic_format_string, which both the system
# spdlog package on this dev machine (1.12.0) *and* the newest spdlog
# release this project could pin to (1.14.1) still reference - a real
# compile break neither this project nor slang's own vendored dependency
# graph has a ready answer for yet. Since slang's actual behavior is to
# *always* end up with some real fmt >= 12.1 one way or another
# (reusing a satisfying system/already-available one, or fetching its
# pinned 12.1.0 otherwise) - there's no lower version we can hand it that
# it will just accept - FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER instead
# forces its FIND_PACKAGE_ARGS-decorated redeclaration of "fmt" back to
# plain FetchContent name-based dedup: since this project's own fmt block
# above is now *guaranteed* (EXACT-pinned find_package) to have already
# declared and populated "fmt" as 11.0.2 by the time this line runs,
# slang's own FetchContent_MakeAvailable(fmt) call becomes a no-op reuse
# of that already-populated 11.0.2, rather than either colliding with it
# or fetching a second, separately-versioned copy. slang's source is
# nominally tested against 12.1, so building it against 11.0.2 depends on
# slang's use of fmt being API-compatible across that gap; it is, as far
# as this build goes.
set(FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER)
set(SLANG_INCLUDE_TESTS OFF CACHE BOOL "" FORCE)
set(SLANG_INCLUDE_TOOLS OFF CACHE BOOL "" FORCE)
# slang also declares mimalloc itself. FetchContent's first declaration of a
# name wins, so declaring it here, at the tag slang pins, lets `le` projects
# share its source like every other dependency's; slang still makes it
# available with its own options. The check below the slang block keeps
# the tag in step with slang's.
set(LE_SLANG_MIMALLOC_TAG v3.3.2)
le_fetch_declare(
    mimalloc
    URL https://github.com/microsoft/mimalloc/archive/refs/tags/${LE_SLANG_MIMALLOC_TAG}.tar.gz
)
le_fetch_declare(
    slang
    URL https://github.com/MikePopoloski/slang/archive/refs/tags/v11.0.zip
)
FetchContent_MakeAvailable(slang)
file(READ "${slang_SOURCE_DIR}/external/CMakeLists.txt" slang_external)
if(NOT slang_external MATCHES "mimalloc\\.git[ \t\r\n]+GIT_TAG[ \t]+${LE_SLANG_MIMALLOC_TAG}[ \t\r\n]")
    message(FATAL_ERROR "slang no longer pins mimalloc ${LE_SLANG_MIMALLOC_TAG} (see ${slang_SOURCE_DIR}/external/CMakeLists.txt) - "
        "set LE_SLANG_MIMALLOC_TAG to the tag it uses")
endif()

# find_package(Boost REQUIRED) runs *after* the slang block above - the mirror image
# of the fmt situation: slang's own external/CMakeLists.txt does its own
# internal find_package(Boost 1.87.0 CONFIG QUIET), and only when that
# fails (this dev machine's system Boost is 1.83.0 - too old to satisfy
# 1.87.0, though functionally almost certainly fine for what slang
# actually uses it for, an unordered_flat_map-style header) does it
# define its own vendored fallback, add_library(Boost::headers ALIAS
# boost_unordered) - unlike fmt, there's no version we can bump our own
# Boost pin to (it's a real system package, not FetchContent-managed
# here), so the two can't be made to share one real target the way fmt's
# two consumers now do. Running slang's block first lets its own
# fallback claim Boost::headers while nothing else has - the real
# upstream Boost CMake package's own target-definition logic (which our
# own find_package(Boost REQUIRED) below triggers) guards each target
# with if(NOT TARGET ...) before defining it, so it cleanly skips
# redefining the one slang's fallback already created, rather than
# colliding with it the way this failed when the order was reversed.
find_package(Boost REQUIRED)

le_fetch_declare(
    googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.zip
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

le_fetch_declare(
    googlebenchmark
    URL https://github.com/google/benchmark/archive/refs/tags/v1.9.1.zip
)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googlebenchmark)

# --- Blend2D (the Rasterize/Compose backend - see
# rasterize_blend2d_stage.hpp's own doc comment) + its own required
# AsmJit dependency (Blend2D's JIT-compiled rendering pipelines need it;
# its own CMakeLists.txt looks for a sibling/vendored `3rdparty/asmjit`
# directory via the ASMJIT_DIR cache variable, auto-detected only if not
# already set - see the block below).
#
# Neither project publishes tagged releases (blend2d/blend2d and
# asmjit/asmjit have no tags on GitHub, development happens
# directly on `master`) - pinned to a specific commit SHA each instead of
# the `URL .../refs/tags/vX.Y.Z.zip` convention every other FetchContent
# dependency in this file uses, via GitHub's own "archive of one commit"
# zip URL (same mechanism, just a commit hash instead of a tag name).
#
# AsmJit is fetched via FetchContent_Populate (NOT FetchContent_MakeAvailable)
# deliberately - it only needs to be *present on disk* here, not built as
# its own top-level subdirectory: Blend2D's own CMakeLists.txt does its
# own `add_subdirectory(${ASMJIT_DIR} ...)` internally once ASMJIT_DIR is
# set, so calling MakeAvailable(asmjit) ourselves as well would add the
# same source directory to the build twice - a real CMake error, not just
# redundant work.
le_fetch_declare(
    asmjit
    URL https://github.com/asmjit/asmjit/archive/e24347521858616d2d070375ad0d52512e6e44ba.zip
)
FetchContent_GetProperties(asmjit)
if(NOT asmjit_POPULATED)
    FetchContent_Populate(asmjit)
endif()
set(ASMJIT_DIR "${asmjit_SOURCE_DIR}" CACHE PATH "Location of 'asmjit' (fetched, see the Blend2D block above)")

set(BLEND2D_STATIC ON CACHE BOOL "" FORCE)
set(BLEND2D_TEST OFF CACHE BOOL "" FORCE)
le_fetch_declare(
    blend2d
    URL https://github.com/blend2d/blend2d/archive/58ca9460b4138af6e793184682e9324e0a8053b2.zip
)
FetchContent_MakeAvailable(blend2d)

# --- oneTBB (src/pipelines' flow graph; `api` depends on it
# unconditionally - see le_handle.hpp). REQUIRED: api - and therefore le_tcl, le_shell,
# backend_tests - can't build without it. Both Docker-based Linux paths
# provide it (Dockerfile.linux-ci's `libtbb-dev` package - Ubuntu 24.04's
# has real CMake config support; Dockerfile.linux-release's `tbb` stage
# builds oneTBB from source, since Rocky 8's dnf `tbb-devel` predates that
# support); le's toolchain (toolchain/pixi.toml) has tbb-devel. A TSan
# tree builds the same release from source instead, instrumented. ---
if(LE_SANITIZER STREQUAL "thread")
    set(TBB_TEST OFF CACHE BOOL "" FORCE)
    set(TBB_STRICT OFF CACHE BOOL "" FORCE)
    set(TBB_SANITIZE thread CACHE STRING "" FORCE)
    le_fetch_declare(
        onetbb
        URL https://github.com/uxlfoundation/oneTBB/archive/refs/tags/v2021.11.0.tar.gz
        URL_HASH SHA256=782ce0cab62df9ea125cdea253a50534862b563f1d85d4cda7ad4e77550ac363
    )
    FetchContent_MakeAvailable(onetbb)
else()
    find_package(TBB REQUIRED CONFIG)
endif()

# Tracy - the sibling oneTBB_test project's own src/core.hpp (copied into
# src/pipelines/tbb_core.hpp) hard-depends on its ZoneScoped/ZoneName/
# ZoneText/FrameMark profiling macros. Pinned to v0.13.1 to match that
# project's own CMakeLists.txt (kept in lockstep with the Tracy GUI
# viewer's protocol version).
#
# LE_ENABLE_TRACY defaults ON only for the Profile build type (see the top of
# this file); any build can still set it explicitly.
if(CMAKE_BUILD_TYPE STREQUAL "Profile")
    set(LE_TRACY_DEFAULT ON)
else()
    set(LE_TRACY_DEFAULT OFF)
endif()
option(LE_ENABLE_TRACY "Enable Tracy profiling instrumentation" ${LE_TRACY_DEFAULT})
set(TRACY_ENABLE ${LE_ENABLE_TRACY} CACHE BOOL "" FORCE)
le_fetch_declare(
    tracy
    URL https://github.com/wolfpld/tracy/archive/refs/tags/v0.13.1.zip
)
FetchContent_MakeAvailable(tracy)
# Compile Tracy's own client without its internal asserts. Its network-
# discovery broadcast (every 3s) asserts `activeTime >= 0`, computed from
# the wall clock - which steps backwards under WSL when it resyncs with
# the host, aborting whichever process has been running over 3s (seen as
# random "Subprocess aborted" ctest failures after a test had already
# passed). A negative active time is harmless to the viewer; the abort
# isn't. PRIVATE, so only TracyClient's own TU is affected.
if(TARGET TracyClient)
    target_compile_definitions(TracyClient PRIVATE NDEBUG)
endif()

# --- GLFW + Dear ImGui - a native window showing le_shell's own rendered
# pixel buffer, suited to the CPU-only Linux-VM deploy target (ImGui's
# per-frame draw-call count is tiny). Unconditional -
# le_shell's own `show_gui` command requires this. GLFW is a normal
# CMake package (find_package fallback to FetchContent, same pattern as
# fmt/spdlog above); Dear ImGui ships no CMake project of its own, so
# it's fetched as plain source and given a hand-declared library target
# (imgui_lib) near the rest of this project's own library targets below,
# not here. ---
find_package(glfw3 3.3 CONFIG QUIET)
if(NOT glfw3_FOUND)
    set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
    # GLFW_BUILD_WAYLAND OFF - on Linux, GLFW's own CMake unconditionally
    # tries to configure a Wayland backend alongside X11 and hard-errors
    # ("Failed to find wayland-scanner") if wayland-scanner isn't on the
    # system, even though this project only ever needs X11 (le_gui's own
    # GLFW usage has no Wayland-specific code), as on the X11-only
    # Dockerfile.linux-ci/Dockerfile.linux-release images, which don't
    # install Wayland dev packages on purpose. GLFW_BUILD_X11 stays at its own default (ON).
    set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
    le_fetch_declare(glfw URL https://github.com/glfw/glfw/archive/refs/tags/3.5.1.zip)
    FetchContent_MakeAvailable(glfw)
endif()

# The `docking` branch, not a tagged mainline release - window docking
# (drag a panel to split/tab/rearrange it - see src/gui/le_gui.cpp's own
# dockspace comment) is a long-lived feature branch upstream, not merged
# to master. Pinned to a specific commit (not a moving branch ref) for
# reproducible builds, same as every other FetchContent dependency above
# being pinned to a specific tag/version - bump this by hand (check
# https://github.com/ocornut/imgui/commits/docking) when a newer commit
# is wanted, same as bumping any other pinned dependency version.
le_fetch_declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG fd13a1e8923a0a7077b404fc36fd063b25a0c0b5 # docking branch, 2026-09-01
)
FetchContent_MakeAvailable(imgui)

# nlohmann/json - the settings file (settings.cpp's
# le_save_settings/le_load_settings) and the saved session (session.cpp). The release's own
# single-header amalgamation, pinned by version, same loose-file
# DOWNLOAD_NO_EXTRACT treatment as portable-file-dialogs below.
le_fetch_declare(
    nlohmann_json_header
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.hpp
    URL_HASH SHA256=9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6
    DOWNLOAD_NO_EXTRACT TRUE
)
FetchContent_MakeAvailable(nlohmann_json_header)
# Its license text for the release bundle (cmake/bundle_licenses.cmake):
# the header carries only an SPDX line. CMake tries the second address when
# the first fails, as raw.githubusercontent.com does under load.
le_fetch_declare(
    nlohmann_json_license
    URL https://raw.githubusercontent.com/nlohmann/json/v3.11.3/LICENSE.MIT
        https://cdn.jsdelivr.net/gh/nlohmann/json@v3.11.3/LICENSE.MIT
    URL_HASH SHA256=86b998c792894ccb911a1cb7994f7a9652894e7a094c0b5e45be2f553f45cf14
    DOWNLOAD_NO_EXTRACT TRUE
)
FetchContent_MakeAvailable(nlohmann_json_license)

# zstd - block compression for the native database file format
# (src/io/native_format.cpp). Pinned release
# tarball; zstd's CMake project lives under build/cmake. Static library
# only - no programs, tests or shared build.
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
le_fetch_declare(
    zstd
    URL https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
    URL_HASH SHA256=8c29e06cf42aacc1eafc4077ae2ec6c6fcb96a626157e0593d5e82a34fd403c1
    SOURCE_SUBDIR build/cmake
)
FetchContent_MakeAvailable(zstd)

# portable-file-dialogs - le_gui's Settings panel's Save As/Load dialogs.
# Header-only; at runtime it drives the platform's own dialog
# (zenity/kdialog) - no build-time GTK/Qt dependency. Pinned to a commit,
# with a second address like the license above.
le_fetch_declare(
    portable_file_dialogs_header
    URL https://raw.githubusercontent.com/samhocevar/portable-file-dialogs/7f852d88a480020d7f91957cbcefe514fc95000c/portable-file-dialogs.h
        https://cdn.jsdelivr.net/gh/samhocevar/portable-file-dialogs@7f852d88a480020d7f91957cbcefe514fc95000c/portable-file-dialogs.h
    URL_HASH SHA256=5cb1e6e63af588a274c676519be4cd763ce77904632c58a5b1393b438d1c7c6a
    DOWNLOAD_NO_EXTRACT TRUE
)
FetchContent_MakeAvailable(portable_file_dialogs_header)

# linenoise - le_shell's line editing, history and Tab completion at a
# terminal (BSD-2-Clause; GNU readline would make a distributed le_shell
# GPLv3). Pinned to a commit: its multiplexed API (linenoiseEditStart/
# Feed/Stop, linenoiseHide/Show) lets the console poll for GUI requests
# between keys. Built as a static library, so the SDK's GUI archive
# carries it.
le_fetch_declare(
    linenoise
    URL https://github.com/antirez/linenoise/archive/a473823d74b93eab2ba83480df16ed37617493f2.tar.gz
    URL_HASH SHA256=3db03aba739bc96f3da3133b9615ccc43246ba2c3628b403b00a470abd3b6a8d
)
FetchContent_MakeAvailable(linenoise)
# The copy compiled here changes five things. Its raw-mode switches use
# TCSAFLUSH, which discards input that has arrived but not been read, so
# a line typed ahead or pasted with others would be lost at the next
# prompt: it uses TCSADRAIN. It accepts a line on a newline as well as
# a carriage return, since raw mode passes a pasted or piped newline
# through unmapped. Tab goes to a callback given the editing state
# (linenoiseSetTabCallback), which le_shell uses to list every candidate
# at once: linenoise's own completion only cycles through them, and
# handles every key while it does. Pasted and recalled text is never
# folded into a "[... N pasted lines ...]" marker. And multi-line mode's
# drawing goes to a callback (linenoiseSetRefreshCallback), since
# linenoise's own can't draw the newlines and tabs that unfolded text has;
# src/tcl/line_display.hpp does, using linenoise's character widths.
file(READ ${linenoise_SOURCE_DIR}/linenoise.c le_linenoise_source)
string(REPLACE "TCSAFLUSH" "TCSADRAIN" le_linenoise_patched "${le_linenoise_source}")
string(REPLACE "    case ENTER:    /* enter */\n" "    case ENTER:    /* enter */\n    case 10:       /* newline */\n"
    le_linenoise_patched "${le_linenoise_patched}")
string(REPLACE "char *linenoiseEditFeed(struct linenoiseState *l) {\n"
    "static void (*leTabCallback)(struct linenoiseState *) = NULL;\nvoid linenoiseSetTabCallback(void (*fn)(struct linenoiseState *)) { leTabCallback = fn; }\n\nchar *linenoiseEditFeed(struct linenoiseState *l) {\n"
    le_linenoise_patched "${le_linenoise_patched}")
string(REPLACE "    if ((l->in_completion || c == 9 /* TAB */) && completionCallback != NULL) {\n"
    "    if (c == 9 && leTabCallback != NULL) {\n        leTabCallback(l);\n        return linenoiseEditMore;\n    }\n    if ((l->in_completion || c == 9 /* TAB */) && completionCallback != NULL) {\n"
    le_linenoise_patched "${le_linenoise_patched}")
string(REPLACE "    return memchr(buf, '\\n', len) != NULL || len >= PASTE_FOLD_THRESHOLD;\n"
    "    (void)buf; (void)len;\n    return 0; /* never fold */\n"
    le_linenoise_patched "${le_linenoise_patched}")
string(REPLACE "static void refreshMultiLine(struct linenoiseState *l, int flags) {\n"
    "static void (*leRefreshCallback)(struct linenoiseState *, int, int) = NULL;\nvoid linenoiseSetRefreshCallback(void (*fn)(struct linenoiseState *, int, int)) { leRefreshCallback = fn; }\nsize_t linenoiseCharLength(const char *buf, size_t pos, size_t len) { return utf8NextCharLen(buf, pos, len); }\nint linenoiseCharWidth(const char *s, size_t len) { return utf8SingleCharWidth(s, len); }\n\nstatic void refreshMultiLine(struct linenoiseState *l, int flags) {\n    if (leRefreshCallback != NULL) {\n        leRefreshCallback(l, (flags & REFRESH_CLEAN) != 0, (flags & REFRESH_WRITE) != 0);\n        return;\n    }\n"
    le_linenoise_patched "${le_linenoise_patched}")
string(REGEX MATCHALL "TCSADRAIN|case 10:|leTabCallback = fn|leTabCallback\\(l\\)|never fold|leRefreshCallback = fn" le_linenoise_changes "${le_linenoise_patched}")
list(LENGTH le_linenoise_changes le_linenoise_change_count)
if(NOT le_linenoise_change_count EQUAL 7)
    message(FATAL_ERROR "linenoise.c changed: its TCSAFLUSH calls, Enter case, Tab handling, folding or multi-line drawing no longer match what CMakeLists.txt patches")
endif()
file(CONFIGURE OUTPUT ${PROJECT_BINARY_DIR}/linenoise/linenoise.c CONTENT "${le_linenoise_patched}" @ONLY)
add_library(linenoise STATIC ${PROJECT_BINARY_DIR}/linenoise/linenoise.c)
target_include_directories(linenoise SYSTEM PUBLIC ${linenoise_SOURCE_DIR})
set_target_properties(linenoise PROPERTIES POSITION_INDEPENDENT_CODE ON)

le_write_fetched_sources()
enable_testing()
include(GoogleTest)

# --- codegen: src/database/schema.py -> the generated database, C API and
# Tcl sources and the renderer's purpose registry, written into the build
# tree's generated/database, generated/api, generated/tcl and
# generated/pipelines (named after the src/ modules that include them) whenever the
# schema, its history or codegen itself changes. Runs the in-tree codegen
# (not an installed copy), so a codegen change can't be missed. The
# database target also checks the schema against src/database/schema_history/
# and the migration chain, failing the build on a schema change without a
# version bump - and writes a new version's snapshot into schema_history/,
# to be committed with the schema change. ---
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
execute_process(
    COMMAND ${Python3_EXECUTABLE} -c "import jinja2, click"
    RESULT_VARIABLE LE_CODEGEN_DEPS_RESULT
    OUTPUT_QUIET ERROR_QUIET
)
if(NOT LE_CODEGEN_DEPS_RESULT EQUAL 0)
    message(FATAL_ERROR "codegen needs jinja2 and click for ${Python3_EXECUTABLE}: "
        "run `${Python3_EXECUTABLE} -m pip install ./codegen` (or pass -DPython3_EXECUTABLE=... for another Python >= 3.11)")
endif()
# src/ is on several targets' include paths, so a src/generated/ directory
# would shadow the build tree's "generated/<module>/..." headers.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/generated)
    message(FATAL_ERROR "src/generated/ would shadow the generated code in ${PROJECT_BINARY_DIR}/generated/ - "
        "delete it (debuggers and compile_commands.json already point at the build tree's copy)")
endif()
# What cmake/le_extension_manifests.cmake and cmake/le_extensions.cmake
# read; the prebuilt SDK's LayoutEngineConfig.cmake sets them to its own.
set(LE_VERSION ${PROJECT_VERSION})
set(LE_CODEGEN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/codegen)
set(LE_GUI_TARGET gui)
set(LE_ICON_GENERATOR ${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_icons.py)
include(cmake/le_extension_manifests.cmake)

# Extension schemas (an le_extension.toml with `schema = ...`) are merged into
# the generated code, in dependency order; each brings its own snapshot
# history and migrations, beside its schema file.
set(LE_CODEGEN_EXTENSION_ARGS "")
set(LE_EXTENSION_SCHEMA_FILES "")
foreach(name IN LISTS LE_EXTENSIONS)
    if(LE_EXTENSION_${name}_SCHEMA)
        list(APPEND LE_CODEGEN_EXTENSION_ARGS --extension ${LE_EXTENSION_${name}_DIR})
        get_filename_component(schema_dir ${LE_EXTENSION_${name}_SCHEMA} DIRECTORY)
        file(GLOB extension_history CONFIGURE_DEPENDS ${schema_dir}/schema_history/*.json ${LE_EXTENSION_${name}_MIGRATIONS}/*.py)
        list(APPEND LE_EXTENSION_SCHEMA_FILES ${LE_EXTENSION_${name}_SCHEMA} ${LE_EXTENSION_${name}_MANIFEST} ${extension_history})
    endif()
endforeach()

set(LE_GENERATED_DIR ${PROJECT_BINARY_DIR}/generated)
set(LE_SCHEMA ${CMAKE_CURRENT_SOURCE_DIR}/src/database/schema.py)
file(GLOB_RECURSE LE_CODEGEN_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/codegen/codegen/*.py)
file(GLOB LE_SCHEMA_HISTORY CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/database/schema_history/*.json
    ${CMAKE_CURRENT_SOURCE_DIR}/src/database/migrations/*.py
)
set(LE_CODEGEN ${CMAKE_COMMAND} -E env PYTHONPATH=${CMAKE_CURRENT_SOURCE_DIR}/codegen
    ${Python3_EXECUTABLE} -m codegen.cli)

# Per-class code is spread across numbered files, <stem>_0.cpp upwards, so no
# translation unit compiles every class's. Codegen decides how many from the
# size of the code, extensions' classes included, and CMake asks it here,
# again whenever anything codegen reads has changed.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${LE_SCHEMA} ${LE_CODEGEN_SOURCES} ${LE_SCHEMA_HISTORY} ${LE_EXTENSION_SCHEMA_FILES})
execute_process(
    COMMAND ${LE_CODEGEN} --schema ${LE_SCHEMA} --target filecounts ${LE_CODEGEN_EXTENSION_ARGS}
    RESULT_VARIABLE le_file_counts_result
    OUTPUT_VARIABLE le_file_counts
    ERROR_VARIABLE le_file_counts_error
)
if(NOT le_file_counts_result EQUAL 0)
    message(FATAL_ERROR "codegen can't generate code from ${LE_SCHEMA}:\n${le_file_counts_error}")
endif()
# The <dir>/<stem>_<n>.cpp files codegen writes, none for a stem it doesn't name.
function(le_numbered_sources out dir stem)
    set(sources "")
    if(le_file_counts MATCHES "(^|\n)${stem}=([0-9]+)")
        math(EXPR last "${CMAKE_MATCH_2} - 1")
        foreach(n RANGE ${last})
            list(APPEND sources ${LE_GENERATED_DIR}/${dir}/${stem}_${n}.cpp)
        endforeach()
    endif()
    set(${out} ${sources} PARENT_SCOPE)
endfunction()
# Root's members: every class's in one of the numbered files, so nothing that
# includes root.hpp compiles any.
le_numbered_sources(LE_ROOT_SOURCES database root)
list(PREPEND LE_ROOT_SOURCES ${LE_GENERATED_DIR}/database/root.cpp)
# The .led save and load code, which io compiles.
le_numbered_sources(LE_NATIVE_CLASS_OPS_SOURCES database native_class_ops)
# The le::edit ops and searches.
le_numbered_sources(LE_EDIT_OPS_SOURCES api edit_ops)
le_numbered_sources(LE_SEARCH_SOURCES api search)
set(LE_API_SOURCES ${LE_EDIT_OPS_SOURCES} ${LE_SEARCH_SOURCES})
# The generated tests: core classes' in backend_tests, each extension's in its
# <name>_generated_tests (cmake/le_extensions.cmake).
le_numbered_sources(LE_EDIT_OPS_TEST_SOURCES api edit_ops_generated_test)
set(LE_GENERATED_TESTS ${LE_EDIT_OPS_TEST_SOURCES})
foreach(name IN LISTS LE_EXTENSIONS)
    le_numbered_sources(LE_EXTENSION_${name}_GENERATED_TESTS api edit_ops_generated_${name}_test)
    list(APPEND LE_GENERATED_TESTS ${LE_EXTENSION_${name}_GENERATED_TESTS})
endforeach()

add_custom_command(
    OUTPUT ${LE_GENERATED_DIR}/codegen.stamp
    COMMAND ${LE_CODEGEN} --schema ${LE_SCHEMA} --output ${LE_GENERATED_DIR}/database --target database ${LE_CODEGEN_EXTENSION_ARGS}
    COMMAND ${LE_CODEGEN} --schema ${LE_SCHEMA} --output ${LE_GENERATED_DIR} --target tcl ${LE_CODEGEN_EXTENSION_ARGS}
    COMMAND ${LE_CODEGEN} --schema ${LE_SCHEMA} --output ${LE_GENERATED_DIR}/pipelines --target render ${LE_CODEGEN_EXTENSION_ARGS}
    COMMAND ${CMAKE_COMMAND} -E touch ${LE_GENERATED_DIR}/codegen.stamp
    BYPRODUCTS ${LE_GENERATED_TESTS} ${LE_ROOT_SOURCES} ${LE_NATIVE_CLASS_OPS_SOURCES} ${LE_API_SOURCES}
    DEPENDS ${LE_SCHEMA} ${LE_CODEGEN_SOURCES} ${LE_SCHEMA_HISTORY} ${LE_EXTENSION_SCHEMA_FILES}
    COMMENT "Generating database, C API, Tcl and render code from schema.py"
    VERBATIM
)
add_custom_target(le_codegen DEPENDS ${LE_GENERATED_DIR}/codegen.stamp)

# Which files codegen writes depends on the schema, so they can't be listed
# as BYPRODUCTS. Ninja then treats them as sources, statting them before
# codegen rewrites them, and keeps objects built against the old ones. So
# in a Ninja tree every object of a target that reaches `database` through
# its links depends on the stamp, which also recompiles the few that don't
# include generated code. Make checks a target's header dependencies only
# after le_codegen has run, so it needs none of this.
function(le_links_database target out)
    set(pending ${target})
    set(seen "")
    while(pending)
        list(POP_FRONT pending current)
        if(current STREQUAL "database")
            set(${out} TRUE PARENT_SCOPE)
            return()
        endif()
        if(NOT TARGET ${current} OR current IN_LIST seen)
            continue()
        endif()
        list(APPEND seen ${current})
        get_target_property(imported ${current} IMPORTED)
        if(imported)
            continue()
        endif()
        get_target_property(type ${current} TYPE)
        get_target_property(interface_links ${current} INTERFACE_LINK_LIBRARIES)
        if(interface_links)
            list(APPEND pending ${interface_links})
        endif()
        if(NOT type STREQUAL "INTERFACE_LIBRARY")
            get_target_property(links ${current} LINK_LIBRARIES)
            if(links)
                list(APPEND pending ${links})
            endif()
        endif()
    endwhile()
    set(${out} FALSE PARENT_SCOPE)
endfunction()

function(le_depend_on_codegen target)
    get_target_property(sources ${target} SOURCES)
    list(FILTER sources EXCLUDE REGEX "^\\$<")
    if(sources)
        set_property(SOURCE ${sources} TARGET_DIRECTORY ${target}
            APPEND PROPERTY OBJECT_DEPENDS ${LE_GENERATED_DIR}/codegen.stamp)
    endif()
endfunction()

# --- database: generated from src/database/schema.py via codegen; Root's
# members in LE_ROOT_SOURCES, everything else header-only ---
add_library(database STATIC ${LE_ROOT_SOURCES} src/database/flat_connectivity.cpp)
# Generated code is included as "generated/<module>/...", from the build
# tree's root.
target_include_directories(database PUBLIC src/database ${PROJECT_BINARY_DIR})
target_link_libraries(database PRIVATE TBB::tbb)
add_dependencies(database le_codegen)

# --- geometry: header-only Boost.Geometry wrapper over database types ---
#
# Links database's own includes plus Boost_INCLUDE_DIRS directly, not
# Boost::boost - which breaks on any platform where
# find_package(Boost REQUIRED) below resolves via CMake's bundled legacy
# FindBoost.cmake MODULE (no real Boost CMake CONFIG package installed,
# e.g. Dockerfile.linux-release's raw-source-plus-BOOST_ROOT approach - see this file's own find_package(Boost REQUIRED)
# comment above for why slang's own vendored fallback claims
# Boost::headers first). That legacy module, seeing Boost::headers
# already claimed by slang's own incomplete single-header stand-in,
# defines Boost::boost as a bare `ALIAS Boost::headers` instead of an
# independent target pointing at the real BOOST_ROOT-detected includes -
# so geometry/io silently built against slang's own tiny vendored
# boost_unordered shim (no boost/geometry.hpp at all) even though
# find_package's own status message correctly reported finding real
# Boost (the compile line has -DSLANG_BOOST_SINGLE_HEADER and no -I for
# real Boost). A machine with a real Boost CMake CONFIG package installed
# system-wide takes a different, collision-free code path. Boost_INCLUDE_DIRS itself is unaffected by
# any of this target-aliasing, so using it directly sidesteps the whole
# landmine on every platform uniformly.
add_library(geometry INTERFACE)
target_include_directories(geometry INTERFACE src ${Boost_INCLUDE_DIRS})
target_link_libraries(geometry INTERFACE database)

# --- editing: header-only undo/redo command recording ---
add_library(editing INTERFACE)
target_include_directories(editing INTERFACE src)
target_link_libraries(editing INTERFACE database)

# --- core: header-only code that `api` and `pipelines` both need and
# that isn't geometry (flightlines). Code only one module uses lives in
# that module. ---
add_library(core INTERFACE)
target_include_directories(core INTERFACE src)
target_link_libraries(core INTERFACE database geometry)

# --- pipelines: the Cold/Warm/Hot ViewRenderPipeline, built on oneTBB's flow::graph
# (tbb_core.hpp's MemoizingStage). Rasterize/Compose are Blend2D-native.
# STATIC because pipelines.cpp defines default_blend2d_font_face() (see
# that file's own comment); everything else is header-only.
add_library(pipelines STATIC src/pipelines/pipelines.cpp)
target_include_directories(pipelines PUBLIC src)

target_link_libraries(pipelines PUBLIC database core blend2d::blend2d fmt::fmt spdlog::spdlog TBB::tbb TracyClient)

# LE_FONT_DIR: default_blend2d_font_face() (pipelines.cpp/blend2d_font.hpp)
# loads its font from this bundled directory rather than system
# fontconfig, so text labels still render on a locked-down target machine
# with no fonts installed at all, on every platform - Blend2D has no
# font-manager abstraction to fall back on, so it always loads one
# specific bundled file from here
# directly - see pipelines.cpp's own comment.
set(LE_FONT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts" CACHE PATH
    "Directory of bundled fonts default_blend2d_font_face() (pipelines.cpp) loads from")
target_compile_definitions(pipelines PRIVATE LE_FONT_DIR="${LE_FONT_DIR}")

# --- liberty: Liberty libraries as database objects, and compiled for
# timing. ---
add_library(liberty STATIC src/liberty/builder.cpp src/liberty/compiled.cpp src/liberty/report.cpp src/liberty/units.cpp)
# Its headers are included as "liberty/...".
target_include_directories(liberty PUBLIC src)
target_link_libraries(liberty PUBLIC database io PRIVATE TBB::tbb)
# Small synthetic libraries, for its tests and extensions': their CMake files
# read the property, their Tcl tests get it in the environment.
set(LE_LIBERTY_TEST_DATA_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/liberty/tests/data)
set_property(TARGET liberty PROPERTY LE_LIBERTY_TEST_DATA_DIR ${LE_LIBERTY_TEST_DATA_DIR})

# --- schematic: what a schematic view shows of a netlist, and its placement
# and wiring on a grid. ---
add_library(schematic STATIC src/schematic/grid_layout.cpp src/schematic/contents.cpp src/schematic/scene.cpp
    src/schematic/routes.cpp src/schematic/svg.cpp src/schematic/pick.cpp
    src/schematic/cell_logic.cpp src/schematic/symbol_drawing.cpp src/schematic/bit_names.cpp src/schematic/collapse.cpp)
# Its headers are included as "schematic/...".
target_include_directories(schematic PUBLIC src)
target_link_libraries(schematic PUBLIC database PRIVATE io liberty)

# --- io: every file format - LEF/DEF readers and writers, the
# SystemVerilog/Verilog netlist+RTL reader (slang), and the native
# database file (.led, walking codegen's native_tables.hpp). ---
find_package(ZLIB REQUIRED) # .gz Liberty files
add_library(io STATIC
    src/io/leaf_instances.cpp
    src/io/lef_reader.cpp src/io/lef_writer.cpp src/io/def_reader.cpp src/io/def_writer.cpp
    src/io/sv_reader.cpp src/io/spef_reader.cpp src/io/spef_writer.cpp src/io/verilog_writer.cpp
    src/io/liberty_parser.cpp src/io/liberty_function.cpp src/io/sha256.cpp
    src/io/native_format.cpp src/io/migration_steps.cpp ${LE_NATIVE_CLASS_OPS_SOURCES}
)
add_dependencies(io lef_lib def_lib)
target_include_directories(io
    PUBLIC src/io
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/include
        ${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/include
        ${nlohmann_json_header_SOURCE_DIR}
        ${zstd_SOURCE_DIR}/lib
)
target_link_libraries(io
    # spdlog and slang PUBLIC (not PRIVATE): io's public headers include
    # them directly - lef_reader.hpp spdlog/spdlog.h, sv_reader.hpp
    # slang/ast/SemanticFacts.h (SVReader::signal_direction_from_parser
    # takes a slang::ast::ArgumentDirection) - so consumers need their
    # include paths too. fmt stays PRIVATE - only io's own .cpp files use it.
    PUBLIC database geometry spdlog::spdlog slang::slang
    PRIVATE fmt::fmt lef_static def_static libzstd_static TBB::tbb ZLIB::ZLIB
)

# --- api: the C++ API (views.hpp: Session and its locked views) and the C
# API (api.hpp) every front end calls. Compiled: LeHandle's real definition
# (le_handle.hpp) stays out of both public headers. ---
add_library(api STATIC src/api/renderer.cpp
    src/api/api.cpp src/api/input.cpp src/api/selection.cpp src/api/session.cpp src/api/settings.cpp
    src/api/view_options.cpp src/api/edit_ops.cpp src/api/report_ops.cpp src/api/parasitics_ops.cpp src/api/global_route_ops.cpp src/api/spef_ops.cpp src/api/liberty_ops.cpp src/api/extension.cpp src/api/views.cpp
    src/api/object_tokens.cpp ${LE_API_SOURCES})
# Both headers include "generated/api/..." themselves, so their consumers
# need the build tree's root on their include path (and the codegen step)
# too; views.hpp's types are the database's and geometry's.
target_include_directories(api PUBLIC src/api ${PROJECT_BINARY_DIR})
add_dependencies(api le_codegen)
target_link_libraries(api PUBLIC database geometry schematic liberty PRIVATE editing pipelines io)
# extension.cpp implements the extension SDK (src/extension/le/extension.hpp).
target_include_directories(api PRIVATE src/extension)
target_compile_definitions(api PRIVATE LE_EXTENSION_API_VERSION=${LE_EXTENSION_API_VERSION})

# --- extension SDK: what an extension's C++ may use (le/extension.hpp, the C
# API and the database). A breaking change to it bumps LE_EXTENSION_API_VERSION,
# which extensions check with a static_assert and their manifests'
# [compatibility] extension_api. ---
add_library(extension_sdk INTERFACE)
add_library(le::extension_sdk ALIAS extension_sdk)
target_include_directories(extension_sdk INTERFACE src/extension ${nlohmann_json_header_SOURCE_DIR})
target_link_libraries(extension_sdk INTERFACE api database geometry blend2d::blend2d) # Blend2D: overlays draw with it; geometry: the shape-op types
target_compile_definitions(extension_sdk INTERFACE LE_EXTENSION_API_VERSION=${LE_EXTENSION_API_VERSION})
# oneTBB for extensions (`LINK le::tbb`): the library Layout Engine runs on,
# so set_max_concurrency caps an extension's parallel loops too. The
# prebuilt SDK's LayoutEngineConfig.cmake defines its own.
add_library(le_tbb INTERFACE)
add_library(le::tbb ALIAS le_tbb)
target_link_libraries(le_tbb INTERFACE TBB::tbb)

target_include_directories(api PRIVATE ${nlohmann_json_header_SOURCE_DIR})

# --- gui: Dear ImGui prototype - le_shell's own `show_gui` window,
# unconditional (le_shell requires it). Depends on `api` (LeHandle*/le_*
# calls) plus GLFW/Dear ImGui - deliberately no dependency on Tcl/SWIG at
# all, and no knowledge that le_shell exists (see src/gui/le_gui.hpp's
# own doc comment for the module boundary/threading rationale). Dear
# ImGui ships no CMake project of its own (fetched as plain source
# above), so imgui_lib is a small hand-declared static library wrapping
# its core sources plus the glfw/opengl3 backend files - the standard
# way projects consume it. No external GL loader dependency: every GL
# function this needs (texture upload) is part of OpenGL 1.1's core
# spec, declared directly by the system GL headers on both target
# platforms, and Dear ImGui's own opengl3 backend bundles its own
# minimal loader for the handful of GL3.2 core-profile calls it needs
# internally (no GLEW/GLAD/gl3w dependency needed either, unlike many
# older ImGui integrations). ---
add_library(imgui_lib STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui_lib PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
# Same target name (`glfw`) whether it came from find_package(glfw3) or
# the FetchContent fallback above.
target_link_libraries(imgui_lib PUBLIC glfw)

add_library(gui STATIC
    src/gui/le_gui.cpp
    src/gui/main_window.cpp
    src/gui/gui_provider.cpp
    src/gui/panels.cpp
    src/gui/theme.cpp
    src/gui/components/status_bar.cpp
    src/gui/components/library_browser.cpp
    src/gui/components/property_viewer.cpp
    src/gui/components/reports_panel.cpp
    src/gui/components/schematic_panel.cpp
    src/gui/components/layer_manager.cpp
    src/gui/components/mode_selector.cpp
    src/gui/components/mode_toolbar.cpp
    src/gui/components/secondary_toolbar.cpp
    src/gui/components/settings_panel.cpp
    src/gui/components/info_panel.cpp
    src/gui/components/file_dialog.cpp
    src/gui/components/design_saver.cpp
)
target_include_directories(gui PUBLIC src/gui ${PROJECT_BINARY_DIR})
target_include_directories(gui PRIVATE ${portable_file_dialogs_header_SOURCE_DIR})
target_compile_definitions(gui PRIVATE LE_FONT_DIR="${LE_FONT_DIR}")
# The icon set (le::Icon, drawn by components/icon.hpp), generated from the
# SVG symbol sheet; public, since extensions' GUI code uses it too.
set(LE_ICON_SHEET ${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/cad-icons-hairline.svg)
add_custom_command(
    OUTPUT ${LE_GENERATED_DIR}/gui/icons.hpp
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_icons.py ${LE_ICON_SHEET} ${LE_GENERATED_DIR}/gui/icons.hpp
    DEPENDS ${LE_ICON_SHEET} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_icons.py
    COMMENT "Generating the icon set from ${LE_ICON_SHEET}"
    VERBATIM
)
add_custom_target(le_icons DEPENDS ${LE_GENERATED_DIR}/gui/icons.hpp)
add_dependencies(gui le_icons)
# spdlog::spdlog directly (not just transitively through api, which links
# pipelines - spdlog's own consumer - PRIVATE, so nothing propagates this
# far): le_gui.cpp uses spdlog/fmt directly, and without this it silently
# picks up whatever system fmt/spdlog headers happen to be on the default
# include path at compile time instead of this project's own pinned
# fmt::fmt (EXACT-pinned, see that block's own CMakeLists.txt comment) -
# a real link-time ABI mismatch (fmt::v9 object code linked against this
# project's own fmt::v11 library), same class of bug io's own PUBLIC
# spdlog::spdlog dependency exists to avoid.
target_link_libraries(gui PUBLIC api le::extension_sdk imgui_lib spdlog::spdlog)
find_package(OpenGL REQUIRED)
target_link_libraries(gui PRIVATE OpenGL::GL)

# --- le_tcl: SWIG-wraps src/tcl/le_tcl_shim.{hpp,cpp} (a thin
# Tcl-ergonomics layer over api.hpp - hidden session handle, domain-verb
# command names) into a loadable Tcl extension, which le_shell `load`s.
# Optional: only built if SWIG and Tcl are both found, so a machine not
# provisioned for it still configures/builds everything else. Tcl 8.6:
# SWIG 4's Tcl support targets 8.x, and Tcl 9's C ABI isn't yet a safe
# default target. ---

find_package(SWIG 4.0)
find_package(TCL)

# The extensions in LE_EXTENSION_DIRS: the `le_extensions` library (and
# `le_extensions_tcl`, their Tcl commands) and extensions.json.
include(cmake/le_extensions.cmake)

if(SWIG_FOUND AND TCL_FOUND)
    include(UseSWIG)
    set_property(SOURCE src/tcl/le_api.i PROPERTY CPLUSPLUS ON)
    # SWIG's own depfile tracks the files le_api.i includes. Ninja reads the
    # generated ones' timestamps before codegen rewrites them, so SWIG also
    # depends on codegen's stamp (it reads generated/tcl/le_api_generated.i,
    # so a codegen run always re-runs it). SWIG runs inside le_tcl, after
    # codegen (le_tcl links api, which depends on le_codegen).
    set_property(SOURCE src/tcl/le_api.i PROPERTY USE_SWIG_DEPENDENCIES TRUE)
    set_property(SOURCE src/tcl/le_api.i PROPERTY DEPENDS ${LE_GENERATED_DIR}/codegen.stamp)
    swig_add_library(le_tcl
        LANGUAGE tcl
        SOURCES src/tcl/le_api.i src/tcl/le_tcl_shim.cpp
    )
    set_property(TARGET le_tcl PROPERTY SWIG_INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src/api ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl ${PROJECT_BINARY_DIR})
    target_include_directories(le_tcl PRIVATE src/api src/tcl ${PROJECT_BINARY_DIR} ${TCL_INCLUDE_PATH})
    # Where le_tcl_procs.tcl finds le_tcl_procs_generated.tcl in a build
    # tree; a release bundle keeps it beside le_tcl_procs.tcl instead.
    target_compile_definitions(le_tcl PRIVATE
        LE_TCL_GENERATED_PROCS_PATH="${LE_GENERATED_DIR}/tcl/le_tcl_procs_generated.tcl")
    # blend2d::blend2d alongside `api` - `pipelines` (api's own dependency)
    # links it too, but only PUBLIC-propagates it as far as api, not this
    # far; le_tcl_shim.cpp needs it directly for dump_png_cmd's own
    # BLImage::write_to_file PNG export. spdlog::spdlog because the shim
    # includes database helpers that include spdlog headers; without it the
    # build only works where spdlog's headers are on the default path.
    target_link_libraries(le_tcl PRIVATE api le_extensions_tcl blend2d::blend2d fmt::fmt spdlog::spdlog ${TCL_LIBRARY})
    # session_handle_test.cpp's TEST()s must each run in a fresh process
    # (`ctest -R SessionHandle`, not the raw binary): chaining several
    # handle-inject/destroy sequences in one process corrupts le_tcl_shim's
    # process-wide session state.

    # Smoke test (src/tcl/tests/smoke_test.tcl) -
    # loads the built module under tclsh, sources le_tcl_procs.tcl, and
    # exercises the ergonomic command surface against the same
    # testcell.lef fixture api_test.cpp's C++ tests already use, asserting
    # the same expected values so this doesn't silently bit-rot.
    add_test(
        NAME le_tcl_smoke
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/smoke_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
    )

    # Regression check for the integrated help system
    # (src/tcl/tests/help_test.tcl): the ::command_help registry, help/man/
    # complete_command/generate_command_docs, and the generated -help
    # support for get_<type>/create_<type>/update_<type>. No LEF fixture -
    # everything it exercises is either pure static schema metadata
    # (complete_command's dot-path completion) or works before any LEF is
    # ever read (registration itself).
    add_test(
        NAME le_tcl_help
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/help_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # CRUD regression check (src/tcl/tests/crud_test.tcl) - exercises
    # the full Terminal/TerminalPort/Obstruction/Shape CRUD+search
    # surface and the coordinate-list typemap, against the same
    # testcell.lef fixture.
    add_test(
        NAME le_tcl_crud
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/crud_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/othercell.lef
    )

    # shape_* boolean/conversion commands
    # (src/tcl/tests/shape_ops_test.tcl) - token-list parsing, -layer/
    # -parent resolution, and free-standing shapes staying out of
    # write_def's output.
    add_test(
        NAME le_tcl_shape_ops
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shape_ops_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/many_routing_layers.lef
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.def
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/wires.def
    )

    # Regression check for the SystemVerilog/Verilog TCL wiring
    # (src/tcl/tests/sv_test.tcl) - read_verilog plus
    # the generated get_designs/get_schematics/get_instances/get_ports/
    # get_pins surface, against the same gate_netlist_clean.v fixture
    # io's C++ tests use.
    add_test(
        NAME le_tcl_sv
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/sv_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/gate_netlist_clean.v
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/supply_nets.v
    )

    # The schematic view's commands.
    add_test(
        NAME le_tcl_schematic
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/schematic_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/fixtures/clock_tree.lef
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/fixtures/clock_tree.v
    )

    # Liberty libraries: read_liberty, liberty_report and their objects.
    add_test(
        NAME le_tcl_liberty
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/liberty_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/liberty/tests/data
    )

    # write_verilog's arguments, errors and round trip.
    add_test(
        NAME le_tcl_write_verilog
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/write_verilog_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # Tokens for schematic objects below the current schematic
    # (src/tcl/tests/hier_token_test.tcl).
    add_test(
        NAME le_tcl_hier_token
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/hier_token_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/hier_netlist.v
    )

    # get_pins -leaf, get_nets -connected and a net's .canonical_net/.segments
    # (src/tcl/tests/connectivity_test.tcl).
    add_test(
        NAME le_tcl_connectivity
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/connectivity_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/hier_netlist.v
    )

    # A net's non-default rule (src/tcl/tests/net_rule_test.tcl), its
    # write_def read back in a second tclsh process.
    add_test(
        NAME le_tcl_net_rule
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/net_rule_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # Global routes (src/tcl/tests/global_route_test.tcl).
    add_test(
        NAME le_tcl_global_route
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/global_route_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # Native database file commands (src/tcl/tests/native_db_test.tcl) -
    # write_db/db_info in one session,
    # read_db in a second tclsh process (read_db needs an empty session).
    add_test(
        NAME le_tcl_native_db
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/native_db_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/gate_netlist_clean.v
    )

    # set_placement_status (src/tcl/tests/placement_status_test.tcl).
    add_test(
        NAME le_tcl_placement_status
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/placement_status_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
    )

    # read_spef and write_spef (src/tcl/tests/spef_test.tcl).
    add_test(
        NAME le_tcl_spef
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/spef_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures/hier_netlist.v
    )

    # Report tables (src/tcl/tests/report_tables_test.tcl).
    add_test(
        NAME le_tcl_report_tables
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/report_tables_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # Blockages with and without a placement (src/tcl/tests/blockage_test.tcl).
    add_test(
        NAME le_tcl_blockage
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/blockage_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # read_def -placements_only (src/tcl/tests/def_placements_test.tcl).
    add_test(
        NAME le_tcl_def_placements
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/def_placements_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
    )

    # Schematic<->Layout link mutation side-effect regression check
    # (src/tcl/tests/mutation_cascade_test.tcl) - delete_net cascade and update_net/
    # update_instance rename propagation, through the real TCL layer.
    add_test(
        NAME le_tcl_mutation_cascade
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/mutation_cascade_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
    )

    # A failing core command rolls back its own edits; user code around it
    # keeps what ran before (src/tcl/tests/rollback_test.tcl).
    add_test(
        NAME le_tcl_rollback
        COMMAND ${TCL_TCLSH}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/rollback_test.tcl
            $<TARGET_FILE:le_tcl>
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
    )

    # le_shell (src/tcl/le_shell.cpp) - the interactive/batch Tcl console,
    # not linked against le_tcl itself (it dynamically `load`s the built
    # shared module at startup, same as tclsh would) - only needs Tcl
    # directly for that. Links `api` to call le_create()/le_destroy()
    # itself and own the LeHandle it injects into the console via
    # set_session_handle (see le_shell.cpp's own comment), `gui` for its
    # own `show_gui` window, and linenoise for its own interactive prompt
    # (real line editing/recall history/Tab completion - see
    # le_shell.cpp's own header comment for why this replaced Tcl_Main's
    # own hardcoded REPL) - all three unconditional, not optional
    # features: this shell is the only user-facing way to run Tcl
    # commands, so it needs the real window and the real console
    # experience every time, not a degraded fallback.
    # le_shell's own version/build-date
    # banner (le_shell.cpp's own run_interactive()), regenerated fresh on
    # every build (not just every configure) - see
    # cmake/generate_le_shell_version.cmake's own header comment for why
    # this is a custom target (always out of date) rather than a plain
    # configure_file() call.
    add_custom_target(generate_le_shell_version ALL
        COMMAND ${CMAKE_COMMAND}
            -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
            -DPROJECT_VERSION=${PROJECT_VERSION}
            -DOUTPUT_FILE=${PROJECT_BINARY_DIR}/generated/le_shell_version.hpp
            -P ${PROJECT_SOURCE_DIR}/cmake/generate_le_shell_version.cmake
        BYPRODUCTS ${PROJECT_BINARY_DIR}/generated/le_shell_version.hpp
        COMMENT "Generating le_shell version header"
    )

    add_executable(le_shell src/tcl/le_shell.cpp)
    add_dependencies(le_shell generate_le_shell_version)
    target_include_directories(le_shell PRIVATE ${TCL_INCLUDE_PATH} ${PROJECT_BINARY_DIR})
    target_link_libraries(le_shell PRIVATE ${TCL_LIBRARY} api gui le_extensions le_extensions_gui)
    add_dependencies(le_shell le_extensions_index)

    # Compile-time fallback for -module/-procs and their LE_TCL_MODULE/
    # LE_TCL_PROCS_PATH env-var equivalents (le_shell.cpp's own
    # resolve_path) - this build tree's own known locations for le_tcl's
    # built module and le_tcl_procs.tcl, same paths the le_tcl_shell/
    # le_tcl_session_test targets above already pass explicitly. Lets a
    # plain `./le_shell` run with no flags or env vars set for the common
    # case (running straight out of this build tree); either override
    # mechanism still works for a packaged/relocated binary.
    target_compile_definitions(le_shell PRIVATE
        LE_TCL_MODULE_DEFAULT_PATH="$<TARGET_FILE:le_tcl>"
        LE_TCL_PROCS_DEFAULT_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl"
        LE_EXTENSIONS_DEFAULT_PATH="${LE_EXTENSIONS_INDEX}"
        LE_LAYOUT_ENGINE_VERSION="${PROJECT_VERSION}"
    )
    # extension_index.hpp reads extensions.json.
    target_include_directories(le_shell PRIVATE ${nlohmann_json_header_SOURCE_DIR})
    add_dependencies(le_shell le_tcl)

    target_link_libraries(le_shell PRIVATE linenoise)

    # Both le_shell and le_tcl (its dynamically `load`ed Tcl module) link
    # TBB::tbb (via api -> pipelines) as a real shared library, not a
    # static one - on Linux this means libtbb.so.12 has to be findable at
    # runtime, not just link time. CMake's own default build-tree RPATH
    # already covers that inside this build tree (an absolute path to
    # wherever find_package(TBB) resolved it, e.g. /opt/tbb/lib64 in the
    # release Docker image - which is why ctest/le_shell both already work
    # fine *inside* that image) - but Dockerfile.linux-release's own
    # `bundle` stage copies just the le_shell/le_tcl.so binaries (plus a
    # copy of libtbb.so.12 itself) into one flat directory, and a plain
    # user checkout on another machine (e.g. the Rocky 8 target machine
    # docs/BUILD.md describes) has no /opt/tbb at all ("error while loading
    # shared libraries: libtbb.so.12").
    # BUILD_RPATH (not INSTALL_RPATH/BUILD_WITH_INSTALL_RPATH) ADDS
    # "$ORIGIN" (an ELF/ld.so token, expanded to whichever directory the
    # referencing binary itself lives in, not cwd) to that default
    # build-tree rpath rather than replacing it - so both the in-tree
    # /opt/tbb/lib64 entry ctest still needs today and the bundle's own
    # "look next to me" fallback stay intact simultaneously.
    set_target_properties(le_shell le_tcl PROPERTIES
        BUILD_RPATH "$ORIGIN"
    )

    # --- install: the release bundle, one flat directory -
    # `cmake --install <build> --component bundle --prefix <dir>`. The
    # `bundle` component leaves out what fetched dependencies install for
    # themselves (headers, static libraries). le_shell, le_tcl.so and the
    # GUI/label code look for their files beside the executable first
    # (find_resource, le_tcl_procs.tcl), so the bundle runs from anywhere and
    # never uses a build tree's files; libtbb goes alongside, found through
    # the $ORIGIN runpath.
    set_target_properties(le_shell le_tcl PROPERTIES INSTALL_RPATH "$ORIGIN")
    install(TARGETS le_shell RUNTIME DESTINATION . COMPONENT bundle)
    install(TARGETS le_tcl LIBRARY DESTINATION . COMPONENT bundle)
    install(FILES
        src/tcl/le_tcl_procs.tcl
        ${LE_GENERATED_DIR}/tcl/le_tcl_procs_generated.tcl
        DESTINATION . COMPONENT bundle)
    install(DIRECTORY ${LE_FONT_DIR}/ DESTINATION fonts COMPONENT bundle)
    install(FILES LICENSE NOTICE DESTINATION . COMPONENT bundle)
    # The AI-agent guide for extensions, which `le install` keeps current in
    # a project's path extensions when it uses this bundle.
    install(FILES examples/templates/AGENTS.md.in examples/templates/CLAUDE.md.in DESTINATION templates COMPONENT bundle)
    if(TARGET tbb)
        install(TARGETS tbb LIBRARY DESTINATION . COMPONENT bundle) # built from source (a TSan tree)
    else()
        install(IMPORTED_RUNTIME_ARTIFACTS TBB::tbb DESTINATION . COMPONENT bundle)
    endif()

    # The shared libraries a host can't be relied on to provide (the C++
    # runtime, Tcl, zlib, GL dispatch and X11 client libraries) go in
    # runtime/<soname>/, with Tcl's script library when libtcl is among them;
    # the installed le_shell is a launcher that takes each from there only
    # when the host lacks it (or has an older C++ runtime), then starts
    # le_shell.bin (cmake/bundle_runtime.cmake, src/tcl/le_shell_launcher.sh).
    # The script library must be the linked libtcl's own: init.tcl requires
    # its exact patch level. Tcl's own packages that are modules (.tm files)
    # are outside it, where each distribution chooses, so tclsh says where;
    # `clock` needs msgcat.
    set(LE_TCL_SCRIPT_LIBRARY "")
    set(LE_TCL_PACKAGE_FILES "")
    if(TCL_TCLSH)
        file(STRINGS "${TCL_INCLUDE_PATH}/tcl.h" tcl_patch_line REGEX "^#define[ \t]+TCL_PATCH_LEVEL")
        string(REGEX MATCH "\"([^\"]+)\"" _ "${tcl_patch_line}")
        set(tcl_header_patch_level "${CMAKE_MATCH_1}")
        file(WRITE ${PROJECT_BINARY_DIR}/generated/tcl_library_query.tcl [=[
puts [info library]
puts [info patchlevel]
foreach directory [::tcl::tm::path list] {
    foreach file [glob -nocomplain -directory $directory msgcat-*.tm http-*.tm tcltest-*.tm platform-*.tm platform/shell-*.tm] {
        puts $file
    }
}
]=])
        execute_process(COMMAND ${TCL_TCLSH} ${PROJECT_BINARY_DIR}/generated/tcl_library_query.tcl
            OUTPUT_VARIABLE tcl_query RESULT_VARIABLE tcl_query_result OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        string(REPLACE "\n" ";" tcl_query "${tcl_query}")
        list(LENGTH tcl_query tcl_query_lines)
        if(tcl_query_result EQUAL 0 AND tcl_query_lines GREATER_EQUAL 2)
            list(POP_FRONT tcl_query tcl_script_library tcl_patch_level)
            if(tcl_patch_level STREQUAL tcl_header_patch_level AND IS_DIRECTORY "${tcl_script_library}")
                set(LE_TCL_SCRIPT_LIBRARY "${tcl_script_library}")
                set(LE_TCL_PACKAGE_FILES "${tcl_query}")
            endif()
        endif()
    endif()
    include(cmake/bundle_licenses.cmake)
    install(CODE "
        set(LE_BUNDLE_SHELL \"$<TARGET_FILE:le_shell>\")
        set(LE_BUNDLE_TCL_MODULE \"$<TARGET_FILE:le_tcl>\")
        set(LE_BUNDLE_TCL_LIBRARY \"${LE_TCL_SCRIPT_LIBRARY}\")
        set(LE_BUNDLE_TCL_PACKAGE_FILES \"${LE_TCL_PACKAGE_FILES}\")
        set(LE_BUNDLE_PACKAGE_LICENSES \"${LE_BUNDLE_PACKAGE_LICENSES}\")
        set(LE_BUNDLE_LICENSES_REQUIRED ${LE_BUNDLE_LICENSES_REQUIRED})" COMPONENT bundle)
    install(SCRIPT cmake/bundle_runtime.cmake COMPONENT bundle)
    install(PROGRAMS src/tcl/le_shell_launcher.sh DESTINATION . RENAME le_shell COMPONENT bundle)

    # The prebuilt SDK, for building schema-less extensions without
    # compiling Layout Engine (`le_sdk` target, `sdk` install component).
    include(cmake/le_sdk.cmake)

    # Random edits, undo, extension state changes and reloads, read through
    # the shim (src/tcl/tests/random_edits_test.cpp). It links the shim
    # rather than loading le_tcl.so, to register an extension of its own.
    add_executable(random_edits_tests src/tcl/tests/random_edits_test.cpp)
    target_include_directories(random_edits_tests PRIVATE src/api src/tcl)
    target_link_libraries(random_edits_tests PRIVATE le_sdk_tcl_shim api pipelines editing le::extension_sdk fmt::fmt spdlog::spdlog GTest::gtest_main)
    gtest_discover_tests(random_edits_tests)

    # An extension's listener and the edits of one typed line
    # (src/tcl/tests/extension_edits_test.cpp), through the linked shim too.
    add_executable(extension_edits_tests src/tcl/tests/extension_edits_test.cpp)
    target_include_directories(extension_edits_tests PRIVATE src/api src/tcl)
    target_link_libraries(extension_edits_tests PRIVATE le_sdk_tcl_shim api pipelines editing le::extension_sdk fmt::fmt spdlog::spdlog GTest::gtest_main)
    gtest_discover_tests(extension_edits_tests)

    # `le`, the package manager, frozen by PyInstaller into one executable
    # with Layout Engine's release key and version, so a release user needs
    # no Python of their own.
    option(LE_BUILD_LE_BINARY "Build the le package manager as a PyInstaller binary into the bundle" OFF)
    if(LE_BUILD_LE_BINARY)
        execute_process(
            COMMAND ${Python3_EXECUTABLE} -m PyInstaller --version
            RESULT_VARIABLE pyinstaller_result OUTPUT_QUIET ERROR_QUIET)
        if(NOT pyinstaller_result EQUAL 0)
            message(FATAL_ERROR "LE_BUILD_LE_BINARY needs PyInstaller for ${Python3_EXECUTABLE}: "
                "run `${Python3_EXECUTABLE} -m pip install pyinstaller`")
        endif()
        set(le_binary_dir ${PROJECT_BINARY_DIR}/le_binary)
        file(WRITE ${le_binary_dir}/le_version.txt "${PROJECT_VERSION}\n")
        file(GLOB_RECURSE le_python_sources CONFIGURE_DEPENDS
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/le/*.py
            ${CMAKE_CURRENT_SOURCE_DIR}/codegen/codegen/extension_manifest.py)
        # `le new-extension` copies these templates.
        file(GLOB_RECURSE le_templates CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/examples/templates/*)
        add_custom_command(
            OUTPUT ${le_binary_dir}/dist/le
            COMMAND ${Python3_EXECUTABLE} -m PyInstaller --onefile --name le --noconfirm --log-level WARN
                --distpath ${le_binary_dir}/dist --workpath ${le_binary_dir}/work --specpath ${le_binary_dir}
                --paths ${CMAKE_CURRENT_SOURCE_DIR}/tools/le --paths ${CMAKE_CURRENT_SOURCE_DIR}/codegen
                --add-data ${CMAKE_CURRENT_SOURCE_DIR}/assets/keys/allowed_signers:keys
                --add-data ${le_binary_dir}/le_version.txt:.
                --add-data ${CMAKE_CURRENT_SOURCE_DIR}/examples/templates:templates
                --add-data ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/le/openssh:le/openssh
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/bin/le
            DEPENDS ${le_python_sources} ${le_templates} ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/bin/le
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/le/openssh/pixi.toml ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/le/openssh/pixi.lock
                ${CMAKE_CURRENT_SOURCE_DIR}/assets/keys/allowed_signers ${le_binary_dir}/le_version.txt
            COMMENT "Freezing le with PyInstaller"
            VERBATIM)
        add_custom_target(le_binary ALL DEPENDS ${le_binary_dir}/dist/le)
        install(PROGRAMS ${le_binary_dir}/dist/le DESTINATION . COMPONENT bundle)
    endif()

    # The installed bundle runs on its own files: installed into a scratch
    # directory, le_shell (no -module/-procs flags or env vars) must load the
    # bundle's le_tcl.so and procs, not this build tree's.
    add_test(
        NAME le_shell_install
        COMMAND ${CMAKE_COMMAND}
            -DBUILD_DIR=${PROJECT_BINARY_DIR}
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/install_test
            -P ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/install_test.cmake
    )
    set_tests_properties(le_shell_install PROPERTIES TIMEOUT 120)

    # Batch-mode regression check (src/tcl/tests/shell_test.tcl) - runs
    # through the real compiled le_shell binary (not tclsh directly
    # loading le_tcl, which smoke_test.tcl/crud_test.tcl already cover),
    # verifying its own bootstrap (argv flag handling, `load`, sourcing
    # le_tcl_procs.tcl) actually works end to end.
    add_test(
        NAME le_tcl_shell
        COMMAND $<TARGET_FILE:le_shell>
            -module $<TARGET_FILE:le_tcl>
            -procs ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shell_test.tcl
            ${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures/testcell.lef
    )

    # Exiting interactive le_shell while `show_gui`'s window is opening or
    # open must close it and end the process with `exit`'s status - not
    # hang or crash.
    add_test(
        NAME le_tcl_shell_gui_exit
        COMMAND ${CMAKE_COMMAND}
            -DLE_SHELL=$<TARGET_FILE:le_shell>
            -DLE_TCL_MODULE=$<TARGET_FILE:le_tcl>
            -DLE_TCL_PROCS=${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/shell_gui_exit_test
            -DITERATIONS=20
            -P ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shell_gui_exit_test.cmake
    )
    set_tests_properties(le_tcl_shell_gui_exit PROPERTIES TIMEOUT 300)

    # Interactive le_shell reading a pipe or file must evaluate all of it
    # and exit at end of input.
    add_test(
        NAME le_tcl_shell_eof
        COMMAND ${CMAKE_COMMAND}
            -DLE_SHELL=$<TARGET_FILE:le_shell>
            -DLE_TCL_MODULE=$<TARGET_FILE:le_tcl>
            -DLE_TCL_PROCS=${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl
            -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/shell_eof_test
            -P ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shell_eof_test.cmake
    )
    set_tests_properties(le_tcl_shell_eof PROPERTIES TIMEOUT 60)

    # Line editing on a pseudo-terminal: a command a GUI action queues runs
    # at the prompt without losing a half-typed line; Tab completion,
    # history recall, pasted lines and Ctrl-C.
    set(shell_gui_command_test
        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shell_gui_command_test.py
        $<TARGET_FILE:le_shell> $<TARGET_FILE:le_tcl>
        ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl)
    add_test(
        NAME le_tcl_shell_gui_command
        COMMAND ${shell_gui_command_test} ${CMAKE_CURRENT_BINARY_DIR}/shell_gui_command_test
    )
    set_tests_properties(le_tcl_shell_gui_command PROPERTIES TIMEOUT 120)

    # Session-handle regression check (src/tcl/tests/session_handle_test.cpp) -
    # a plain GTest binary, not a Tcl script: proves set_session_handle()
    # actually redirects le_tcl_shim.cpp's session() to an externally-
    # owned LeHandle*, the mechanism le_shell relies on. Kept out of
    # backend_tests (unconditional, built even without SWIG/TCL) since
    # this needs both.
    add_executable(le_tcl_session_test src/tcl/tests/session_handle_test.cpp src/tcl/tests/extension_index_test.cpp
        src/tcl/tests/line_display_test.cpp src/tcl/tests/token_order_test.cpp)
    target_include_directories(le_tcl_session_test PRIVATE src/api ${TCL_INCLUDE_PATH} ${nlohmann_json_header_SOURCE_DIR})
    target_link_libraries(le_tcl_session_test PRIVATE api linenoise ${TCL_LIBRARY} GTest::gtest_main)
    target_compile_definitions(le_tcl_session_test PRIVATE
        API_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures"
        LE_TCL_MODULE_PATH="$<TARGET_FILE:le_tcl>"
        LE_TCL_PROCS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl"
    )
    add_dependencies(le_tcl_session_test le_tcl)
    gtest_discover_tests(le_tcl_session_test)

    # The whole design window (src/gui/tests/window_test.cpp), drawn without a
    # screen and driven by mouse and key events, its queued Tcl commands run.
    # Dear ImGui is compiled again with the hooks that tell where each widget
    # is, so what ships has none of them.
    get_target_property(imgui_sources imgui_lib SOURCES)
    add_library(imgui_test_lib STATIC ${imgui_sources})
    target_include_directories(imgui_test_lib PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_link_libraries(imgui_test_lib PUBLIC glfw)
    target_compile_definitions(imgui_test_lib PUBLIC IMGUI_ENABLE_TEST_ENGINE)
    add_executable(gui_window_tests src/gui/tests/window_test.cpp src/gui/tests/window_driver.cpp $<TARGET_OBJECTS:gui>)
    target_include_directories(gui_window_tests PRIVATE src/gui src/api ${TCL_INCLUDE_PATH})
    target_link_libraries(gui_window_tests PRIVATE imgui_test_lib api le::extension_sdk spdlog::spdlog OpenGL::GL ${TCL_LIBRARY} GTest::gtest_main)
    target_compile_definitions(gui_window_tests PRIVATE
        API_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures"
        TCL_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/fixtures"
        LE_TCL_MODULE_PATH="$<TARGET_FILE:le_tcl>"
        LE_TCL_PROCS_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/le_tcl_procs.tcl")
    add_dependencies(gui_window_tests le_tcl)
    gtest_discover_tests(gui_window_tests)

    # le_shell refuses an extensions.json written for another extension API,
    # naming the mismatch, rather than loading procs that may not fit.
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/test_fixtures/extensions_wrong_api.json
        "{\"format\": 1, \"layout_engine\": \"${PROJECT_VERSION}\", \"extension_api\": 999, \"extensions\": []}\n")
    add_test(
        NAME le_shell_refuses_wrong_extension_api
        COMMAND le_shell -extensions ${CMAKE_CURRENT_BINARY_DIR}/test_fixtures/extensions_wrong_api.json
            ${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/shell_test.tcl
    )
    set_tests_properties(le_shell_refuses_wrong_extension_api PROPERTIES
        PASS_REGULAR_EXPRESSION "written for extension API 999")

    # The `le` package manager (tools/le): its unit tests always; its
    # end-to-end test, which builds Layout Engine again through `le`, only
    # when asked (CI does).
    add_test(NAME le_package_manager_unit
        COMMAND ${Python3_EXECUTABLE} -m unittest discover -s tests -t .
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tools/le)
    option(LE_TEST_PACKAGE_MANAGER "Run the le package manager's end-to-end test (slow: builds Layout Engine)" OFF)
    if(LE_TEST_PACKAGE_MANAGER)
        add_test(NAME le_package_manager_integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/le/tests/integration_test.py ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties(le_package_manager_integration PROPERTIES
            TIMEOUT 7200
            ENVIRONMENT "LE_DEPS_DIR=${PROJECT_BINARY_DIR}/le_source_cache")
    endif()
else()
    message(STATUS "SWIG and/or Tcl not found - skipping le_tcl target")
endif()

# --- tests ---
# Every test runs with the saved-value checks on
# (src/core/saved_value_check.hpp): ctest reads this file before it starts.
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_saved_values.cmake)

add_executable(backend_tests
    src/database/tests/database_test.cpp
    src/database/tests/inverse_test.cpp
    src/database/tests/compact_vector_test.cpp
    src/database/tests/shared_array_test.cpp
    src/database/tests/filter_test.cpp
    src/database/tests/hierarchical_resolver_test.cpp
    src/database/tests/flat_connectivity_test.cpp
    src/database/tests/flat_connectivity_update_test.cpp
    src/database/tests/schematic_layout_linker_test.cpp
    src/database/tests/signal_use_inference_test.cpp
    src/database/tests/schema_version_test.cpp
    src/database/tests/wire_helpers_test.cpp
    src/geometry/tests/geometry_test.cpp
    src/api/tests/shape_ops_test.cpp
    src/editing/tests/editing_test.cpp
    src/io/tests/lef_reader_test.cpp
    src/io/tests/lef_reader_utils_test.cpp
    src/io/tests/lef_writer_test.cpp
    src/io/tests/def_reader_test.cpp
    src/io/tests/def_writer_test.cpp
    src/io/tests/sv_reader_test.cpp
    src/io/tests/leaf_instances_test.cpp
    src/io/tests/verilog_stub_writer_test.cpp src/io/tests/verilog_writer_test.cpp
    src/io/tests/native_format_test.cpp
    src/io/tests/spef_reader_test.cpp
    src/io/tests/liberty_parser_test.cpp
    src/io/tests/liberty_function_test.cpp
    src/io/tests/sha256_test.cpp
    src/io/tests/golden_files_test.cpp
    src/api/tests/api_test.cpp
    src/api/tests/le_handle_test.cpp
    src/api/tests/extension_test.cpp
    src/api/tests/views_test.cpp
    src/api/tests/connectivity_test.cpp
    src/api/tests/object_tokens_test.cpp
    src/api/tests/interaction_test.cpp
    src/api/tests/view_options_test.cpp
    src/api/tests/history_test.cpp
    src/api/tests/netlist_ops_test.cpp
    src/api/tests/net_rule_test.cpp
    src/api/tests/write_verilog_test.cpp
    src/api/tests/wire_rule_width_test.cpp
    src/api/tests/read_side_test.cpp
    src/api/tests/native_db_api_test.cpp
    src/api/tests/read_rollback_test.cpp
    src/api/tests/inverse_test.cpp
    src/api/tests/read_undo_test.cpp
    src/api/tests/def_placements_test.cpp
    src/api/tests/report_tables_test.cpp
    src/api/tests/spef_test.cpp
    src/api/tests/global_route_test.cpp
    src/api/tests/selection_test.cpp
    src/api/tests/power_grid_port_markers_test.cpp
    src/api/tests/delete_pieces_test.cpp
    src/api/tests/wire_edit_test.cpp
    src/api/tests/mutation_cascade_test.cpp
    src/api/tests/edit_ops_test.cpp
    ${LE_EDIT_OPS_TEST_SOURCES}
    src/api/tests/placement_move_test.cpp
    src/core/tests/flightlines_test.cpp
    src/api/tests/shape_resize_test.cpp
    src/core/tests/object_filters_test.cpp
    src/core/tests/saved_value_check_test.cpp
    src/core/tests/resource_path_test.cpp
    src/api/tests/row_hit_test_test.cpp
    src/gui/gui_provider.cpp
    src/gui/tests/gui_provider_test.cpp
)
target_link_libraries(backend_tests PRIVATE database geometry editing pipelines io api le::extension_sdk fmt::fmt ZLIB::ZLIB GTest::gtest_main)
target_include_directories(backend_tests PRIVATE ${nlohmann_json_header_SOURCE_DIR})
target_compile_definitions(backend_tests PRIVATE
    LEFDEF_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/TEST"
    IO_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/fixtures"
    API_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/api/tests/fixtures"
    LEFDIFF_BIN="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/bin/lefdiff"
    DEF_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/TEST"
    NATIVE_FORMAT_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/io/tests/golden"
    DEFDIFF_BIN="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/def/bin/defdiff"
)
add_dependencies(backend_tests lef_lib def_lib)
gtest_discover_tests(backend_tests)

# codegen's own unit tests (codegen/tests).
add_test(NAME codegen_unit
    COMMAND ${Python3_EXECUTABLE} -m unittest discover -s tests -t .
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/codegen)
# Its compile checks of generated code use the build's compiler.
set_tests_properties(codegen_unit PROPERTIES ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}")

# Tests run in parallel, here and in other build trees: none may name a file in
# the shared temp directory that isn't unique to its process.
add_test(NAME test_scratch_paths_unique
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_test_scratch_paths.py ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_scratch_paths_check_unit
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/tests/test_check_test_scratch_paths.py)
add_test(NAME generate_icons_unit
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/tests/test_generate_icons.py)
add_test(NAME le_shell_version_unit
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/tests/test_le_shell_version.py)
set_tests_properties(le_shell_version_unit PROPERTIES ENVIRONMENT "CMAKE_COMMAND=${CMAKE_COMMAND}")
add_test(NAME coverage_summary_unit
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/tests/test_coverage_summary.py)
set_tests_properties(generate_icons_unit PROPERTIES ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}")

# Code built with LE_COMPILE_OPTIONS fails to build when a non-void function
# can fall off its end.
if(LE_COMPILE_OPTIONS)
    add_test(NAME le_missing_return_is_error
        COMMAND ${CMAKE_CXX_COMPILER} ${LE_COMPILE_OPTIONS} -c
            ${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/missing_return.cpp -o ${CMAKE_CURRENT_BINARY_DIR}/missing_return.o)
    # The diagnostic as an error: GCC's [-Werror=return-type], Clang's
    # [-Werror,-Wreturn-type]. As a warning it's [-Wreturn-type].
    set_tests_properties(le_missing_return_is_error PROPERTIES
        PASS_REGULAR_EXPRESSION "Werror(=|,-W)return-type")
endif()

# --- gui_tests: the GUI module's parts that run headless (panels, the
# extension GUI SDK) - Dear ImGui with no window or backend. ---
add_executable(gui_tests src/gui/tests/panels_test.cpp src/gui/tests/schematic_panel_test.cpp)
target_link_libraries(gui_tests PRIVATE gui GTest::gtest_main)
target_compile_definitions(gui_tests PRIVATE LE_FONT_DIR="${LE_FONT_DIR}"
    SCHEMATIC_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/tcl/tests/fixtures")
gtest_discover_tests(gui_tests)

# --- pipelines_tests: the pipelines module's own test binary, separate
# from backend_tests so the stages and view_style can be tested
# standalone against database. ---
add_executable(pipelines_tests
    src/pipelines/tests/layer_generation_stage_test.cpp
    src/pipelines/tests/hierarchy_resolver_stage_test.cpp
    src/pipelines/tests/via_shapes_test.cpp
    src/pipelines/tests/port_markers_test.cpp
    src/pipelines/tests/view_render_pipeline_test.cpp
    src/pipelines/tests/viewport_cull_stage_test.cpp
    src/pipelines/tests/rasterize_blend2d_stage_test.cpp
    src/pipelines/tests/compose_stage_test.cpp
    src/pipelines/tests/view_style_test.cpp
)
target_link_libraries(pipelines_tests PRIVATE database geometry pipelines blend2d::blend2d GTest::gtest_main)
gtest_discover_tests(pipelines_tests)

# --- liberty_tests: libraries read, loaded and compiled, over a session. Its
# synthetic libraries (LE_LIBERTY_TEST_DATA_DIR) are written by tests/gen/gen_liberty.py. ---
add_executable(liberty_tests
    src/liberty/tests/builder_test.cpp
    src/liberty/tests/ccs_test.cpp
    src/liberty/tests/interpolate_test.cpp
    src/liberty/tests/mv_test.cpp
    src/liberty/tests/noise_test.cpp
    src/liberty/tests/ocv_test.cpp
    src/liberty/tests/parser_test.cpp
    src/liberty/tests/sequential_test.cpp
    src/liberty/tests/store_test.cpp
    src/liberty/tests/units_test.cpp
)
target_link_libraries(liberty_tests PRIVATE le::extension_sdk TBB::tbb GTest::gtest_main)
target_compile_definitions(liberty_tests PRIVATE LIBERTY_TEST_DATA_DIR="${LE_LIBERTY_TEST_DATA_DIR}")
gtest_discover_tests(liberty_tests)
add_test(NAME liberty_generated_libraries
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/liberty/tests/gen/gen_liberty.py --check ${LE_LIBERTY_TEST_DATA_DIR})

add_executable(schematic_tests
    src/schematic/tests/grid_layout_test.cpp
    src/schematic/tests/contents_test.cpp
    src/schematic/tests/scene_test.cpp
    src/schematic/tests/routes_test.cpp
    src/schematic/tests/svg_test.cpp
    src/schematic/tests/pick_test.cpp
    src/schematic/tests/cell_logic_test.cpp
    src/schematic/tests/collapse_test.cpp
    src/schematic/tests/symbol_drawing_test.cpp
)
target_link_libraries(schematic_tests PRIVATE schematic io GTest::gtest_main)
gtest_discover_tests(schematic_tests)

# --- benchmarks ---
# --- pipeline_benchmarks: per-stage benchmarks, standalone against
# database/pipelines/io - see aes_scaling_fixture.hpp for the shared
# 1x1/2x1/2x2/3x2/3x3 tiling fixture every stage benchmark uses. No `api`
# dependency. ---
add_executable(pipeline_benchmarks
    src/pipelines/benchmarks/benchmark_main.cpp
    src/pipelines/benchmarks/layer_generation_benchmark.cpp
    src/pipelines/benchmarks/hierarchy_resolver_benchmark.cpp
    src/pipelines/benchmarks/viewport_cull_benchmark.cpp
    src/pipelines/benchmarks/rasterize_blend2d_benchmark.cpp
    src/pipelines/benchmarks/compose_benchmark.cpp
    src/pipelines/benchmarks/warm_tier_benchmark.cpp
    src/pipelines/benchmarks/pipeline_graph_benchmark.cpp
    src/pipelines/benchmarks/shape_ops_benchmark.cpp
    src/pipelines/benchmarks/flightline_benchmark.cpp
)
target_link_libraries(pipeline_benchmarks PRIVATE database geometry pipelines io benchmark::benchmark)
target_compile_definitions(pipeline_benchmarks PRIVATE
    REAL_DESIGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test_data"
)

# --- generate_tiled_design: dev-only data-generation tool - tiles a
# real LEF+DEF design's own
# Layout content across a grid, producing one large flat DEF file for
# render-performance stress testing/Tracy profiling. Not a benchmark or a
# test - not run by ctest or the coverage target. Only needs database/io
# (no geometry/pipelines) - it never renders anything itself.
add_executable(generate_tiled_design src/pipelines/benchmarks/generate_tiled_design.cpp)
target_link_libraries(generate_tiled_design PRIVATE database io)

# profile_tiled_render (headless Tracy-profiling driver for
# HierarchyResolver::render_layout_frame) is out for the same reason
# render_preview is, above - restore once the Warm/Hot tiers exist.

# --- pipeline_stage_benchmark: dev-only per-stage benchmarking tool -
# drives the real LeHandle/api.hpp surface (le_read_lef/le_read_def/
# le_fit_scene/le_zoom/le_render_pixel_buffer) through a Cold Start
# Zoom-Fit / Zoom-In / Final Zoom-Fit sequence for one (design,
# hierarchy_depth) combination per invocation, printing one CSV row per
# (phase, stage) using tbb_core.hpp's own per-stage wall/CPU/memory/
# cache-size instrumentation. scripts/pipeline_stage_benchmark.py
# is the outer driver that runs this once per test case and aggregates
# results into a combined CSV + Markdown report. Needs `api` (LeHandle),
# unlike generate_tiled_design/spatial_index_benchmark below. Not run by
# ctest or the coverage target.
add_executable(pipeline_stage_benchmark src/pipelines/benchmarks/pipeline_stage_benchmark.cpp)
target_link_libraries(pipeline_stage_benchmark PRIVATE api pipelines database geometry io)

# --- resolver_profile: dev-only tool (incremental HierarchyResolver plan,
# step 0) - per-phase cold-resolve timing, output size, and downstream
# first-frame costs for one aes_scaling design per process (clean peak
# RSS). scripts/resolver_profile.py runs it across the matrix.
# Not run by ctest or the coverage target. ---
add_executable(resolver_profile src/pipelines/benchmarks/resolver_profile.cpp)
target_link_libraries(resolver_profile PRIVATE database geometry pipelines io)
target_compile_definitions(resolver_profile PRIVATE
    REAL_DESIGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test_data"
)

# --- native_format_profile: dev-only tool - native .led save/load time and
# size against reading the DEF, for one aes_scaling design per process.
# Not run by ctest. ---
add_executable(native_format_profile src/io/benchmarks/native_format_profile.cpp)
target_link_libraries(native_format_profile PRIVATE database io TBB::tbb)
target_compile_definitions(native_format_profile PRIVATE
    REAL_DESIGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test_data"
)

# --- selection_profile: dev-only tool - Select-mode click time on one real
# aes_scaling design through the C API. Not run by ctest. ---
add_executable(selection_profile src/pipelines/benchmarks/selection_profile.cpp)
target_link_libraries(selection_profile PRIVATE api)
target_compile_definitions(selection_profile PRIVATE
    REAL_DESIGN_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/test_data"
)

# --- spatial_index_benchmark: dev-only benchmark - quantifies a
# Boost.Geometry Index rtree's query cost against a linear per-placement
# scan, at several simulated zoom levels.
# Not run by ctest or the coverage target.
add_executable(spatial_index_benchmark src/pipelines/benchmarks/spatial_index_benchmark.cpp)
target_link_libraries(spatial_index_benchmark PRIVATE database geometry io)

# --- create_benchmark: dev-only benchmark - creating many objects of one
# class one by one and through create_<type>_batch. ---
add_executable(create_benchmark src/api/benchmarks/create_benchmark.cpp)
target_link_libraries(create_benchmark PRIVATE database geometry editing pipelines io api le::extension_sdk benchmark::benchmark)
target_include_directories(create_benchmark PRIVATE ${nlohmann_json_header_SOURCE_DIR})

# --- flat_connectivity_benchmark: dev-only benchmark - building a
# FlatConnectivity, hierarchical and flat, up to a million leaves. Not run
# by ctest or the coverage target. ---
add_executable(flat_connectivity_benchmark src/database/benchmarks/flat_connectivity_benchmark.cpp)
target_link_libraries(flat_connectivity_benchmark PRIVATE database benchmark::benchmark)

# --- schematic_profile: dev-only tool - times a schematic's scene and layout
# for a netlist, and draws it as an SVG file to look at. ---
add_executable(schematic_profile src/schematic/benchmarks/schematic_profile.cpp)
target_link_libraries(schematic_profile PRIVATE schematic io)

# --- inverse_benchmark: dev-only benchmark - what inverse lists
# (Pin.net -> Net.pins) cost creates, reconnects and memory. Not run by
# ctest or the coverage target. ---
add_executable(inverse_benchmark src/database/benchmarks/inverse_benchmark.cpp)
target_link_libraries(inverse_benchmark PRIVATE database benchmark::benchmark)

# --- optimization_loop_benchmark: dev-only benchmark - a fake optimiser
# editing a flat netlist and a fake STA re-timing it after each pass,
# through the real views. Not run by ctest or the coverage target. ---
add_executable(optimization_loop_benchmark src/api/benchmarks/optimization_loop_benchmark.cpp)
target_link_libraries(optimization_loop_benchmark PRIVATE database geometry editing pipelines io api le::extension_sdk benchmark::benchmark)
target_include_directories(optimization_loop_benchmark PRIVATE ${nlohmann_json_header_SOURCE_DIR})

# --- shared_array_benchmark: dev-only benchmark - memory and copy time of
# SharedArray against std::vector. Not run by ctest or the coverage target. ---
add_executable(shared_array_benchmark src/database/benchmarks/shared_array_benchmark.cpp)
target_link_libraries(shared_array_benchmark PRIVATE database benchmark::benchmark)

# --- delete_benchmark: dev-only benchmark - deleting many children of one
# parent through the generated edit ops, and a delete_layout cascade.
# Not run by ctest or the coverage target.
add_executable(delete_benchmark src/api/benchmarks/delete_benchmark.cpp)
target_link_libraries(delete_benchmark PRIVATE database geometry editing pipelines io api le::extension_sdk benchmark::benchmark)
target_include_directories(delete_benchmark PRIVATE ${nlohmann_json_header_SOURCE_DIR})

# --- blend2d_smoke_test: throwaway build/link verification for the
# Blend2D FetchContent chain above - see that block's own comment and
# blend2d_smoke_test.cpp's own header. Not run by ctest.
add_executable(blend2d_smoke_test src/pipelines/benchmarks/blend2d_smoke_test.cpp)
target_link_libraries(blend2d_smoke_test PRIVATE blend2d::blend2d)

# --- lef_roundtrip_diff: dev-only LEF round-trip checker - reads a LEF
# file (default:
# complete.5.8.lef), writes every Design + the Technology's layers back out
# via LEFWriter, and reports what the vendored lefdiff tool's own
# normalized dump still shows as missing after the round trip. Not a
# benchmark or a test - not run by ctest or the coverage target, not a hard
# gate (see src/io/tests/lef_writer_test.cpp's own lefdiff-based CTest for
# the actual gated check, scoped to what this phase supports). ---
add_executable(lef_roundtrip_diff src/pipelines/benchmarks/lef_roundtrip_diff.cpp)
add_dependencies(lef_roundtrip_diff lef_lib)
target_link_libraries(lef_roundtrip_diff PRIVATE database geometry io)
target_compile_definitions(lef_roundtrip_diff PRIVATE
    LEFDEF_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/TEST"
    LEFDIFF_BIN="${CMAKE_CURRENT_SOURCE_DIR}/src/lefdef/lef/bin/lefdiff"
)


# LE_COMPILE_OPTIONS on every target this file defines (core, le_shell,
# le_tcl, the tests and tools, extensions' targets), but not imgui_lib and
# imgui_test_lib, which compile Dear ImGui's own sources. Fetched dependencies are defined
# in their own directories and keep their own options.
get_property(le_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(le_coverage_targets "")
set(le_coverage_binaries "")
foreach(target IN LISTS le_targets)
    get_target_property(type ${target} TYPE)
    if(type MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$" AND NOT target MATCHES "^imgui_(test_)?lib$")
        target_compile_options(${target} PRIVATE ${LE_COMPILE_OPTIONS})
        le_enable_coverage_instrumentation(${target})
        le_links_database(${target} links_database)
        if(links_database AND CMAKE_GENERATOR MATCHES "Ninja")
            le_depend_on_codegen(${target})
        endif()
        list(APPEND le_coverage_targets ${target})
        if(type MATCHES "^(SHARED_LIBRARY|MODULE_LIBRARY|EXECUTABLE)$")
            list(APPEND le_coverage_binaries "$<TARGET_FILE:${target}>")
        endif()
    endif()
endforeach()

# --- coverage: `cmake --build build --target coverage` (configure with
# -DENABLE_COVERAGE=ON). Builds every instrumented target, runs the whole
# ctest suite, and reports line+branch coverage over every instrumented
# binary, generated code included, into coverage/report.txt and lcov.info.
# `coverage-python` does the same for codegen's and le's Python unit tests
# (coverage.py, one of codegen's dev dependencies; LE_COVERAGE_PYTHON picks
# an interpreter that has it and codegen's packages), into coverage/python/. ---
if(ENABLE_COVERAGE)
    set(COVERAGE_DIR ${PROJECT_BINARY_DIR}/coverage)
    set(COVERAGE_IGNORE_REGEX "${FETCHCONTENT_BASE_DIR}|${PROJECT_SOURCE_DIR}/src/lefdef")
    file(GENERATE OUTPUT ${COVERAGE_DIR}/binaries.txt CONTENT "$<JOIN:${le_coverage_binaries},\n>\n")
    add_custom_target(coverage
        COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${PROJECT_BINARY_DIR} -DCOVERAGE_DIR=${COVERAGE_DIR}
            -DCTEST=${CMAKE_CTEST_COMMAND} -DLLVM_PROFDATA=${LLVM_PROFDATA_EXE} -DLLVM_COV=${LLVM_COV_EXE}
            "-DIGNORE_REGEX=${COVERAGE_IGNORE_REGEX}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/coverage_report.cmake
        WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
        COMMENT "Running every test with coverage instrumentation, then reporting line+branch coverage"
        USES_TERMINAL
        VERBATIM
    )
    add_dependencies(coverage ${le_coverage_targets})

    set(LE_COVERAGE_PYTHON ${Python3_EXECUTABLE} CACHE FILEPATH "Python with coverage.py for the coverage-python target")
    set(COVERAGE_PYTHON_DATA ${COVERAGE_DIR}/python/.coverage)
    add_custom_target(coverage-python
        COMMAND ${CMAKE_COMMAND} -E make_directory ${COVERAGE_DIR}/python
        COMMAND ${LE_COVERAGE_PYTHON} -m coverage erase --data-file=${COVERAGE_PYTHON_DATA}
        COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_SOURCE_DIR}/codegen ${CMAKE_COMMAND} -E env CXX=${CMAKE_CXX_COMPILER}
            ${LE_COVERAGE_PYTHON} -m coverage run --data-file=${COVERAGE_PYTHON_DATA} --parallel-mode --branch --source=codegen -m unittest discover -s tests -t .
        COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_SOURCE_DIR}/tools/le
            ${LE_COVERAGE_PYTHON} -m coverage run --data-file=${COVERAGE_PYTHON_DATA} --parallel-mode --branch --source=le -m unittest discover -s tests -t .
        COMMAND ${LE_COVERAGE_PYTHON} -m coverage combine --data-file=${COVERAGE_PYTHON_DATA}
        COMMAND ${LE_COVERAGE_PYTHON} -m coverage report --data-file=${COVERAGE_PYTHON_DATA}
        COMMAND ${LE_COVERAGE_PYTHON} -m coverage html --data-file=${COVERAGE_PYTHON_DATA} -d ${COVERAGE_DIR}/python/html
        WORKING_DIRECTORY ${PROJECT_BINARY_DIR}
        COMMENT "Running the codegen and le unit tests under coverage.py"
        USES_TERMINAL
        VERBATIM
    )
endif()

# Some of those targets carry LE_COMPILE_OPTIONS, and imgui_lib doesn't.
if(LE_COMPILE_OPTIONS)
    set(options_listing "")
    foreach(target api io pipelines gui le_shell backend_tests imgui_lib)
        string(APPEND options_listing "${target}=$<TARGET_PROPERTY:${target},COMPILE_OPTIONS>\n")
    endforeach()
    file(GENERATE OUTPUT ${PROJECT_BINARY_DIR}/test_fixtures/compile_options.txt CONTENT "${options_listing}")
    add_test(NAME le_compile_options_on_own_targets
        COMMAND ${CMAKE_COMMAND} -DLISTING=${PROJECT_BINARY_DIR}/test_fixtures/compile_options.txt
            "-DOPTIONS=${LE_COMPILE_OPTIONS}" -DWITHOUT=imgui_lib
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/compile_options_test.cmake)
endif()
