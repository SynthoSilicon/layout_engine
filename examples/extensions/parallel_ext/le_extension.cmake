le_add_extension(parallel_ext
    CORE_SOURCES  src/parallel.cpp
    CORE_INCLUDE  include
    TESTS         tests/parallel_test.cpp
    TCL_SWIG      tcl/parallel_ext.i
    TCL_SOURCES   tcl/parallel_tcl.cpp
    GUI_SOURCES   gui/parallel_gui.cpp
    GUI_ICONS     gui/icons.svg
    # oneTBB: the one Layout Engine runs on, so set_max_concurrency limits
    # this extension's parallel loops too.
    LINK          le::tbb
)
