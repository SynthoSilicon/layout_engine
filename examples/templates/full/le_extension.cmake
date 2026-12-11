# How to build the extension: one le_add_extension() call, with paths
# relative to this directory. Leave out what you don't use; only
# CORE_SOURCES is required.
le_add_extension(demo_ext
    # The core: no Tcl or GUI dependency. Defines le_ext_demo_ext_register.
    CORE_SOURCES  src/demo.cpp
    CORE_INCLUDE  include
    # GoogleTest sources, built as demo_ext_tests and run by `le test`.
    TESTS         tests/demo_test.cpp
    # Tcl commands: SWIG declarations, and their C++ (linked into le_tcl only).
    TCL_SWIG      tcl/demo_ext.i
    TCL_SOURCES   tcl/demo_tcl.cpp
    # TCL_SOURCES also define le_ext_demo_ext_init_tcl, for raw Tcl commands.
    TCL_INIT
    # Windows, menus, toolbar buttons and shortcuts (linked into le_shell
    # only). Define le_ext_demo_ext_register_gui.
    GUI_SOURCES   gui/demo_gui.cpp
    # Your own icons for GUI_SOURCES, from an SVG sheet: include
    # "demo_ext/icons.hpp" and use demo_ext::icons::icon(Icon::Name).
    GUI_ICONS     gui/icons.svg
    # Your own third-party libraries, e.g. LINK Boost::graph
)
