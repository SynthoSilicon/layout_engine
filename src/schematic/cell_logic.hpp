#pragma once

// What a cell does, as far as its schematic symbol shows it: read from the
// Boolean functions of a Liberty file.

#include <expected>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace le::liberty
{
    struct LibraryBuild; // liberty/builder.hpp
}

namespace le::schematic
{
    /// @brief One gate, or a pin where `inputs` is empty.
    struct Gate
    {
        enum class Shape
        {
            PIN,
            BUFFER,
            AND,
            OR,
            XOR,
        };
        Shape shape = Shape::PIN;
        /// @brief Has a bubble at its output.
        bool inverted = false;
        std::vector<Gate> inputs;
        /// @brief Of a PIN.
        std::string pin;

        friend bool operator==(const Gate &, const Gate &) = default;
    };

    struct CellLogic
    {
        enum class Kind
        {
            GATES,      // `gates`
            MUX,        // `data`[1] when `select` is 1, else `data`[0]
            FLOP,       // a box, with a triangle at `clock`
            LATCH,      // a box; `clock` is its enable
            CLOCK_GATE, // a box, with a triangle at `clock`
        };
        Kind kind = Kind::GATES;
        /// @brief The one output of GATES and a MUX.
        std::string output;
        Gate gates;
        std::string data[2];
        std::string select;
        /// @brief A MUX has a bubble at its output.
        bool inverted = false;
        /// @brief GATES that drive only while this pin is 1; "" for always.
        std::string enable;
        std::string clock;
        /// @brief Pins with a bubble on a box, or an `enable` with one: they
        /// act when 0, or a clock when it falls.
        std::set<std::string> active_low;
        /// @brief The set and the reset pins of a FLOP or LATCH.
        std::set<std::string> sets, resets;

        /// @brief A register, latch or clock gate.
        bool has_state() const { return kind != Kind::GATES && kind != Kind::MUX; }
        /// @brief Whether a clock goes on through it.
        bool passes_clock() const { return kind == Kind::CLOCK_GATE; }

        friend bool operator==(const CellLogic &, const CellLogic &) = default;
    };

    /// @brief By the cell's name. A cell that can only be drawn as a plain box
    /// isn't there: one with several outputs and no state, or a function that
    /// needs a pin twice.
    using CellLogicLibrary = std::map<std::string, CellLogic, std::less<>>;

    /// @brief The gates of a Liberty function, which each input feeds once:
    /// `!((A & B) | C)` is an OR with a bubble and an AND before it. A PIN with
    /// nothing in front of it is a BUFFER. Nothing for one that isn't so.
    std::expected<Gate, std::string> gates_of(std::string_view function);

    /// @brief Adds the cells of a Liberty file, `.gz` too, to `library`. A cell
    /// it has already is replaced. An error when the file can't be read.
    std::expected<void, std::string> read_cell_logic(const std::string &path, CellLogicLibrary &library);

    /// @brief Adds the cells of a library read whole, as read_cell_logic does.
    void add_cell_logic(const liberty::LibraryBuild &built, CellLogicLibrary &library);
}
