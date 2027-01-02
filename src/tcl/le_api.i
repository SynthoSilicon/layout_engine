// SWIG interface turning le_tcl_shim.hpp into the loadable le_tcl Tcl
// extension. Its one custom mechanism is a typemap converting a Tcl list
// of doubles into the flat `(const double*, int32_t count)` pairs
// create_shape_cmd/update_shape_cmd's own generated -rects/-polygons/
// -paths parameters take (le_api_generated_i_j2.py's own %apply lines,
// see Klass.list_compound_swig_applies() in codegen/codegen/schema.py),
// so a Tcl caller passes a real (possibly nested) list rather than
// pre-flattening into a raw C array by hand.
//
// Wraps le_tcl_shim.hpp: the Tcl-facing surface has no visible handle and
// uses domain verb names. le_tcl_shim.hpp/.cpp supplies both by opening
// the C++ views (views.hpp) on a hidden process-global LeHandle*.
//
// AbstractId/DesignId cross this boundary packed into a plain `long
// long`, not as a wrapped C struct - see le_tcl_shim.hpp's own "IDs"
// comment for why (avoids custom struct typemaps; `long long`/`int32_t`
// are fundamental/portable types SWIG already knows how to marshal
// to/from a Tcl integer). TerminalId/TerminalPortId/ObstructionId/
// ShapeId cross as type-prefixed `const char*` friendly strings instead
// (`"terminal:NAME"`/`"terminal_port:N"`/`"obstruction:N"`/`"shape:N"` - see
// le_tcl_shim.hpp's own "IDs" comment) - SWIG's built-in string typemap
// already handles plain `const char*` params/returns, so this needs no
// typemap of its own either - only the coordinate-list one below.
//
// `-flag value` commands (create_terminal, update_terminal,
// create_shape, ...) are declared here under their internal `*_cmd`
// name, taking plain positional arguments - SWIG-wrapped C++ functions
// are always positional. le_tcl_procs.tcl supplies the real, flag-
// parsing command name on top of each (see its own header comment for
// why that split exists).
%module le_tcl

%{
#include "le_tcl_shim.hpp"
#include "le/extension_tcl.hpp"
#include "token_order.hpp"
#include <string>
#include <vector>

// Sorts a list of tokens by le::token_before and leaves out repeated ones. It works on Tcl's own
// objects, as copying the strings of a million pins would take longer than sorting them.
static int sort_tokens_cmd(ClientData, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
{
    if (objc != 2)
    {
        Tcl_WrongNumArgs(interp, 1, objv, "tokens");
        return TCL_ERROR;
    }
    int count;
    Tcl_Obj **elements;
    if (Tcl_ListObjGetElements(interp, objv[1], &count, &elements) != TCL_OK)
    {
        return TCL_ERROR;
    }
    std::vector<le::Token<Tcl_Obj *>> tokens;
    tokens.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i)
    {
        int length;
        const char *text = Tcl_GetStringFromObj(elements[i], &length);
        tokens.push_back({{text, static_cast<size_t>(length)}, elements[i]});
    }
    le::sort_tokens(tokens);
    std::vector<Tcl_Obj *> sorted;
    sorted.reserve(tokens.size());
    for (const auto &token : tokens)
    {
        sorted.push_back(token.object);
    }
    Tcl_SetObjResult(interp, Tcl_NewListObj(static_cast<int>(sorted.size()), sorted.data()));
    return TCL_OK;
}
%}

%native(sort_tokens_cmd) int sort_tokens_cmd(ClientData, Tcl_Interp *, int, Tcl_Obj *const[]);

// The module links its own copy of every extension, so it registers them
// itself when Tcl loads it (le_shell's own copy registers in main()), then
// runs their Tcl init hooks.
%init %{
    le::ext::register_all();
    le::ext::init_tcl(interp);
%}

// A C++ exception from any wrapped call becomes a Tcl error carrying its
// message, instead of terminating the process.
%include <exception.i>
%exception {
    try
    {
        $action
    }
    catch (const std::exception &error)
    {
        SWIG_exception_fail(SWIG_RuntimeError, error.what());
    }
    catch (...)
    {
        SWIG_exception_fail(SWIG_UnknownError, "unknown C++ exception");
    }
}

// Gives SWIG a portable definition of int32_t/int64_t (and their Tcl
// marshalling) independent of whatever <cstdint> resolves to on this
// toolchain - needed so the typemap pattern below (and the plain
// int32_t point_coord_count/coord_count parameters elsewhere) actually
// matches.
%include <stdint.i>

// A command returning a bool gives true or false, as a bool property does.
%typemap(out) bool {
    Tcl_SetObjResult(interp, Tcl_NewStringObj($1 ? "true" : "false", -1));
}

// --- Coordinate-list typemap ---
//
// Converts a Tcl list of doubles ($input) into the temp buffer's backing
// storage, then hands the CRUD shim function a plain (const double*,
// int32_t count) pair pointing into it. `temp` is declared as a typemap
// local variable (the third parens block) so it lives for the whole
// wrapper function body, not just this typemap's own code block -
// otherwise $1 would point into a vector already destroyed by the time
// the wrapped function runs.
%typemap(in) (const double *POINTS_ARRAY_UM, int32_t POINTS_COORD_COUNT) (std::vector<double> temp) {
    int listc;
    Tcl_Obj **listv;
    if (Tcl_ListObjGetElements(interp, $input, &listc, &listv) != TCL_OK) {
        SWIG_fail;
    }
    temp.resize(static_cast<size_t>(listc));
    for (int i = 0; i < listc; i++) {
        double val;
        if (Tcl_GetDoubleFromObj(interp, listv[i], &val) != TCL_OK) {
            SWIG_fail;
        }
        temp[static_cast<size_t>(i)] = val;
    }
    $1 = temp.empty() ? nullptr : temp.data();
    $2 = static_cast<int32_t>(listc);
}


// --- String-list typemaps ---
//
// A Tcl list of strings, and a Tcl list of such lists, as the vectors the
// report-table commands take; `temp` lives for the whole wrapper.
%typemap(in) const std::vector<std::string> &STRING_LIST (std::vector<std::string> temp) {
    int listc;
    Tcl_Obj **listv;
    if (Tcl_ListObjGetElements(interp, $input, &listc, &listv) != TCL_OK) {
        SWIG_fail;
    }
    for (int i = 0; i < listc; i++) {
        temp.emplace_back(Tcl_GetString(listv[i]));
    }
    $1 = &temp;
}
%typemap(in) const std::vector<std::vector<std::string>> &STRING_TABLE (std::vector<std::vector<std::string>> temp) {
    int listc;
    Tcl_Obj **listv;
    if (Tcl_ListObjGetElements(interp, $input, &listc, &listv) != TCL_OK) {
        SWIG_fail;
    }
    temp.resize(static_cast<size_t>(listc));
    for (int i = 0; i < listc; i++) {
        int rowc;
        Tcl_Obj **rowv;
        if (Tcl_ListObjGetElements(interp, listv[i], &rowc, &rowv) != TCL_OK) {
            SWIG_fail;
        }
        for (int j = 0; j < rowc; j++) {
            temp[static_cast<size_t>(i)].emplace_back(Tcl_GetString(rowv[j]));
        }
    }
    $1 = &temp;
}
%apply const std::vector<std::string> &STRING_LIST { const std::vector<std::string> &tables, const std::vector<std::string> &objects, const std::vector<std::string> &points, const std::vector<std::string> &sources, const std::vector<std::string> &through, const std::vector<std::string> &files, const std::vector<std::string> &skip };
%apply const std::vector<std::vector<std::string>> &STRING_TABLE { const std::vector<std::vector<std::string>> &columns, const std::vector<std::vector<std::string>> &rows };

int read_lef(const char *path, const char *library_name);
int read_def(const char *path, const char *library_name);
int read_def_placements_cmd(const char *path, const char *layout_token);
const char *read_spef_cmd(const char *path, const char *corner, double scale_res, double scale_cap, double scale_coupling, const char *instance);
int write_spef_cmd(const char *path, const char *corner);
const char *replace_report_table_cmd(const char *name, const char *description, const char *source,
                                     const std::vector<std::vector<std::string>> &columns, const std::vector<std::vector<std::string>> &rows);
int delete_report_tables_cmd(const char *source);
const char *write_report_csv_cmd(const char *directory, const std::vector<std::string> &tables);
int read_verilog_cmd(const char *paths, int is_netlist, const char *library_name);
int link_unresolved_instances_cmd();
int write_verilog_stubs_cmd(const char *path, const char *library_token);
int write_verilog_cmd(const char *path, const char *schematic_token, int empty_modules);
int get_instances_by_path_cmd(const char *of_schematic, const char *path, const char *filter_expression);
int get_nets_by_path_cmd(const char *of_schematic, const char *path, const char *filter_expression);
int get_ports_by_path_cmd(const char *of_schematic, const char *path, const char *filter_expression);
int get_leaf_pins_cmd(const char *net_token, const char *name_expression, const char *filter_expression);
int get_connected_nets_cmd(const char *net_token, const char *name_expression, const char *filter_expression);
int delete_net_cascade_cmd(const char *id);
const char *rename_net_cmd(const char *id, const char *new_name);
const char *rename_instance_cmd(const char *id, const char *new_name);
int design_count();
const char *design_name(int index);
int property_path_failed();
void set_viewport_size_cmd(int width_px, int height_px);
int viewport_width();
int viewport_height();

long long design_abstract_id(int design_index);
long long design_by_name(const char *name);
const char *technology_id();
int set_current_design_abstract_cmd(long long design_id);
int set_current_design_layout_cmd(long long design_id);
int open_schematic_cmd(long long design_id);
void zoom_cmd(double factor);
void zoom_area_cmd(double ll_x_um, double ll_y_um, double ur_x_um, double ur_y_um, int padding_px);
void set_layer_visible_cmd(const char *layer_name, bool visible);
int dump_png_cmd(const char *path);
int schematic_show_cmd(const std::vector<std::string> &objects, int all, int add);
int schematic_show_path_cmd(const std::vector<std::string> &points, int add);
int schematic_show_clock_cmd(const std::vector<std::string> &sources, const std::vector<std::string> &through, int group, int add);
int schematic_show_fan_cmd(const std::vector<std::string> &objects, int fanin, int levels, int add);
int schematic_collapse_cmd(int buses, int registers, int buffers, int trees);
int schematic_expand_cmd(const std::vector<std::string> &objects);
int schematic_hide_cmd(const std::vector<std::string> &objects);
int schematic_open_cmd(const std::vector<std::string> &objects, int open);
int read_liberty_cmd(const std::vector<std::string> &files, const std::vector<std::string> &skip, int verbose, int symbols);
const char *read_liberty_at_cmd(int index);
const char *read_liberty_messages_cmd();
const char *liberty_report_cmd(const char *library, const char *cells, int unread);
int schematic_layer_cmd(const char *name, int selectable, int value);
int schematic_objects_cmd();
const char *schematic_objects_at_cmd(int index);
int schematic_write_svg_cmd(const char *path);
int write_lef_cmd(const char *path, const char *abstract_tokens, const char *library_token, int32_t layer_write_mode);
int write_def_cmd(const char *path, const char *layout_token);
int write_db_cmd(const char *path, int with_session);
int read_db_cmd(const char *path, int with_session);
const char *db_info_cmd(const char *path);
const char *migrate_db_cmd(const char *in_path, const char *out_path);
int selection_count_cmd();
const char *get_selection_at_cmd(int index);
int select_cmd(const char *token);
const char *last_error_cmd();
int terminal_columns_cmd();
bool get_layer_visible_cmd(const char *layer_name);
void set_layer_selectable_cmd(const char *layer_name, bool selectable);
bool get_layer_selectable_cmd(const char *layer_name);
void set_purpose_visible_cmd(int purpose, bool visible);
bool get_purpose_visible_cmd(int purpose);
void set_purpose_selectable_cmd(int purpose, bool selectable);
bool get_purpose_selectable_cmd(int purpose);
int purpose_kind_count_cmd();
const char *purpose_name_cmd(int purpose);
bool purpose_visible_by_default_cmd(int purpose);
void set_object_filter_visible_cmd(int filter, const char *value, bool visible);
bool get_object_filter_visible_cmd(int filter, const char *value);
void set_object_filter_selectable_cmd(int filter, const char *value, bool selectable);
bool get_object_filter_selectable_cmd(int filter, const char *value);
void set_mode_cmd(int mode);
int get_mode_cmd();
int set_extension_mode_cmd(const char *name);
const char *get_extension_mode_cmd();
const char *extension_modes_cmd();
void clear_rulers_cmd();
void deselect_all_cmd();
void arm_move_cmd();
int selected_locked_placement_count_cmd();
bool is_move_anchored_cmd();
int delete_selected_pieces_cmd();
void set_placement_snap_mode_cmd(int mode);
int get_placement_snap_mode_cmd();
bool is_placement_snap_mode_available_cmd(int mode);
int set_view_flip_cmd(int flip);
int get_view_flip_cmd();
int apply_placement_orientation_op_cmd(int op);
void arm_resize_cmd();
void set_shape_snap_mode_cmd(int kind, int mode);
int get_shape_snap_mode_cmd(int kind);
bool is_shape_snap_mode_available_cmd(int kind, int mode);
void request_show_gui_cmd();
void request_close_gui_cmd();
int has_unsaved_database_changes_cmd();
int has_unsaved_settings_cmd();
void set_session_handle(long long handle_address);

// --- Terminal/TerminalPort/Obstruction CRUD is fully generated now
// (create_X_cmd/update_X_cmd/delete_X_cmd - le_api_generated.i) ---

// --- Shape (create_shape_cmd/update_shape_cmd/delete_shape_cmd are
// generated - create_shape_cmd unifies the former
// create_terminal_port_shape_cmd/create_obstruction_shape_cmd split) ---
const char *shape_layer_name(const char *id);

int shape_rect_count(const char *id);
const char *shape_rect_at(const char *id, int index);
int remove_shape_rect(const char *id, int index);

int shape_polygon_count(const char *id);
int shape_polygon_point_count(const char *id, int polygon_index);
const char *shape_polygon_point_at(const char *id, int polygon_index, int point_index);
int remove_shape_polygon(const char *id, int polygon_index);

int shape_path_count(const char *id);
double shape_path_width_um(const char *id, int path_index);
int shape_path_point_count(const char *id, int path_index);
const char *shape_path_point_at(const char *id, int path_index, int point_index);
int remove_shape_path(const char *id, int path_index);

// --- shape_* operations - each takes a
// space-separated shape token list; an empty -layer/-parent token means
// "omitted". Creating ones return how many Shapes they made (read back via
// shape_op_results_cmd), -1 on failure (reason logged), -2 for an unknown
// -layer token, -3 for an unknown/unsupported -parent token.
int shape_copy_cmd(const char *shape_tokens, const char *layer_token, const char *parent_token);
int shape_boolean_cmd(const char *shape_tokens_a, const char *shape_tokens_b, int op, const char *layer_token, const char *parent_token);
int shape_to_polygon_cmd(const char *shape_tokens, const char *layer_token, const char *parent_token);
int shape_to_rects_cmd(const char *shape_tokens, int vertical, const char *layer_token, const char *parent_token);
int shape_size_cmd(const char *shape_tokens, double dx_um, double dy_um, const char *layer_token, const char *parent_token);
int shape_path_cmd(const char *shape_tokens, double width_um, const char *layer_token, const char *parent_token);
int shape_change_layer_cmd(const char *shape_tokens, const char *layer_token);
const char *shape_op_results_cmd(int count);
const char *shape_bbox_cmd(const char *shape_tokens);

// --- Editing / undo-redo ---
void begin_command(const char *label);
int end_command(int succeeded);
long long command_scope_begin(const char *label, int reads);
void command_scope_end(long long scope, int succeeded);
int undo_command();
int redo_command();
int command_history_count();
const char *command_history_at(int index);

int get_hierarchy_depth_command();
void set_hierarchy_depth_command(int depth);
int get_flightline_max_fanout_command();
void set_flightline_max_fanout_command(int max_fanout);
int get_undo_limit_command();
void set_undo_limit_command(int limit);
double get_grid_spacing_um_command(int major);
void set_grid_spacing_um_command(double minor_um, double major_um);
bool get_confirm_overwrite_command();
void set_confirm_overwrite_command(int confirm);
const char *get_schematic_register_split_command();
void set_schematic_register_split_command(int clock, int set, int reset);
const char *get_theme_command();
int set_theme_command(const char *name);
int theme_count_command();
const char *theme_name_command(int index);
double get_ruler_label_size_command();
void set_ruler_label_size_command(double px);
double get_label_min_size_command();
void set_label_min_size_command(double px);
double get_label_max_size_command();
void set_label_max_size_command(double px);
int set_layer_color_command(const char *layer, const char *color);
void reset_layer_color_command(const char *layer);
const char *get_layer_color_command(const char *layer);
int save_settings_command(const char *path);
int load_settings_command(const char *path);
const char *default_settings_path_command();
const char *generated_procs_default_path_command();

int get_max_concurrency_command();
void set_max_concurrency_command(int max_concurrency);
const char *get_user_units_command();
int set_user_unit_command(const char *quantity_name, const char *unit);

// --- Generated TCL property-reading surface (see CLAUDE.md's
// TCL section) - never edit generated/tcl/le_api_generated.i directly,
// codegen rewrites it on every build that needs it. ---
%include "generated/tcl/le_api_generated.i"

// --- Extensions' Tcl commands (their TCL_SWIG files), generated from
// LE_EXTENSION_DIRS by cmake/le_extensions.cmake. ---
%include "generated/extensions/le_api_extensions.i"
