#include "../cell_logic.hpp"

#include "liberty_function.hpp"

#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <map>
#include <string>

using namespace le::schematic;

namespace
{
    // A gate as text: `!OR(AND(A1 A2) B)`.
    std::string words(const Gate &gate)
    {
        std::string text = gate.inverted ? "!" : "";
        if (gate.shape == Gate::Shape::PIN)
            return text + gate.pin;
        static const std::map<Gate::Shape, std::string> kNames{{Gate::Shape::BUFFER, "BUF"}, {Gate::Shape::AND, "AND"}, {Gate::Shape::OR, "OR"}, {Gate::Shape::XOR, "XOR"}};
        text += kNames.at(gate.shape) + "(";
        for (const Gate &input : gate.inputs)
            text += (&input == gate.inputs.data() ? "" : " ") + words(input);
        return text + ")";
    }
    std::string gates(const std::string &function)
    {
        const auto gate = gates_of(function);
        return gate ? words(*gate) : "none";
    }

    bool value(const Gate &gate, const std::map<std::string, bool> &pins)
    {
        if (gate.shape == Gate::Shape::PIN)
            return pins.at(gate.pin) != gate.inverted;
        bool result = gate.shape == Gate::Shape::AND;
        for (const Gate &input : gate.inputs)
        {
            const bool each = value(input, pins);
            result = gate.shape == Gate::Shape::AND ? result && each : gate.shape == Gate::Shape::XOR ? result != each : result || each;
        }
        return result != gate.inverted;
    }

    CellLogicLibrary read(const std::string &cells)
    {
        const std::string path = le::test::scratch_path("cell_logic.lib");
        std::ofstream(path) << "library (l) {\n" << cells << "\n}\n";
        CellLogicLibrary library;
        const auto done = read_cell_logic(path, library);
        EXPECT_TRUE(done.has_value()) << done.error();
        return library;
    }
}

TEST(CellLogic, GatesAreThoseTheCellIsNamedAfter)
{
    EXPECT_EQ(gates("A"), "BUF(A)");
    EXPECT_EQ(gates("!A"), "!BUF(A)");
    EXPECT_EQ(gates("!(A1 & A2)"), "!AND(A1 A2)");
    EXPECT_EQ(gates("A | B | C"), "OR(A B C)");
    EXPECT_EQ(gates("!((A1 & A2) | (B1 & B2) | C)"), "!OR(AND(A1 A2) AND(B1 B2) C)");
    EXPECT_EQ(gates("!((A1 | A2) & B)"), "!AND(OR(A1 A2) B)");
    EXPECT_EQ(gates("A ^ B"), "XOR(A B)");
    EXPECT_EQ(gates("!(A ^ B ^ C)"), "!XOR(A B C)");
}

// Libraries write the same function in many ways.
TEST(CellLogic, GatesDoNotDependOnHowAFunctionIsWritten)
{
    EXPECT_EQ(gates("!A1 | !A2"), "!AND(A1 A2)");
    EXPECT_EQ(gates("!A * !B"), "!OR(A B)");
    EXPECT_EQ(gates("(!A1&!B1) | (!A2&!B1)"), "!OR(AND(A1 A2) B1)");
    EXPECT_EQ(gates("(B1&A2) | (A1&B1)"), "AND(OR(A1 A2) B1)");
    EXPECT_EQ(gates("(A&!B) | (!A&B)"), "XOR(A B)");
    EXPECT_EQ(gates("(!A1 * !B * !D) + (!A2 * !B * !D) + (!C * !D)"), "!OR(AND(OR(AND(A1 A2) B) C) D)");
    // An input that makes no difference is none of them.
    EXPECT_EQ(gates("(A & B) | (A & !B)"), "BUF(A)");
}

TEST(CellLogic, TheFewestBubblesAreDrawnWhateverThePinsAreCalled)
{
    EXPECT_EQ(gates("!(!A_N & B)"), "OR(A_N !B)");
    EXPECT_EQ(gates("!(!A & B)"), "OR(A !B)");
    EXPECT_EQ(gates("!A & B_N"), "AND(!A B_N)");
    EXPECT_EQ(gates("!A & B"), "AND(!A B)");
    EXPECT_EQ(gates("!A_N & B"), "AND(!A_N B)");
    EXPECT_EQ(gates("(!A1_N & !A2_N) | (B1 & B2)"), "OR(!OR(A1_N A2_N) AND(B1 B2))");
    EXPECT_EQ(gates("(!A1 & !A2) | (B1 & B2)"), "OR(!OR(A1 A2) AND(B1 B2))");
    // As many either way: an AND.
    EXPECT_EQ(gates("!(!A_N & B & C)"), "!AND(!A_N B C)");
    EXPECT_EQ(gates("!(!A & B & C)"), "!AND(!A B C)");
}

TEST(CellLogic, NoGatesForWhatNeedsAPinTwiceOrNone)
{
    EXPECT_EQ(gates("(A & B) | (A & C) | (B & C)"), "none");
    EXPECT_EQ(gates("1"), "none");
    EXPECT_EQ(gates("A & !A"), "none");
    EXPECT_EQ(gates("A & ("), "none");
    std::string wide = "a0";
    for (int i = 1; i < 30; ++i)
        wide += "&a" + std::to_string(i);
    EXPECT_EQ(gates(wide), "none");
}

// Whatever the shapes, they do what the function does.
TEST(CellLogic, GatesHaveTheFunctionsValues)
{
    for (const std::string function : {"!((A&B)|(!C&D))", "(A^B)&!C", "!(A^(B|C))", "(!A|B)&(C|!D)&E", "!(A_N&!B)|(C^D^!E)", "(A1&B1)|(A1&B2)|(A2&B1)|(A2&B2)|(A3&B1)|(A3&B2)"})
    {
        const auto gate = gates_of(function);
        ASSERT_TRUE(gate.has_value()) << function;
        const auto parsed = le::liberty::Function::parse(function);
        ASSERT_TRUE(parsed.has_value());
        for (std::uint64_t row = 0; row < std::uint64_t(1) << parsed->variables().size(); ++row)
        {
            std::map<std::string, bool> pins;
            for (std::size_t i = 0; i < parsed->variables().size(); ++i)
                pins[parsed->variables()[i]] = (row >> i & 1) != 0;
            EXPECT_EQ(value(*gate, pins), parsed->evaluate(row)) << function << " row " << row;
        }
    }
}

TEST(CellLogic, ReadsEachKindOfCell)
{
    const CellLogicLibrary cells = read(R"lib(
        cell (NAND2) { pin (A) { direction : input; } pin (B) { direction : input; } pin (Y) { direction : output; function : "!(A&B)";
            timing () { related_pin : "A"; } } }
        cell (MUX2) { pin (Z) { direction : output; function : "(!S & D0) | (S & D1)"; } }
        cell (MUXI2) { pin (Z) { direction : output; function : "!((D0 & !S) | (D1 & S))"; } }
        cell (DFFR) { ff (IQ, IQN) { next_state : "D"; clocked_on : "CK"; clear : "!RN"; preset : "S"; } pin (Q) { direction : output; function : "IQ"; } }
        cell (DFFN) { ff (IQ, IQN) { next_state : "D"; clocked_on : "!CKN"; } }
        cell (LATCH) { latch (IQ, IQN) { data_in : "D"; enable : "!GN"; } }
        cell (CG) { clock_gating_integrated_cell : "latch_posedge"; statetable ("CK E", "IQ") { } pin (CK) { direction : input; clock_gate_clock_pin : true; }
            pin (GCK) { direction : output; } }
        cell (TBUF) { pin (Z) { direction : output; function : "A"; three_state : "EN"; } }
        cell (TBUFP) { pin (Z) { direction : output; function : "!A"; three_state : "!OE"; } }
        cell (TNAND) { pin (Z) { direction : output; function : "!(A&B)"; three_state : "EN"; } }
        cell (HA) { pin (CO) { direction : output; function : "A&B"; } pin (S) { direction : output; function : "A^B"; } }
        cell (TIE) { pin (Z) { direction : output; function : "1"; } }
        cell (FILL) { }
        cell (MACRO) { pin (Q) { direction : output; } })lib");
    using Kind = CellLogic::Kind;
    ASSERT_TRUE(cells.contains("NAND2"));
    EXPECT_EQ(cells.at("NAND2").kind, Kind::GATES);
    EXPECT_EQ(cells.at("NAND2").output, "Y");
    EXPECT_EQ(words(cells.at("NAND2").gates), "!AND(A B)");

    for (const char *name : {"MUX2", "MUXI2"})
    {
        ASSERT_TRUE(cells.contains(name));
        const CellLogic &mux = cells.at(name);
        EXPECT_EQ(mux.kind, Kind::MUX);
        EXPECT_EQ(mux.data[0], "D0");
        EXPECT_EQ(mux.data[1], "D1");
        EXPECT_EQ(mux.select, "S");
        EXPECT_EQ(mux.inverted, std::string(name) == "MUXI2");
    }

    EXPECT_EQ(cells.at("DFFR").kind, Kind::FLOP);
    EXPECT_EQ(cells.at("DFFR").clock, "CK");
    EXPECT_EQ(cells.at("DFFR").active_low, std::set<std::string>{"RN"});
    EXPECT_EQ(cells.at("DFFR").resets, std::set<std::string>{"RN"});
    EXPECT_EQ(cells.at("DFFR").sets, std::set<std::string>{"S"});
    EXPECT_FALSE(cells.at("DFFR").passes_clock());
    EXPECT_EQ(cells.at("DFFN").active_low, std::set<std::string>{"CKN"});
    EXPECT_EQ(cells.at("LATCH").kind, Kind::LATCH);
    EXPECT_EQ(cells.at("LATCH").clock, "GN");
    EXPECT_EQ(cells.at("LATCH").active_low, std::set<std::string>{"GN"});
    EXPECT_EQ(cells.at("CG").kind, Kind::CLOCK_GATE);
    EXPECT_EQ(cells.at("CG").clock, "CK");
    EXPECT_TRUE(cells.at("CG").passes_clock());

    EXPECT_EQ(cells.at("TBUF").enable, "EN");
    EXPECT_EQ(cells.at("TBUF").active_low, std::set<std::string>{"EN"});
    EXPECT_EQ(cells.at("TBUFP").enable, "OE");
    EXPECT_TRUE(cells.at("TBUFP").active_low.empty());
    EXPECT_TRUE(cells.at("TBUFP").gates.inverted);

    // Plain boxes.
    for (const char *name : {"TNAND", "HA", "TIE", "FILL", "MACRO"})
        EXPECT_FALSE(cells.contains(name)) << name;
}

TEST(CellLogic, ALaterFileReplacesACellAndAnUnreadableOneIsAnError)
{
    CellLogicLibrary library = read(R"lib(cell (X) { pin (Z) { direction : output; function : "A"; } })lib");
    const std::string path = le::test::scratch_path("later.lib");
    std::ofstream(path) << R"lib(library (l) { cell (X) { pin (Z) { direction : output; function : "!A"; } } })lib";
    ASSERT_TRUE(read_cell_logic(path, library).has_value());
    EXPECT_TRUE(library.at("X").gates.inverted);
    std::ofstream(path) << R"lib(library (l) { cell (X) { } })lib";
    ASSERT_TRUE(read_cell_logic(path, library).has_value());
    EXPECT_FALSE(library.contains("X"));
    EXPECT_FALSE(read_cell_logic(path + ".nowhere", library).has_value());
}
