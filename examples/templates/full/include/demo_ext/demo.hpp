#pragma once
// demo_ext's core: what its Tcl commands, GUI and tests call. It depends on
// the SDK only, never on Tcl or the GUI, so the tests run without either.

#include <le/extension.hpp>

#include <expected>
#include <string>

namespace demo
{
    /// @brief demo_ext's state for one session, from ctx.data<State>() or
    /// ctx.with_data<State>(). The overlay (render thread), the GUI (GUI
    /// thread) and the Tcl commands (console thread) all use it, so it's
    /// always reached through with_data<State>(), which locks it.
    struct State
    {
        /// @brief Markers add_marker has added this session.
        int markers_added = 0;
        /// @brief Times the mutation listener saw a marker change, undo
        /// and redo included.
        int marker_changes = 0;
        /// @brief Whether the overlay marks the design's origin (a setting).
        bool show_origin = true;
        /// @brief The marker size the GUI uses, in microns (a setting).
        double marker_size_um = 1.0;
    };

    /// @brief How many markers the current layout has (0 if none is current).
    int marker_count(le::ext::ExtensionContext &ctx);

    /// @brief Adds a marker named `name` to the current layout, owning a
    /// `size_um` square at (x_um, y_um), as one undo step. On failure it
    /// changes nothing and returns why: no layout is current, the name is
    /// taken, or there is no Technology to convert microns with.
    std::expected<le::DemoMarkerId, std::string> add_marker(le::ext::ExtensionContext &ctx, const std::string &name, double x_um, double y_um,
                                                              double size_um);

    /// @brief Deletes every marker in the current layout, as one undo step.
    /// Returns how many it deleted.
    int clear_markers(le::ext::ExtensionContext &ctx);
}
