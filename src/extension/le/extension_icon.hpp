#pragma once
// Icons for an extension's toolbar buttons and modes: the built-in set
// (le::Icon) or the extension's own, generated from an SVG sheet by
// le_add_extension(... GUI_ICONS <sheet.svg>) into `<name>/icons.hpp`.
// Both are drawn the same way, so an extension's icons take the theme's
// colors and stay sharp at any size.

#include "generated/gui/icons.hpp"

#include <cstdint>
#include <span>

namespace le::ext
{
    /// @brief A set of icons as polylines in a square viewBox: the built-in
    /// one, or one GUI_ICONS generated (constant data, so it lives as long
    /// as the program).
    struct IconSet
    {
        std::span<const icon_data::Point> points;
        std::span<const icon_data::Polyline> polylines;
        std::span<const icon_data::IconEntry> icons;
        float view_box_size = icon_data::kViewBoxSize;
    };

    /// @brief The built-in icons, as an IconSet.
    inline constexpr IconSet kBuiltinIcons{icon_data::kPoints, icon_data::kPolylines, icon_data::kIcons, icon_data::kViewBoxSize};

    /// @brief One icon of a set: a built-in le::Icon converts to it, and a
    /// GUI_ICONS header's `icon(Icon)` makes one of the extension's own.
    class IconRef
    {
    public:
        constexpr IconRef(Icon icon = Icon{}) : set_(&kBuiltinIcons), index_(static_cast<uint16_t>(icon)) {}
        constexpr IconRef(const IconSet &set, uint16_t index) : set_(&set), index_(index) {}

        constexpr const IconSet &set() const { return *set_; }
        constexpr uint16_t index() const { return index_; }
        /// @brief Its entry; a default one (no polylines) if `index` is out of range.
        constexpr const icon_data::IconEntry &entry() const
        {
            static constexpr icon_data::IconEntry kNone{"", 0, 0, 1.0f};
            return index_ < set_->icons.size() ? set_->icons[index_] : kNone;
        }

        /// @brief The same icon of the same set.
        constexpr bool operator==(const IconRef &) const = default;

    private:
        const IconSet *set_;
        uint16_t index_;
    };
}
