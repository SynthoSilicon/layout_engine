#pragma once

// What of a Scene is at a point or in a rectangle, and which netlist objects
// that is. Points are in the grid units of the Scene's top level.

#include "scene.hpp"

#include "../core/session_types.hpp"

#include <compare>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace le::schematic
{
    /// @brief A part of a Scene, by index.
    struct SceneItem
    {
        enum class Kind : std::uint8_t
        {
            SYMBOL,
            PIN, // `pin` of the symbol
            NET,
        };
        Kind kind = Kind::SYMBOL;
        std::uint32_t level = 0;
        std::uint32_t index = 0; // in the level's symbols or nets
        std::uint32_t pin = 0;

        friend auto operator<=>(const SceneItem &, const SceneItem &) = default;
    };

    /// @brief The Layers panel's row of an item.
    SchematicLayer layer_of(const Scene &scene, const SceneItem &item);

    /// @brief What is within `reach` of a point, of the layers that `takes`: a
    /// pin before the net at it, and what is inside an open block before the
    /// block, which is hit at its title only.
    std::optional<SceneItem> item_at(const Scene &scene, double x, double y, double reach, const std::function<bool(SchematicLayer)> &takes);

    /// @brief The symbols and nets that are all within a rectangle. An open
    /// block's inside is left out when all of the block is.
    std::vector<SceneItem> items_in(const Scene &scene, double x0, double y0, double x1, double y1, const std::function<bool(SchematicLayer)> &takes);

    /// @brief The netlist objects an item stands for: several for a group's
    /// symbol, or a pin of one, and for the bits of a bus. Occurrences are from the Contents' top.
    std::vector<SchematicObject> objects_of(const Scene &scene, const SceneItem &item);
}
