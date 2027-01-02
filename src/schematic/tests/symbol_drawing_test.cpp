#include "../symbol_drawing.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>

using namespace le::schematic;

namespace
{
    CellLogic gates(const std::string &function) { return {.output = "Z", .gates = gates_of(function).value()}; }

    // Every pin has a row of its own from the first on, a line from its place
    // on the edge, and its name; and all of it is within the symbol.
    void check(const GateSymbol &symbol, const std::string &output, int first_row)
    {
        const auto line_at = [&](double x, int row)
        {
            return std::ranges::any_of(symbol.drawing.outlines, [&](const SymbolDrawing::Outline &outline)
                                       {
                                           return !outline.closed && std::ranges::find(outline.points, DrawPoint{x, static_cast<double>(kRowPitch * row)}) != outline.points.end();
                                       });
        };
        std::set<int> rows;
        for (const auto &[pin, row] : symbol.rows)
        {
            EXPECT_GE(row, first_row) << pin;
            EXPECT_LT(row, symbol.end_row) << pin;
            EXPECT_TRUE(line_at(pin == output ? symbol.width : 0, row)) << pin;
            if (pin != output)
            {
                EXPECT_TRUE(rows.insert(row).second) << pin;
                EXPECT_TRUE(std::ranges::any_of(symbol.drawing.pin_names, [&](const auto &name) { return name.words == pin; })) << pin;
            }
        }
        // A body is filled, which takes each of its points once.
        for (const SymbolDrawing::Outline &outline : symbol.drawing.outlines)
            for (std::size_t i = 0; outline.closed && i < outline.points.size(); ++i)
                EXPECT_FALSE(outline.points[i] == outline.points[(i + 1) % outline.points.size()]);
        for (const SymbolDrawing::Outline &outline : symbol.drawing.outlines)
            for (const DrawPoint &point : outline.points)
            {
                EXPECT_GE(point.x, 0);
                EXPECT_LE(point.x, symbol.width);
                EXPECT_LE(point.y, kRowPitch * symbol.end_row);
            }
    }
}

TEST(SymbolDrawing, EachGateReachesItsPins)
{
    for (const char *function : {"A", "!A", "A&B", "!(A|B|C)", "A^B", "!(A^B^C)", "!((A1&A2)|(B1&B2)|C)", "!(A_N&B&C&D)", "!((A1|A2)&(B1|B2)&(C1|C2|C3))", "((A&B)|C)^D"})
        for (const int first_row : {0, 1})
        {
            SCOPED_TRACE(function);
            const CellLogic logic = gates(function);
            check(draw_gates(logic, "", first_row), "Z", first_row);
        }
}

TEST(SymbolDrawing, APathRunsStraightThroughAnyInput)
{
    for (const char *function : {"!A", "A&B", "!(A|B|C)", "!((A&B)|(C&D)|E)", "!((A|B|C)&D)"})
    {
        const CellLogic logic = gates(function);
        for (const auto &[pin, row] : draw_gates(logic, "", 1).rows)
        {
            if (pin == "Z")
                continue;
            SCOPED_TRACE(std::string(function) + " through " + pin);
            const GateSymbol symbol = draw_gates(logic, pin, 1);
            EXPECT_EQ(symbol.rows.at(pin), symbol.rows.at("Z"));
            check(symbol, "Z", 1);
        }
    }
}

TEST(SymbolDrawing, BubblesShowWhatIsInverted)
{
    EXPECT_EQ(draw_gates(gates("A&B"), "", 1).drawing.bubbles.size(), 0u);
    EXPECT_EQ(draw_gates(gates("!(A&B)"), "", 1).drawing.bubbles.size(), 1u);
    EXPECT_EQ(draw_gates(gates("!(!A&B&C)"), "", 1).drawing.bubbles.size(), 2u);

    CellLogic tri_state = gates("!A");
    tri_state.enable = "EN";
    GateSymbol symbol = draw_gates(tri_state, "", 1);
    check(symbol, "Z", 1);
    EXPECT_EQ(symbol.drawing.bubbles.size(), 1u);
    tri_state.active_low = {"EN"};
    EXPECT_EQ(draw_gates(tri_state, "", 1).drawing.bubbles.size(), 2u);
}

TEST(SymbolDrawing, AMultiplexerNamesItsDataInputs)
{
    const CellLogic mux{.kind = CellLogic::Kind::MUX, .output = "Z", .data = {"D0", "D1"}, .select = "S"};
    for (const char *through : {"", "D0", "D1"})
    {
        const GateSymbol symbol = draw_gates(mux, through, 1);
        check(symbol, "Z", 1);
        if (*through)
            EXPECT_EQ(symbol.rows.at(through), symbol.rows.at("Z"));
        // Each figure is in the row of the input it stands for.
        for (const auto &text : symbol.drawing.texts)
            EXPECT_EQ(text.at.y, kRowPitch * symbol.rows.at("D" + text.words));
        EXPECT_EQ(symbol.drawing.texts.size(), 2u);
    }
}

TEST(SymbolDrawing, AStateBoxMarksItsClockAndActiveLowPins)
{
    const std::vector<BoxPin> pins{{"D", "D", Side::LEFT, 1}, {"CK", "CK", Side::LEFT, 2}, {"RN", "RN", Side::LEFT, 3}, {"Q", "Q x4", Side::RIGHT, 1}};
    const auto notches = [](const SymbolDrawing &drawing)
    { return std::ranges::count_if(drawing.outlines, [](const auto &outline) { return !outline.closed && outline.points.size() == 3; }); };
    CellLogic flop{.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"RN"}};
    const SymbolDrawing drawing = draw_state_box(flop, pins, 8, 5);
    EXPECT_EQ(notches(drawing), 1);
    ASSERT_EQ(drawing.bubbles.size(), 1u);
    EXPECT_EQ(drawing.bubbles[0].y, kRowPitch * 3);
    EXPECT_EQ(drawing.pin_names.size(), 4u);
    EXPECT_EQ(drawing.pin_names.back().words, "Q x4");
    flop.kind = CellLogic::Kind::LATCH;
    EXPECT_EQ(notches(draw_state_box(flop, pins, 8, 5)), 0);
}

TEST(SymbolDrawing, ATreeIsABufferWithARowForEachOutput)
{
    for (const int outputs : {0, 1, 2, 5})
        for (const int width : {1, 40})
            for (const bool inverted : {false, true})
            {
                const GateSymbol symbol = draw_tree("A", inverted, outputs, 1, width / 2, width);
                EXPECT_GE(symbol.width, width);
                EXPECT_EQ(symbol.end_row, 1 + std::max(1, outputs));
                EXPECT_EQ(symbol.drawing.bubbles.size(), inverted ? 1u : 0u);
                ASSERT_TRUE(symbol.rows.contains("A"));
                EXPECT_GE(symbol.rows.at("A"), 1);
                EXPECT_LT(symbol.rows.at("A"), symbol.end_row);
                // A line reaches the right edge at each output's row.
                for (int i = 0; i < outputs; ++i)
                    EXPECT_TRUE(std::ranges::any_of(symbol.drawing.outlines, [&](const auto &outline)
                                                    { return outline.points.back() == DrawPoint{static_cast<double>(symbol.width), static_cast<double>(kRowPitch * (1 + i))}; }))
                        << outputs << " " << i;
            }
}
