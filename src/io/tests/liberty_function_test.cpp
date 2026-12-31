// Liberty Boolean expressions.

#include "../liberty_function.hpp"

#include <gtest/gtest.h>

#include <format>
#include <functional>
#include <map>
#include <string>
#include <string_view>

using le::liberty::Function;
using le::liberty::TruthTable;
using le::liberty::Unateness;

namespace
{
    using Values = std::map<std::string, bool>;
    using Reference = std::function<bool(const Values &)>;

    // Checks `f` against `reference` on every assignment of its variables.
    void expect_function(const Function &f, const Reference &reference, const std::string &text)
    {
        const auto &vars = f.variables();
        ASSERT_LE(vars.size(), 16u) << text;
        for (std::uint64_t row = 0; row < (std::uint64_t(1) << vars.size()); ++row)
        {
            Values values;
            for (std::size_t i = 0; i < vars.size(); ++i)
                values[vars[i]] = (row >> i) & 1;
            EXPECT_EQ(f.evaluate(row), reference(values)) << text << " at row " << row;
        }
    }

    Function parse(std::string_view text)
    {
        auto f = Function::parse(text);
        EXPECT_TRUE(f.has_value()) << text << ": " << (f ? "" : f.error().text);
        return f ? *f : *Function::parse("0");
    }
}

TEST(LibertyFunction, ParsesEveryOperator)
{
    struct Case
    {
        const char *text;
        const char *canonical;
        Reference reference;
    };
    auto v = [](const char *name) { return [name](const Values &x) { return x.at(name); }; };
    const Case cases[] = {
        {"A", "A", v("A")},
        {"!A", "!A", [](const Values &x) { return !x.at("A"); }},
        {"A'", "!A", [](const Values &x) { return !x.at("A"); }},
        {"A''", "A", v("A")},
        {"!!A", "A", v("A")},
        {"!A'", "A", v("A")},
        {"A & B", "A & B", [](const Values &x) { return x.at("A") && x.at("B"); }},
        {"A*B", "A & B", [](const Values &x) { return x.at("A") && x.at("B"); }},
        {"A B", "A & B", [](const Values &x) { return x.at("A") && x.at("B"); }},
        {"A' B'", "!A & !B", [](const Values &x) { return !x.at("A") && !x.at("B"); }},
        {"A | B", "A | B", [](const Values &x) { return x.at("A") || x.at("B"); }},
        {"A+B", "A | B", [](const Values &x) { return x.at("A") || x.at("B"); }},
        {"A ^ B", "A ^ B", [](const Values &x) { return x.at("A") != x.at("B"); }},
        // Inversion first, then XOR, then AND, then OR.
        {"A | B & C", "A | B & C", [](const Values &x) { return x.at("A") || (x.at("B") && x.at("C")); }},
        {"A & B | C", "A & B | C", [](const Values &x) { return (x.at("A") && x.at("B")) || x.at("C"); }},
        {"A ^ B & C", "A ^ B & C", [](const Values &x) { return (x.at("A") != x.at("B")) && x.at("C"); }},
        {"A & B ^ C", "A & B ^ C", [](const Values &x) { return x.at("A") && (x.at("B") != x.at("C")); }},
        {"A + B ^ C", "A | B ^ C", [](const Values &x) { return x.at("A") || (x.at("B") != x.at("C")); }},
        {"A B + C D", "A & B | C & D", [](const Values &x) { return (x.at("A") && x.at("B")) || (x.at("C") && x.at("D")); }},
        {"!A ^ B", "!A ^ B", [](const Values &x) { return !x.at("A") != x.at("B"); }},
        {"(A | B) & C", "(A | B) & C", [](const Values &x) { return (x.at("A") || x.at("B")) && x.at("C"); }},
        {"(A + B)'", "!(A | B)", [](const Values &x) { return !(x.at("A") || x.at("B")); }},
        {"!(A & B)", "!(A & B)", [](const Values &x) { return !(x.at("A") && x.at("B")); }},
        {"(A ^ B)(C + D)", "A ^ B & (C | D)", [](const Values &x) { return (x.at("A") != x.at("B")) && (x.at("C") || x.at("D")); }},
        {"A !B", "A & !B", [](const Values &x) { return x.at("A") && !x.at("B"); }},
        {"1", "1", [](const Values &) { return true; }},
        {"0", "0", [](const Values &) { return false; }},
        {"A & 1", "A & 1", v("A")},
        {"D[3] & EN", "D[3] & EN", [](const Values &x) { return x.at("D[3]") && x.at("EN"); }},
        {"\"1A\" + B", "\"1A\" | B", [](const Values &x) { return x.at("1A") || x.at("B"); }},
        {"\\\"1A\\\" + B", "\"1A\" | B", [](const Values &x) { return x.at("1A") || x.at("B"); }},
        {"  ( ( A ) )  ", "A", v("A")},
    };
    for (const Case &c : cases)
    {
        const Function f = parse(c.text);
        EXPECT_EQ(f.to_string(), c.canonical) << c.text;
        expect_function(f, c.reference, c.text);
        // The canonical form reads back as the same function.
        expect_function(parse(f.to_string()), c.reference, c.canonical);
    }
}

TEST(LibertyFunction, VariablesInOrderOfAppearance)
{
    const Function f = parse("(I0 & !S) | (I1 & S)");
    EXPECT_EQ(f.variables(), (std::vector<std::string>{"I0", "S", "I1"}));
    EXPECT_EQ(f.variable("I1"), 2);
    EXPECT_EQ(f.variable("X"), -1);
}

TEST(LibertyFunction, EqualSubexpressionsShareANode)
{
    const Function f = parse("(A & B) | !(B & A) | (A & B)");
    int ands = 0;
    for (const Function::Node &n : f.nodes())
        ands += n.op == Function::Op::and_;
    EXPECT_EQ(ands, 1);
}

TEST(LibertyFunction, SyntaxErrors)
{
    for (const char *text : {"", "   ", "A &", "(A", "A )", "1A", "A # B", "\"A", "!", "A + + B", "\"\""})
    {
        auto f = Function::parse(text);
        ASSERT_FALSE(f.has_value()) << text;
        EXPECT_EQ(f.error().id, "LIB-014");
        EXPECT_NE(f.error().text.find(text), std::string::npos) << f.error().text;
    }
}

// A damaged file can have any number of either; a chain of operators is no nesting.
TEST(LibertyFunction, DeepExpressionsAreRefused)
{
    const auto repeated = [](std::string_view text, std::size_t n)
    {
        std::string out;
        for (std::size_t i = 0; i < n; ++i)
            out += text;
        return out;
    };
    const auto deep = Function::parse(repeated("(", 1000) + "A" + repeated(")", 1000));
    ASSERT_TRUE(deep) << deep.error().text;
    EXPECT_EQ(deep->to_string(), "A");
    EXPECT_TRUE(Function::parse(repeated("!(", 500) + "A & B" + repeated(")", 500)));
    for (const std::string_view open : {"(", "!", "!(", "(A & "})
    {
        const auto refused = Function::parse(repeated(open, 200000));
        ASSERT_FALSE(refused) << open;
        EXPECT_EQ(refused.error().id, "LIB-014");
        EXPECT_TRUE(refused.error().text.ends_with("is nested more than 1000 deep")) << refused.error().text.substr(0, 300);
        EXPECT_LT(refused.error().text.size(), 300u);
    }
    // Nested to the last level and printed.
    std::string nested = "A";
    for (int i = 0; i < 999; ++i)
        nested = (i % 2 ? "A | (" : "B & (") + nested + ")";
    const auto function = Function::parse(nested);
    ASSERT_TRUE(function) << function.error().text;
    const auto again = Function::parse(function->to_string());
    ASSERT_TRUE(again) << again.error().text;
    EXPECT_EQ(again->to_string(), function->to_string());

    std::string terms = "A0";
    for (int i = 1; i < 100000; ++i)
        terms += std::format(" {} A{}", i % 1000 ? '&' : '|', i % 7);
    const auto chain = Function::parse(terms);
    ASSERT_TRUE(chain) << chain.error().text;
    EXPECT_EQ(chain->to_string(), terms);
}

TEST(LibertyFunction, Unateness)
{
    EXPECT_EQ(parse("!A").unateness("A"), Unateness::negative);
    EXPECT_EQ(parse("A & B").unateness("B"), Unateness::positive);
    EXPECT_EQ(parse("!(A | B)").unateness("A"), Unateness::negative);
    EXPECT_EQ(parse("A ^ B").unateness("A"), Unateness::non_unate);
    const Function mux = parse("(I0 & !S) | (I1 & S)");
    EXPECT_EQ(mux.unateness("I0"), Unateness::positive);
    EXPECT_EQ(mux.unateness("S"), Unateness::non_unate);
    // A cancels out: A & !A is 0.
    EXPECT_EQ(parse("A & !A | B").unateness("A"), Unateness::independent);
    EXPECT_EQ(parse("A").unateness("Z"), Unateness::independent);
}

TEST(LibertyFunction, UnknownValues)
{
    const Function f = parse("A & B | C");
    auto value = [&](std::map<std::string, bool> known)
    {
        return f.evaluate([&](const std::string &name) -> std::optional<bool>
                          {
                              auto it = known.find(name);
                              return it == known.end() ? std::nullopt : std::optional<bool>(it->second);
                          });
    };
    EXPECT_EQ(value({{"C", true}}), true);
    EXPECT_EQ(value({{"A", false}, {"C", false}}), false);
    EXPECT_EQ(value({{"A", true}, {"C", false}}), std::nullopt);
    EXPECT_EQ(value({}), std::nullopt);
    EXPECT_EQ(parse("A ^ B").evaluate([](const std::string &) { return std::optional<bool>(); }), std::nullopt);
    EXPECT_EQ(parse("1 | A").evaluate([](const std::string &) { return std::optional<bool>(); }), true);
}

TEST(LibertyFunction, Rename)
{
    const Function f = parse("IQ & !D").rename([](const std::string &name) { return name + "[2]"; });
    EXPECT_EQ(f.to_string(), "IQ[2] & !D[2]");
    // Two names becoming one share a variable.
    const Function g = parse("A ^ B").rename([](const std::string &) { return std::string("X"); });
    EXPECT_EQ(g.variables().size(), 1u);
    EXPECT_FALSE(g.evaluate(0));
    EXPECT_FALSE(g.evaluate(1));
}

TEST(LibertyFunction, TruthTable)
{
    auto t = TruthTable::of(parse("A & !B"));
    ASSERT_TRUE(t);
    EXPECT_EQ(t->rows(), 4u);
    EXPECT_EQ(t->words[0], 0b0010u); // A=1, B=0 is row 1
    std::string wide = "A0";
    for (int i = 1; i <= 20; ++i)
        wide += " & A" + std::to_string(i);
    const Function f = parse(wide);
    EXPECT_FALSE(TruthTable::of(f));
    // Past the enumeration limit a used variable is reported non-unate.
    EXPECT_EQ(f.unateness("A3"), Unateness::non_unate);
}
