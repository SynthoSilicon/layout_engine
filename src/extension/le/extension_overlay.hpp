#pragma once
// The extension SDK's drawing hook: an overlay draws on the design view with
// Blend2D, after Layout Engine's own overlays (selection, rulers, cursor),
// every time the view is drawn. Register one with Registry::add_overlay.

#include "le/extension.hpp"

#include <blend2d/blend2d.h>

namespace le
{
    struct OverlayFrame;
}

namespace le::ext
{
    /// @brief What an overlay draws with, valid for one call. It runs on the
    /// render thread with the session locked for reading: read root() and
    /// your state, but don't open a view (ExtensionContext::read()/write()).
    /// The session lock doesn't cover state a GUI callback or Tcl
    /// command changes: read that with with_data<T>(), and have them write
    /// it the same way. Keep it quick - it runs on every mouse move.
    class OverlayContext
    {
    public:
        OverlayContext(BLContext &canvas, const OverlayFrame &frame, LeHandle *handle, std::string_view extension_name);

        /// @brief The view's pixels. Its state (transform, clip, styles) is
        /// restored after the overlay returns.
        BLContext &canvas() { return canvas_; }
        /// @brief Where a design point (dbu) is on the canvas, mirrored like
        /// the view (WriteView::set_view_flip).
        BLPoint to_pixel(Point dbu) const;
        /// @brief Pixels per dbu.
        double scale() const;
        /// @brief The design area the canvas shows (dbu).
        Rect visible_area() const;
        int width() const;
        int height() const;

        /// @brief The database (read-only; the session is locked).
        const Root &root() const;
        /// @brief The Layout the view shows, invalid while it shows none: an
        /// Abstract, or nothing.
        LayoutId current_layout() const;
        /// @brief This extension's per-session state (ExtensionContext::data).
        template <class T>
        T &data()
        {
            return extension_.data<T>();
        }
        /// @brief ExtensionContext::with_data.
        template <class T, class Fn>
        decltype(auto) with_data(Fn &&fn)
        {
            return extension_.with_data<T>(std::forward<Fn>(fn));
        }

    private:
        BLContext &canvas_;
        const OverlayFrame &frame_;
        LeHandle *handle_;
        ExtensionContext extension_;
    };
}
