// demo_ext's Tcl commands: thin wrappers that make a context for the
// console's session and call the core.

#include "demo_ext/demo.hpp"
#include "demo_ext/demo_tcl.hpp"

#include <le/extension_tcl.hpp>

namespace
{
    // tcl_session() is the session the Tcl console works on.
    le::ext::ExtensionContext context() { return le::ext::ExtensionContext(le::ext::tcl_session(), "demo_ext"); }

    // demo_ext_version: a command made with the raw Tcl API, for what SWIG
    // can't express (a script argument, a callback, a Tcl list result).
    int version_command(ClientData, Tcl_Interp *interp, int, Tcl_Obj *const[])
    {
        Tcl_SetObjResult(interp, Tcl_NewStringObj("demo_ext 0.1.0", -1));
        return TCL_OK;
    }
}

int demo_marker_count_cmd()
{
    le::ext::ExtensionContext ctx = context();
    return demo::marker_count(ctx);
}

int demo_add_marker_cmd(const char *name, double x_um, double y_um, double size_um)
{
    le::ext::ExtensionContext ctx = context();
    return demo::add_marker(ctx, name ? name : "", x_um, y_um, size_um) ? 0 : 1;
}

int demo_clear_markers_cmd()
{
    le::ext::ExtensionContext ctx = context();
    return demo::clear_markers(ctx);
}

int demo_marker_changes_cmd()
{
    return context().with_data<demo::State>([](const demo::State &state) { return state.marker_changes; });
}

// TCL_INIT: called once, when Tcl loads the le_tcl module.
void le_ext_demo_ext_init_tcl(Tcl_Interp *interp)
{
    Tcl_CreateObjCommand(interp, "demo_ext_version", version_command, nullptr, nullptr);
}
