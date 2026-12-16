// parallel_ext's GUI: a toolbar button, with an icon from this extension's
// own sheet, that measures the loop's peak concurrency through its Tcl
// command. It exists so the prebuilt SDK's smoke test builds GUI_SOURCES
// and GUI_ICONS.

#include "parallel_ext/icons.hpp" // generated from gui/icons.svg (GUI_ICONS)

#include <le/extension_gui.hpp>

void le_ext_parallel_ext_register_gui(le::ext::GuiRegistry &registry)
{
    registry.add_toolbar_button({.icon = parallel_ext::icons::icon(parallel_ext::icons::Icon::Lanes),
                                 .label = "Lanes",
                                 .tooltip = "Print the oneTBB loop's peak concurrency (parallel_ext)",
                                 .action = [](le::ext::ExtGuiContext &context)
                                 { context.run_tcl_command("puts [parallel_peak_concurrency 1000]"); }});
}
