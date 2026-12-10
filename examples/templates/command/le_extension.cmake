le_add_extension(tally_ext
    # The core: no Tcl dependency. Defines le_ext_tally_ext_register.
    CORE_SOURCES  src/tally.cpp
    CORE_INCLUDE  include
    # GoogleTest sources, built as tally_ext_tests and run by `le test`.
    TESTS         tests/tally_test.cpp
    # Tcl commands: SWIG declarations, and their C++ (linked into le_tcl only).
    TCL_SWIG      tcl/tally_ext.i
    TCL_SOURCES   tcl/tally_tcl.cpp
)
