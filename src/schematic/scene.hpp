#pragma once

// A schematic ready to be drawn: the symbols of what a Contents shows, the
// nets between them, and where all of it goes.

#include "cell_logic.hpp"
#include "contents.hpp"
#include "grid_layout.hpp"
#include "symbol_drawing.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace le::schematic
{
    enum class SymbolKind : std::uint8_t
    {
        CELL,       // an Instance with nothing inside
        BLOCK,      // one that can be opened
        OPEN_BLOCK, // one shown with what is inside it, a level of its own
        GROUP,      // several Instances shown as one
        INPUT_PORT, // an INOUT Port too
        OUTPUT_PORT,
    };

    struct ScenePin
    {
        Side side = Side::LEFT;
        int row = 0;
        /// @brief An Instance's Pin; invalid on a port's symbol. On a GROUP's,
        /// the first of those it stands for.
        PinId pin;
        /// @brief How many it stands for, on a GROUP: its members' pins of
        /// one name have one for each net wired to something else shown, and
        /// one without a net for the others.
        std::uint32_t count = 1;
        std::string name;
        /// @brief The bit, such as `[3]`, or bits, such as `[3:0]`, of a pin of
        /// a GROUP of a bus's cells that has others of the same name, or is one
        /// member's.
        std::string member;
        /// @brief When it stands for bits of a bus on an Instance: all of them,
        /// `pin` first.
        std::vector<PinId> bits;
        /// @brief The constant it is tied to, such as 0 or 1; else empty.
        /// Supplies and constants are shown at the pin, never wired.
        std::string tied_to;

        friend bool operator==(const ScenePin &, const ScenePin &) = default;
    };

    struct SceneSymbol
    {
        SymbolKind kind = SymbolKind::CELL;
        /// @brief Invalid for a port's symbol; a GROUP's first.
        InstanceId instance;
        /// @brief A GROUP's, in the order of their ids.
        std::vector<InstanceId> members;
        /// @brief A GROUP that is a chain of buffers, whose two pins are those
        /// at its ends.
        bool is_chain = false;
        /// @brief Of a port's symbol.
        PortId port;
        /// @brief When it stands for bits of a bus: all of them, `port` first.
        std::vector<PortId> ports;
        std::string name;
        /// @brief The Design an Instance is of, with the number of them
        /// before it for a GROUP.
        std::string reference;
        std::vector<ScenePin> pins;
        /// @brief An OPEN_BLOCK's inside, as an index into Scene::levels.
        std::uint32_t level = 0;
        /// @brief A cell's of known function, as an index into Scene::drawings;
        /// without one it is a plain box.
        std::optional<std::uint32_t> drawing;

        friend bool operator==(const SceneSymbol &, const SceneSymbol &) = default;
    };

    /// @brief A pin's name as it is drawn, with how many it stands for.
    std::string pin_label(const ScenePin &pin);

    /// @brief The Nets of one Schematic that are one signal, or the bits of a
    /// bus drawn as one wire.
    struct SceneNet
    {
        /// @brief The Net it is named after: a Port's, else the first by name.
        NetId net;
        /// @brief All of them, that one first.
        std::vector<NetId> nets;
        /// @brief Of a bus: the Net each bit is named after, `net` first.
        std::vector<NetId> bits;
        std::string name;
        /// @brief It has pins or ports the schematic doesn't show.
        bool leads_on = false;
        /// @brief How many pins of Instances those are.
        std::size_t pins_not_shown = 0;
        /// @brief The part of its wires that the Contents' path goes along, as
        /// lines between its corners and junctions.
        std::vector<GridLine> on_path;

        friend bool operator==(const SceneNet &, const SceneNet &) = default;
    };

    /// @brief One occurrence of a Schematic: graph.nodes[i] is symbols[i], and
    /// graph.nets[i] is nets[i].
    struct SceneLevel
    {
        Occurrence occurrence;
        SchematicId schematic;
        std::vector<SceneSymbol> symbols;
        std::vector<SceneNet> nets;
        GridGraph graph;
        GridLayout layout;
        /// @brief Where the layout's (0, 0) is, in levels[0]'s.
        GridPoint origin;

        friend bool operator==(const SceneLevel &, const SceneLevel &) = default;
    };

    struct Scene
    {
        /// @brief The top one first, a block's after the one it is in. Empty
        /// when the Contents' Schematic is gone.
        std::vector<SceneLevel> levels;
        std::vector<SymbolDrawing> drawings;

        friend bool operator==(const Scene &, const Scene &) = default;
    };

    struct SceneOptions
    {
        /// @brief A character's width in grid units, which symbols are sized for.
        double character_width = 0.6;
        GridOptions grid{.node_gap = 2};
        /// @brief What cells do, for their symbols; nullptr for boxes only.
        const CellLogicLibrary *logic = nullptr;
    };

    /// @brief Builds and lays out what `contents` shows. The caller holds the
    /// lock on `root`.
    Scene build_scene(const Root &root, const Contents &contents, const SceneOptions &options = {});
}
