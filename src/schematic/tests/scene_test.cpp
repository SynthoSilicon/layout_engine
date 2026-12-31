#include "../scene.hpp"
#include "layout_checks.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>

using namespace le;
using namespace le::schematic;
using le::schematic::test::check_layout;
using le::schematic::test::Netlist;
using le::schematic::test::TwoLevels;

namespace
{
    Scene checked_scene(const Root &root, const Contents &contents)
    {
        Scene scene = build_scene(root, contents);
        for (const SceneLevel &level : scene.levels)
        {
            EXPECT_EQ(level.symbols.size(), level.graph.nodes.size());
            EXPECT_EQ(level.nets.size(), level.graph.nets.size());
            check_layout(level.graph, level.layout);
        }
        return scene;
    }
    const SceneSymbol *symbol(const SceneLevel &level, const std::string &name)
    {
        const auto it = std::ranges::find(level.symbols, name, &SceneSymbol::name);
        return it == level.symbols.end() ? nullptr : &*it;
    }
    const ScenePin *pin(const SceneSymbol &symbol, const std::string &name)
    {
        const auto it = std::ranges::find(symbol.pins, name, &ScenePin::name);
        return it == symbol.pins.end() ? nullptr : &*it;
    }
    // Its index in the level, or -1.
    int net(const SceneLevel &level, const std::string &name)
    {
        const auto it = std::ranges::find(level.nets, name, &SceneNet::name);
        return it == level.nets.end() ? -1 : static_cast<int>(it - level.nets.begin());
    }
}

TEST(SchematicScene, SymbolsPinsAndNets)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 1u);
    const SceneLevel &level = scene.levels[0];
    ASSERT_EQ(level.symbols.size(), 4u);
    EXPECT_EQ(symbol(level, "in")->kind, SymbolKind::INPUT_PORT);
    EXPECT_EQ(symbol(level, "out")->kind, SymbolKind::OUTPUT_PORT);
    EXPECT_EQ(symbol(level, "block")->kind, SymbolKind::BLOCK);
    EXPECT_EQ(symbol(level, "last")->kind, SymbolKind::CELL);
    EXPECT_EQ(symbol(level, "last")->reference, "INV");
    // Directions from the block's Ports and the cell's Terminals.
    EXPECT_EQ(pin(*symbol(level, "block"), "a")->side, Side::LEFT);
    EXPECT_EQ(pin(*symbol(level, "block"), "z")->side, Side::RIGHT);
    EXPECT_EQ(pin(*symbol(level, "last"), "A")->side, Side::LEFT);
    EXPECT_EQ(pin(*symbol(level, "last"), "Z")->side, Side::RIGHT);
    EXPECT_EQ(level.nets.size(), 3u);
    for (const SceneNet &each : level.nets)
        EXPECT_FALSE(each.leads_on) << each.name;
}

TEST(SchematicScene, AnOpenBlockIsFramedWithItsPinsInLine)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    contents.open(design.root, {design.block, {}});
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    const SceneLevel &top = scene.levels[0];
    const SceneLevel &below = scene.levels[1];
    const SceneSymbol &block = *symbol(top, "block");
    ASSERT_EQ(block.kind, SymbolKind::OPEN_BLOCK);
    ASSERT_EQ(block.level, 1u);
    EXPECT_EQ(below.occurrence, Occurrence{{design.block}});
    EXPECT_EQ(below.symbols.size(), 4u);

    const std::size_t at = static_cast<std::size_t>(&block - top.symbols.data());
    const GridPoint corner = top.layout.nodes[at];
    const GridNode &box = top.graph.nodes[at];
    EXPECT_GE(below.origin.y, corner.y);
    EXPECT_LE(below.origin.y + below.layout.height, corner.y + kRowPitch * box.rows - 1);
    for (const ScenePin &each : block.pins)
    {
        const std::size_t port = static_cast<std::size_t>(symbol(below, each.name) - below.symbols.data());
        EXPECT_EQ(corner.y + kRowPitch * each.row, below.origin.y + below.layout.nodes[port].y);
        // The port's symbol touches the frame.
        if (each.side == Side::LEFT)
            EXPECT_EQ(below.origin.x + below.layout.nodes[port].x, corner.x);
        else
            EXPECT_EQ(below.origin.x + below.layout.nodes[port].x + below.graph.nodes[port].width, corner.x + box.width);
    }
}

TEST(SchematicScene, PartOfABlockHasThePortsItLeadsTo)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add({design.second, {{design.block}}});
    contents.add({design.last, {}});
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    const SceneSymbol &block = *symbol(scene.levels[0], "block");
    EXPECT_EQ(pin(block, "a"), nullptr);
    ASSERT_NE(pin(block, "z"), nullptr);
    EXPECT_EQ(symbol(scene.levels[1], "a"), nullptr);
    EXPECT_TRUE(scene.levels[1].nets[net(scene.levels[1], "m")].leads_on);
    EXPECT_FALSE(scene.levels[1].nets[net(scene.levels[1], "z")].leads_on);
    EXPECT_FALSE(scene.levels[0].nets[net(scene.levels[0], "n")].leads_on);
    EXPECT_TRUE(scene.levels[0].nets[net(scene.levels[0], "out")].leads_on);
}

TEST(SchematicScene, ANetToAPinAnOpenBlockLeavesOutLeadsOn)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add({design.second, {{design.block}}});
    contents.add(design.in);
    const Scene scene = checked_scene(design.root, contents);
    EXPECT_TRUE(scene.levels[0].nets[net(scene.levels[0], "in")].leads_on);
}

TEST(SchematicScene, SuppliesAndConstantsAreShownAtThePins)
{
    Netlist design;
    const DesignId nand = design.cell("NAND4", {"A", "B", "C", "D"});
    const SchematicId top = design.module("TOP").second;
    design.root.create_net(NetData{.schematic = top, .name = "VSS", .use = SignalUse::GROUND});
    design.root.create_net(NetData{.schematic = top, .name = "high", .constant = LogicValue::ONE});
    design.root.create_port(PortData{.schematic = top, .name = "VSS", .direction = SignalDirection::INOUT, .use = SignalUse::GROUND});
    const InstanceId gate = design.place(top, nand, "u", {{"A", "x"}, {"B", "VSS"}, {"C", "high"}, {"VDD", "vdd"}, {"VSS", "VSS"}});
    design.root.create_pin(PinData{.instance = gate, .name = "D", .raw_expression = "1'b0"});
    Contents contents(top);
    contents.add_all(design.root);
    const Scene scene = checked_scene(design.root, contents);
    const SceneLevel &level = scene.levels[0];
    ASSERT_EQ(level.symbols.size(), 1u); // no symbol for the ground port
    const SceneSymbol &u = level.symbols[0];
    EXPECT_EQ(u.pins.size(), 4u);
    EXPECT_EQ(pin(u, "A")->tied_to, "");
    EXPECT_EQ(pin(u, "B")->tied_to, "0");
    EXPECT_EQ(pin(u, "C")->tied_to, "1");
    EXPECT_EQ(pin(u, "D")->tied_to, "0");
    EXPECT_EQ(level.nets.size(), 1u);
}

TEST(SchematicScene, AssignedNetsAreOneWireNamedByThePort)
{
    Netlist design;
    const DesignId inv = design.cell("INV", {"A"});
    const SchematicId top = design.module("TOP").second;
    design.root.create_net(NetData{.schematic = top, .name = "y", .joined_to = design.net(top, "n")});
    design.port(top, "y", SignalDirection::OUTPUT);
    design.place(top, inv, "u", {{"A", "a"}, {"Z", "n"}});
    design.place(top, inv, "v", {{"A", "n"}});
    Contents contents(top);
    contents.add_all(design.root);
    const Scene scene = checked_scene(design.root, contents);
    const int y = net(scene.levels[0], "y");
    ASSERT_GE(y, 0);
    EXPECT_EQ(net(scene.levels[0], "n"), -1);
    EXPECT_EQ(scene.levels[0].graph.nets[y].pins.size(), 3u);
}

TEST(SchematicScene, WhatIsDeletedIsLeftOut)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    contents.open(design.root, {design.block, {}});
    design.root.delete_instance(design.first);
    design.root.delete_instance(design.last);
    design.root.delete_port(design.out);
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_EQ(symbol(scene.levels[0], "last"), nullptr);
    EXPECT_EQ(symbol(scene.levels[0], "out"), nullptr);
    EXPECT_EQ(symbol(scene.levels[1], "first"), nullptr);
    EXPECT_NE(symbol(scene.levels[1], "second"), nullptr);

    design.root.delete_schematic(design.top);
    EXPECT_TRUE(build_scene(design.root, contents).levels.empty());
    EXPECT_TRUE(build_scene(design.root, Contents{}).levels.empty());
}

TEST(SchematicScene, WhatIsDeletedIsBackWhenThatIsUndone)
{
    TwoLevels design;
    const InstanceId bare = design.place(design.top, design.inv, "bare", {});
    Contents contents(design.top);
    contents.add_all(design.root);
    auto retired = design.root.retire(bare);
    ASSERT_TRUE(retired);
    EXPECT_EQ(symbol(checked_scene(design.root, contents).levels[0], "bare"), nullptr);
    ASSERT_TRUE(design.root.restore(bare, *retired));
    EXPECT_NE(symbol(checked_scene(design.root, contents).levels[0], "bare"), nullptr);
}

TEST(SchematicScene, ABlockPlacedTwiceOpensInEachPlaceOnItsOwn)
{
    TwoLevels design;
    const InstanceId other = design.place(design.top, design.pair, "other", {{"a", "out"}, {"z", "q"}});
    Contents contents(design.top);
    contents.add_all(design.root);
    contents.open(design.root, {other, {}});
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_EQ(symbol(scene.levels[0], "block")->kind, SymbolKind::BLOCK);
    EXPECT_EQ(symbol(scene.levels[0], "other")->kind, SymbolKind::OPEN_BLOCK);
}

TEST(SchematicScene, AnOpenBlockWithNothingLeftInsideHasRoomForItsTitle)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.open(design.root, {design.block, {}});
    contents.remove(OccurrenceOf<InstanceId>{design.first, {{design.block}}});
    contents.remove(OccurrenceOf<InstanceId>{design.second, {{design.block}}});
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_TRUE(scene.levels[1].symbols.empty());
    EXPECT_EQ(scene.levels[0].symbols[0].kind, SymbolKind::OPEN_BLOCK);
    EXPECT_GE(scene.levels[0].graph.nodes[0].width, 4);
    EXPECT_GE(scene.levels[0].graph.nodes[0].rows, 2);
}
