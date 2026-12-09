// demo_ext's commands, %include'd into the le_tcl module (TCL_SWIG). The
// block between %{ and %} is copied into SWIG's wrapper as it is.
%{
#include "demo_ext/demo_tcl.hpp"
%}

int demo_marker_count_cmd();
int demo_add_marker_cmd(const char *name, double x_um, double y_um, double size_um);
int demo_clear_markers_cmd();
int demo_marker_changes_cmd();
