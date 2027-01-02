#pragma once

// The lines of a cell's symbol: gates from its function, or a box with its
// clock and the pins that are active low marked. In grid units from the left
// edge of the symbol and its first pin row, y down.

#include "cell_logic.hpp"
#include "grid_layout.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace le::schematic
{
    struct DrawPoint
    {
        double x = 0;
        double y = 0;

        friend bool operator==(const DrawPoint &, const DrawPoint &) = default;
    };

    struct SymbolDrawing
    {
        struct Outline
        {
            std::vector<DrawPoint> points;
            /// @brief A body, to be filled.
            bool closed = false;

            friend bool operator==(const Outline &, const Outline &) = default;
        };
        struct Text
        {
            DrawPoint at;
            /// @brief 0 starts at the point, 1 ends there.
            double align = 0;
            /// @brief Of the size of other text.
            double size = 1;
            std::string words;

            friend bool operator==(const Text &, const Text &) = default;
        };
        /// @brief In the order to draw them.
        std::vector<Outline> outlines;
        /// @brief The centers of circles with kBubbleRadius.
        std::vector<DrawPoint> bubbles;
        std::vector<Text> texts;
        std::vector<Text> pin_names;

        friend bool operator==(const SymbolDrawing &, const SymbolDrawing &) = default;
    };

    inline constexpr double kBubbleRadius = 0.4;

    struct GateSymbol
    {
        SymbolDrawing drawing;
        /// @brief Where each pin is, by name, from `first_row` on.
        std::map<std::string, int> rows;
        /// @brief How many rows from 0 it takes, and how wide it is.
        int end_row = 0;
        int width = 0;
    };

    /// @brief The symbol of GATES or a MUX. The output is in the row of input
    /// `through`, if it has it, so that a path runs straight through.
    GateSymbol draw_gates(const CellLogic &logic, const std::string &through, int first_row);

    /// @brief The symbol of a tree of buffers: one buffer with `outputs` outputs
    /// in the rows from `first_row` on, their lines longer than `label`, which
    /// reach `width` or further. Only its input is in `rows`.
    GateSymbol draw_tree(const std::string &input, bool inverted, int outputs, int first_row, int label, int width);

    struct BoxPin
    {
        std::string name;
        std::string label;
        Side side = Side::LEFT;
        int row = 0;
    };

    /// @brief A box `width` wide and `rows` high for a FLOP, LATCH or
    /// CLOCK_GATE, or several of them, with these pins.
    SymbolDrawing draw_state_box(const CellLogic &logic, const std::vector<BoxPin> &pins, int width, int rows);
}
