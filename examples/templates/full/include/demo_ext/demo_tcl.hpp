#pragma once
// demo_ext's Tcl commands' C++ (built into the le_tcl module only), declared
// to SWIG by tcl/demo_ext.i and wrapped by the procs in tcl/demo_ext.tcl.
// SWIG commands take and return plain C types and report failure with a
// status code: the procs turn that into a Tcl error.

/// @brief How many markers the current layout has.
int demo_marker_count_cmd();
/// @brief 0 if marker <name> was added to the current layout (one undo
/// step), nonzero otherwise.
int demo_add_marker_cmd(const char *name, double x_um, double y_um, double size_um);
/// @brief How many markers it deleted from the current layout (one undo step).
int demo_clear_markers_cmd();
/// @brief How many marker changes the mutation listener has seen.
int demo_marker_changes_cmd();
