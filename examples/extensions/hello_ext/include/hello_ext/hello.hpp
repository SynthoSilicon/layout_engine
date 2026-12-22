#pragma once
#include <le/extension.hpp>

#include <optional>
#include <string>
#include <vector>

namespace hello
{
    /// @brief This extension's per-session state.
    /// @brief hello_ext's per-session state. The overlay (render thread),
    /// the GUI and Tcl commands all use it, so it's always reached through
    /// with_data<State>().
    struct State
    {
        int libraries_added = 0;
        /// @brief The libraries add_library has added, in order: Library's
        /// computed property `hello_added_order` is the place in it.
        std::vector<le::LibraryId> added;
        /// @brief What the GUI names the libraries it adds (a setting).
        std::string library_name = "gui";
        /// @brief Whether the overlay marks the design's origin.
        bool show_origin = true;
        /// @brief The rectangle being dragged in the hello_mark mode (dbu),
        /// which the overlay previews.
        std::optional<le::Rect> mark_preview;
    };

    /// @brief How many libraries the session's database holds (a read).
    int library_count(le::ext::ExtensionContext &ctx);

    /// @brief Adds a library named "hello_<name>", as one undo step (a
    /// WriteView edit). False, changing nothing, if `name` is empty or the
    /// library couldn't be created.
    bool add_library(le::ext::ExtensionContext &ctx, const std::string &name);

    /// @brief Empties State::added: a change to this extension's state that
    /// isn't one to the database.
    void forget_added(le::ext::ExtensionContext &ctx);

    /// @brief Adds a marker (HelloMarker) named `name` to the current layout,
    /// as one undo step. False, changing nothing, if `name` is empty or no
    /// layout is current.
    bool add_marker(le::ext::ExtensionContext &ctx, const std::string &name);

    /// @brief The bodies of the notes (HelloNote, this extension's own
    /// database class) on the library named `library`, in order; empty if
    /// there's no such library.
    std::vector<std::string> notes_on(le::ext::ExtensionContext &ctx, const std::string &library);
}
