// The Liberty lexer and streaming parser.

#include "../liberty_parser.hpp"
#include "../sha256.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <zlib.h>

using namespace le::liberty;

namespace
{
    // Records every call as one line: "G name(args) @line", "S name=value @line",
    // "C name(values) @line", "E @line".
    class Trace : public Visitor
    {
    public:
        std::vector<std::string> lines;
        std::vector<std::string> defines;

        static std::string join(std::span<const Value> values)
        {
            std::string text;
            for (const Value &v : values)
                text += (text.empty() ? "" : "|") + std::string(v.quoted ? "\"" : "") + std::string(v.text) + (v.quoted ? "\"" : "");
            return text;
        }
        void begin_group(std::string_view name, std::span<const Value> args, const Location &loc) override
        {
            lines.push_back("G " + std::string(name) + "(" + join(args) + ") @" + std::to_string(loc.line));
        }
        void end_group(const Location &loc) override { lines.push_back("E @" + std::to_string(loc.line)); }
        void simple(std::string_view name, const Value &value, const Location &loc) override
        {
            lines.push_back("S " + std::string(name) + "=" + join(std::span(&value, 1)) + " @" + std::to_string(loc.line));
        }
        void complex(std::string_view name, std::span<const Value> values, const Location &loc) override
        {
            lines.push_back("C " + std::string(name) + "(" + join(values) + ") @" + std::to_string(loc.line));
        }
        void define(std::string_view a, std::string_view g, std::string_view t, const Location &) override
        {
            defines.push_back("define " + std::string(a) + " " + std::string(g) + " " + std::string(t));
        }
        void define_group(std::string_view g, std::string_view p, const Location &) override
        {
            defines.push_back("define_group " + std::string(g) + " " + std::string(p));
        }
    };

    ParseResult parse(std::string_view text, Trace &trace, ParseOptions options = {})
    {
        return parse_text(text, "t.lib", trace, options);
    }

    std::filesystem::path scratch(const std::string &name)
    {
        return le::test::scratch_path(name);
    }

    void write(const std::filesystem::path &path, std::string_view text)
    {
        std::ofstream(path, std::ios::binary) << text;
    }

    std::vector<std::string> ids(const ParseResult &result)
    {
        std::vector<std::string> out;
        for (const auto &e : result.errors)
            out.push_back(e.id);
        return out;
    }
}

TEST(LibertyParser, GroupsSimpleAndComplexAttributes)
{
    Trace t;
    const auto r = parse("library (lib1) {\n"
                         "  time_unit : \"1ns\" ;\n"
                         "  capacitive_load_unit (1, pf);\n"
                         "  cell (INV) {\n"
                         "    area : 1.5\n"
                         "    pin (A) { direction : input; }\n"
                         "  }\n"
                         "}\n",
                         t);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(t.lines, (std::vector<std::string>{"G library(lib1) @1", "S time_unit=\"1ns\" @2", "C capacitive_load_unit(1|pf) @3",
                                                 "G cell(INV) @4", "S area=1.5 @5", "G pin(A) @6", "S direction=input @6", "E @6", "E @7",
                                                 "E @8"}));
}

TEST(LibertyParser, EmptyArgumentsAndOptionalSemicolons)
{
    Trace t;
    const auto r = parse("timing () {\n related_pin : \"A\"\n timing_sense : negative_unate\n}\nvoltage_map(VDD, 0.9)\n", t);
    EXPECT_TRUE(r.ok());
    EXPECT_EQ(t.lines, (std::vector<std::string>{"G timing() @1", "S related_pin=\"A\" @2", "S timing_sense=negative_unate @3", "E @4",
                                                 "C voltage_map(VDD|0.9) @5"}));
}

TEST(LibertyParser, CommentsAndContinuationsKeepLineNumbers)
{
    Trace t;
    const auto r = parse("/* a\n multi-line\n comment */ a : 1; // trailing\n"
                         "values ( \\\n  \"1, 2\", \\\n  \"3, 4\" \\\n);\n"
                         "b : \"long \\\nstring\";\n"
                         "c : 2;\n",
                         t);
    EXPECT_TRUE(r.ok()) << r.errors[0].text;
    EXPECT_EQ(t.lines, (std::vector<std::string>{"S a=1 @3", "C values(\"1, 2\"|\"3, 4\") @4", "S b=\"long string\" @8", "S c=2 @10"}));
}

TEST(LibertyParser, GenerousNames)
{
    Trace t;
    const auto r = parse("pin (A[3:0]) { function : \"!A'\"; }\n"
                         "bus (D[7:0]) { bus_type : bus8; }\n"
                         "cell (\\pad*x) { }\n"
                         "function : A & B | !C;\n",
                         t);
    EXPECT_TRUE(r.ok()) << r.errors[0].text;
    EXPECT_EQ(t.lines[0], "G pin(A[3:0]) @1");
    EXPECT_EQ(t.lines[1], "S function=\"!A'\" @1");
    EXPECT_EQ(t.lines[3], "G bus(D[7:0]) @2");
    EXPECT_EQ(t.lines[6], "G cell(\\pad*x) @3");
    EXPECT_EQ(t.lines[8], "S function=A & B | !C @4");
}

TEST(LibertyParser, DefineAndDefineGroup)
{
    Trace t;
    const auto r = parse("define (my_attr, cell, float);\n"
                         "define_group (my_group, cell);\n"
                         "define (bad, cell);\n",
                         t);
    EXPECT_EQ(t.defines, (std::vector<std::string>{"define my_attr cell float", "define_group my_group cell"}));
    ASSERT_EQ(r.errors.size(), 1u);
    EXPECT_EQ(r.errors[0].id, "LIB-006");
    EXPECT_EQ(r.errors[0].text.substr(0, 8), "t.lib:3:");
    EXPECT_EQ(t.lines.size(), 2u);  // a bad define isn't passed on as an attribute either
}

TEST(LibertyParser, IncludeFileIsRelativeToTheIncludingFile)
{
    const auto dir = scratch("inc");
    std::filesystem::create_directories(dir / "sub");
    write(dir / "top.lib", "library (x) {\n  include_file (sub/cells.lib);\n  after : 1;\n}\n");
    write(dir / "sub" / "cells.lib", "cell (A) {\n  area : 2;\n}\ninclude_file (more.lib);\n");
    write(dir / "sub" / "more.lib", "cell (B) { }\n");
    Trace t;
    const auto r = parse_file((dir / "top.lib").string(), t);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->ok()) << r->errors[0].text;
    EXPECT_EQ(t.lines, (std::vector<std::string>{"G library(x) @1", "G cell(A) @1", "S area=2 @2", "E @3", "G cell(B) @1", "E @1",
                                                 "S after=1 @3", "E @4"}));
    EXPECT_EQ(r->files.size(), 3u);
    // The hash is of all three, one after the other.
    const auto text = [](const std::filesystem::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    EXPECT_EQ(r->sha256, le::sha256(text(dir / "top.lib") + text(dir / "sub" / "cells.lib") + text(dir / "sub" / "more.lib")));
    write(dir / "sub" / "more.lib", "cell (C) { }\n");
    Trace changed;
    EXPECT_NE(parse_file((dir / "top.lib").string(), changed)->sha256, r->sha256);
    std::filesystem::remove_all(dir);
}

TEST(LibertyParser, IncludeErrors)
{
    const auto dir = scratch("incerr");
    std::filesystem::create_directories(dir);
    write(dir / "loop.lib", "include_file (loop.lib);\n");
    Trace t;
    const auto missing = parse("a : 1;\ninclude_file (does_not_exist.lib);\n", t);
    ASSERT_EQ(missing.errors.size(), 1u);
    EXPECT_EQ(missing.errors[0].id, "LIB-005");
    EXPECT_EQ(missing.errors[0].text.substr(0, 8), "t.lib:2:");

    const auto loop = parse_file((dir / "loop.lib").string(), t, {.max_errors = 100, .max_include_depth = 4});
    ASSERT_TRUE(loop.has_value());
    ASSERT_EQ(loop->errors.size(), 1u);
    EXPECT_NE(loop->errors[0].text.find("nested more than 4"), std::string::npos);
    std::filesystem::remove_all(dir);
}

TEST(LibertyParser, ErrorsCarryLinesAndParsingRecovers)
{
    Trace t;
    const auto r = parse("library (x) {\n"
                         "  a : ;\n"          // 2: missing value
                         "  b ( 1, 2 \n"      // 3: no ')' ... recovers at ';'
                         "  ;\n"
                         "  c : 3;\n"         // 5: fine
                         "  ) d : 4;\n"       // 6: stray ')'
                         "  e : 5;\n"         // 7: fine
                         "}\n",
                         t);
    ASSERT_EQ(r.errors.size(), 3u);
    EXPECT_EQ(r.errors[0].text, "t.lib:2: missing value for 'a'");
    EXPECT_EQ(r.errors[1].text.substr(0, 8), "t.lib:4:");
    EXPECT_EQ(r.errors[2].text.substr(0, 8), "t.lib:6:");
    for (const auto &e : r.errors)
        EXPECT_EQ(e.id, "LIB-001");
    EXPECT_EQ(t.lines, (std::vector<std::string>{"G library(x) @1", "S c=3 @5", "S e=5 @7", "E @8"}));
}

TEST(LibertyParser, UnbalancedBraces)
{
    Trace t;
    const auto open = parse("library (x) {\n cell (a) {\n", t);
    ASSERT_EQ(open.errors.size(), 1u);
    EXPECT_NE(open.errors[0].text.find("2 group(s) still open"), std::string::npos);
    EXPECT_EQ(std::count(t.lines.begin(), t.lines.end(), std::string("E @3")), 2);  // every group still ends

    Trace t2;
    const auto stray = parse("a : 1;\n}\nb : 2;\n", t2);
    ASSERT_EQ(stray.errors.size(), 1u);
    EXPECT_EQ(stray.errors[0].text, "t.lib:2: '}' with no open group");
    EXPECT_EQ(t2.lines.size(), 2u);
}

TEST(LibertyParser, UnterminatedStringAndComment)
{
    Trace t;
    EXPECT_EQ(ids(parse("a : \"open\n", t)), (std::vector<std::string>{"LIB-002"}));
    Trace t2;
    const auto r = parse("a : 1;\n/* never closed\n", t2);
    EXPECT_EQ(ids(r), (std::vector<std::string>{"LIB-002"}));
    EXPECT_EQ(r.errors[0].text, "t.lib:2: unterminated comment");
}

TEST(LibertyParser, StopsAfterTheErrorLimit)
{
    std::string text;
    for (int i = 0; i < 50; ++i)
        text += "x : ;\n";
    Trace t;
    const auto r = parse(text, t, {.max_errors = 10});
    ASSERT_EQ(r.errors.size(), 11u);
    EXPECT_EQ(r.errors.back().id, "LIB-004");
}

TEST(LibertyParser, NumberLists)
{
    std::vector<float> f;
    EXPECT_TRUE(parse_numbers("0.1, 0.2 ,0.3  -4e-3", f));
    ASSERT_EQ(f.size(), 4u);
    EXPECT_FLOAT_EQ(f[3], -4e-3f);
    std::vector<double> d;
    EXPECT_TRUE(parse_numbers("", d));
    EXPECT_TRUE(d.empty());
    EXPECT_TRUE(parse_numbers("+1,2", d));
    EXPECT_EQ(d, (std::vector<double>{1, 2}));
    EXPECT_FALSE(parse_numbers("1, x, 3", d));
    EXPECT_EQ(d.size(), 1u);
    EXPECT_FALSE(parse_numbers("1x", d));
    EXPECT_FALSE(parse_numbers("1, nan", d));
    EXPECT_FALSE(parse_numbers("-inf", d));
}

TEST(LibertyParser, ValueNumbers)
{
    EXPECT_EQ((Value{"1.5"}.number()), 1.5);
    EXPECT_EQ((Value{" -2e-3 "}.number()), -2e-3);
    EXPECT_FALSE((Value{"1ns"}.number()).has_value());
    EXPECT_FALSE((Value{""}.number()).has_value());
    EXPECT_FALSE((Value{"nan"}.number()).has_value());
    EXPECT_FALSE((Value{"infinity"}.number()).has_value());
}

TEST(LibertyParser, MissingFile)
{
    Trace t;
    const auto r = parse_file("/nonexistent/cells.lib", t);
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().id, "LIB-003");
}

TEST(LibertyParser, Gzip)
{
    const auto path = scratch("small.lib.gz");
    const std::string text = "library (z) {\n  a : 1;\n}\n";
    gzFile f = gzopen(path.string().c_str(), "wb");
    ASSERT_NE(f, nullptr);
    gzwrite(f, text.data(), static_cast<unsigned>(text.size()));
    gzclose(f);
    Trace t;
    const auto r = parse_file(path.string(), t);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->ok());
    EXPECT_EQ(t.lines, (std::vector<std::string>{"G library(z) @1", "S a=1 @2", "E @3"}));
    EXPECT_EQ(r->sha256, le::sha256(text)); // of what it holds, not of the .gz
    std::filesystem::remove(path);
}
