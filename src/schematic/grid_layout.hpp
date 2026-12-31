#pragma once

// Places a schematic's symbols on a grid and draws its nets as horizontal and
// vertical lines. It knows nothing of the database: symbols are boxes with
// pins on their left and right sides, nets are lists of pins.
//
// Symbols stand in columns, signals running left to right, with the wires'
// vertical parts in the channels between them. No two nets' wires ever lie on
// top of each other; they only cross, and the order of the symbols in each
// column and of the wires in each channel is chosen to cross little. The same
// graph always gives the same layout.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace le::schematic
{
    enum class Side : std::uint8_t
    {
        LEFT,
        RIGHT,
    };

    /// @brief Which column a node is held in.
    enum class Column : std::uint8_t
    {
        ANY,
        FIRST, // input ports
        LAST,  // output ports
    };

    /// @brief The distance between two pin rows. Pins are at even y, so odd
    /// ones are free for a wire that has to change track within a channel.
    inline constexpr int kRowPitch = 2;

    struct GridNode
    {
        /// @brief In grid units, at least 1.
        int width = 4;
        /// @brief How many pin rows it is high, at least 1.
        int rows = 1;
        Column column = Column::ANY;

        friend bool operator==(const GridNode &, const GridNode &) = default;
    };

    /// @brief One end of a net. A node has at most one pin per side and row.
    struct GridPin
    {
        std::uint32_t node = 0;
        Side side = Side::LEFT;
        /// @brief From 0, the top one, to its node's `rows` - 1.
        int row = 0;

        friend bool operator==(const GridPin &, const GridPin &) = default;
    };

    struct GridNet
    {
        /// @brief Those on a RIGHT side are taken as the net's drivers.
        std::vector<GridPin> pins;

        friend bool operator==(const GridNet &, const GridNet &) = default;
    };

    /// @brief A node on the spine, with the rows of the pins it is entered
    /// and left by.
    struct SpineStep
    {
        std::uint32_t node = 0;
        int in_row = 0;
        int out_row = 0;

        friend bool operator==(const SpineStep &, const SpineStep &) = default;
    };

    struct GridGraph
    {
        std::vector<GridNode> nodes;
        std::vector<GridNet> nets;
        /// @brief Nodes, such as a timing path's cells, that stand in this
        /// order from left to right, each at the height at which the wire from
        /// the one before is straight. All else gives way. A node's second
        /// time in it is left out.
        std::vector<SpineStep> spine;

        friend bool operator==(const GridGraph &, const GridGraph &) = default;
    };

    /// @brief y grows downwards.
    struct GridPoint
    {
        int x = 0;
        int y = 0;

        friend auto operator<=>(const GridPoint &, const GridPoint &) = default;
    };

    /// @brief A horizontal or vertical piece of a net, a <= b.
    struct GridLine
    {
        GridPoint a;
        GridPoint b;

        friend bool operator==(const GridLine &, const GridLine &) = default;
    };

    struct GridWires
    {
        std::vector<GridLine> lines;
        /// @brief Where three or more of its lines meet, to be drawn as a dot
        /// (lines of two nets that cross have none).
        std::vector<GridPoint> junctions;

        friend bool operator==(const GridWires &, const GridWires &) = default;
    };

    struct GridLayout
    {
        /// @brief Each node's left edge and the y of its first pin row. Its
        /// box covers x to x + width and y - 1 to y + 2 * rows - 1.
        std::vector<GridPoint> nodes;
        std::vector<GridWires> nets;
        /// @brief Everything is within (0, 0) to (width, height).
        int width = 0;
        int height = 0;

        friend bool operator==(const GridLayout &, const GridLayout &) = default;
    };

    struct GridOptions
    {
        /// @brief Free pin rows between two nodes above each other.
        int node_gap = 1;
        /// @brief Free grid units between groups of nodes that no net connects.
        int group_gap = 6;
        /// @brief Lays all nodes out as one group, connected or not, so that
        /// every FIRST node is at the left edge and every LAST at the right.
        bool one_group = false;
    };

    /// @brief Lays out `graph`. Every net with two or more pins is wired from
    /// each to all others; one with a single pin gets a short stub.
    GridLayout lay_out(const GridGraph &graph, const GridOptions &options = {});

    /// @brief How many times lines of different nets cross.
    std::size_t count_crossings(const GridLayout &layout);
}
