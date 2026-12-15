# No LINK for parallel_ext: a [dependencies] extension's core library is
# linked for you.
le_add_extension(parallel_client_ext
    CORE_SOURCES  src/parallel_client.cpp
    CORE_INCLUDE  include
    TESTS         tests/parallel_client_test.cpp
    TCL_SWIG      tcl/parallel_client_ext.i
    TCL_SOURCES   tcl/parallel_client_tcl.cpp
)
