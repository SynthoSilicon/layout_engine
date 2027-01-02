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
        BUS_TAP, // where wires part from a bus, or make one: no object of the netlist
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
        /// a GROUP of a bus's cells that is a bus, has others of the same name,
        /// or is one member's.
        std::string member;
        /// @brief When it stands for bits of a bus: the Pin of each, in the
        /// order its name has them, `pin` first.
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
        /// @brief A GROUP that is a tree of buffers: it has one input, and an
        /// output for each set of signals that the loads shown are on.
        bool is_tree = false;
        /// @brief Of a port's symbol.
        PortId port;
        /// @brief When it stands for bits of a bus: the Port of each, in the
        /// order its name has them, `port` first.
        std::vector<PortId> ports;
        std::string name;
        /// @brief The Design an Instance is of, with the number of them
        /// before it for a GROUP.
        std::string reference;
        /// @brief A BUS_TAP's are the bus first, then the wires that part from
        /// it or make it, each named by its bits.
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
    /// bus drawn as one wire. A signal is in several when it parts from a bus:
    /// in the bus, and in what leads on from its BUS_TAP. So is one of a tree
    /// of buffers, when its loads are of several sets.
    struct SceneNet
    {
        /// @brief The Net it is named after: a Port's, else the first by name.
        NetId net;
        /// @brief All of them, that one first.
        std::vector<NetId> nets;
        /// @brief Of a bus: the Net each bit is named after, `net` first, in
        /// the order in which all of its pins have them.
        /// Of a tree's wire: each signal's.
        std::vector<NetId> bits;
        /// @brief Its signals, if several, come from one tree of buffers, and
        /// are no bus.
        bool of_tree = false;
        std::string name;
        /// @brief It has pins or ports the schematic doesn't show.
        bool leads_on = false;
        /// @brief How many pins of Instances those are, in one of the nets a
        /// signal is in.
        std::size_t pins_not_shown = 0;
        /// @brief The part of its wires that the Contents' path goes along, as
        /// lines between its corners and junctions.
        std::vector<GridLine> on_path;

        friend bool operator==(const SceneNet &, const SceneNet &) = default;
    };

    /// @brief What is written at a net's driver: how many bits, or nets of a
    /// tree, it is, and how many pins aren't shown.
    std::string net_label(const SceneNet &net);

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

    /// @brief The part of a net's wires that is in the level's BUS_TAPs, in the
    /// level's coordinates, and the names of those that part from a bus.
    struct TapWires
    {
        struct Line
        {
            DrawPoint a;
            DrawPoint b;
        };
        std::vector<Line> lines;
        std::vector<SymbolDrawing::Text> names;
    };
    TapWires tap_wires(const SceneLevel &level, std::size_t net);

    /// @brief Where the words at a net's driver `pin` go, in the level's
    /// coordinates: after the symbol, or on a tree's own output line.
    SymbolDrawing::Text net_label_at(const SceneLevel &level, const GridPin &pin, std::string words);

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
