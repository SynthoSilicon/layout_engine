// tally_ext's Tcl commands' C++ (built into the le_tcl module only): thin
// wrappers that make a context for the console's session and call the core.

#include "tally_ext/tally.hpp"

#include <le/extension_tcl.hpp>

int tally_placement_count_cmd()
{
    // tcl_session() is the session the Tcl console works on.
    le::ext::ExtensionContext ctx(le::ext::tcl_session(), "tally_ext");
    return tally::placement_count(ctx);
}
