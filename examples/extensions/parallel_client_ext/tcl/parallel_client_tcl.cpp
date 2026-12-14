// parallel_client_ext's Tcl commands' C++ (built into the le_tcl module only).

#include "parallel_client_ext/parallel_client.hpp"

#include <le/extension_tcl.hpp>

int parallel_client_within_limit_cmd(int items)
{
    le::ext::ExtensionContext ctx(le::ext::tcl_session(), "parallel_client_ext");
    return parallel_client::within_limit(ctx, items) ? 1 : 0;
}
