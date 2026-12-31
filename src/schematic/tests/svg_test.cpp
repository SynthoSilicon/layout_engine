#include "../routes.hpp"
#include "../svg.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <string>

using namespace le;
using namespace le::schematic;
using le::schematic::test::Netlist;
using le::schematic::test::TwoLevels;

TEST(SchematicSvg, ShowsSymbolsNamesAndPinsThatAreNot)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    std::string picture = svg(design.root, build_scene(design.root, contents));
    for (const char *text : {">block<", ">PAIR<", ">INV<", ">in<", ">out<"})
        EXPECT_NE(picture.find(text), std::string::npos) << text;
    EXPECT_EQ(picture.find("#d0021b"), std::string::npos); // no path
    EXPECT_EQ(picture.find(">+1<"), std::string::npos);

    contents.remove(OccurrenceOf<InstanceId>{design.last, {}});
    picture = svg(design.root, build_scene(design.root, contents));
    EXPECT_NE(picture.find(">+1<"), std::string::npos);
}

TEST(SchematicSvg, NamesAreEscapedAndNothingIsAnEmptyPicture)
{
    Netlist design;
    const SchematicId top = design.module("TOP").second;
    design.place(top, design.cell("INV", {"A"}), "a<b&c", {});
    Contents contents(top);
    contents.add_all(design.root);
    EXPECT_NE(svg(design.root, build_scene(design.root, contents)).find("a&lt;b&amp;c"), std::string::npos);
    const std::string empty = svg(design.root, Scene{});
    EXPECT_TRUE(empty.starts_with("<svg") && empty.ends_with("</svg>\n"));
}
