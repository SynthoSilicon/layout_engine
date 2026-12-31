#include "../scene.hpp"
#include "layout_checks.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <set>
#include <string>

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

TEST(SchematicScene, APathRunsStraightThroughItsCells)
{
    // Eight gates, each driving the last input of the next.
    Netlist design;
    const DesignId nand = design.cell("NAND4", {"A", "B", "C", "D"});
    const SchematicId top = design.module("TOP").second;
    const auto net_name = [](const char *kind, int i) { return kind + std::to_string(i); };
    Contents contents(top);
    contents.add(design.port(top, "n0", SignalDirection::INPUT));
    InstanceId last;
    for (int i = 0; i < 8; ++i)
    {
        const std::string a = net_name("a", i), b = net_name("b", i), c = net_name("c", i), from = net_name("n", i), to = net_name("n", i + 1);
        last = design.place(top, nand, net_name("u", i), {{"A", a.c_str()}, {"B", b.c_str()}, {"C", c.c_str()}, {"D", from.c_str()}, {"Z", to.c_str()}});
        contents.add({last, {}});
    }
    contents.add(design.port(top, "n8", SignalDirection::OUTPUT));
    Scene scene = checked_scene(design.root, contents);
    for (int i = 0; i <= 8; ++i)
        EXPECT_EQ(scene.levels[0].layout.nets[net(scene.levels[0], net_name("n", i))].lines.size(), 1u) << i;
    // The others keep their order.
    const SceneSymbol &gate = *symbol(scene.levels[0], "u7");
    EXPECT_LT(pin(gate, "A")->row, pin(gate, "B")->row);
    EXPECT_LT(pin(gate, "B")->row, pin(gate, "C")->row);
    std::set<int> rows;
    for (const ScenePin &each : gate.pins)
        if (each.side == Side::LEFT)
            rows.insert(each.row);
    EXPECT_EQ(rows.size(), 4u);

    // With a second input wired, all are in the cell's own order.
    contents.add(design.port(top, "b7", SignalDirection::INPUT));
    scene = checked_scene(design.root, contents);
    const SceneSymbol &both = *symbol(scene.levels[0], "u7");
    EXPECT_LT(pin(both, "C")->row, pin(both, "D")->row);
}

namespace
{
    // clock -> buf -> r0, r1 and r2, whose data comes from d, from r0 and from
    // nowhere shown.
    struct Clocked : Netlist
    {
        DesignId buf = cell("BUF", {"A"});
        DesignId reg = cell("DFF", {"D", "CK", "T"});
        SchematicId top = module("TOP").second;
        PortId clock = port(top, "clock", SignalDirection::INPUT);
        PortId d = port(top, "d", SignalDirection::INPUT);
        NetId low = root.create_net(NetData{.schematic = top, .name = "low", .constant = LogicValue::ZERO});
        InstanceId buffer = place(top, buf, "buffer", {{"A", "clock"}, {"Z", "ck"}});
        InstanceId r0 = place(top, reg, "r0", {{"D", "d"}, {"CK", "ck"}, {"T", "low"}, {"Z", "q0"}});
        InstanceId r1 = place(top, reg, "r1", {{"D", "q0"}, {"CK", "ck"}, {"T", "low"}, {"Z", "q1"}});
        InstanceId r2 = place(top, reg, "r2", {{"D", "x"}, {"CK", "ck"}, {"T", "low"}, {"Z", "q2"}});
        Contents contents{top};

        Clocked()
        {
            contents.add_all(root);
            contents.group({}, {r0, r1, r2});
        }
    };
    const ScenePin *pin(const SceneSymbol &symbol, const std::string &name, std::uint32_t count)
    {
        const auto it = std::ranges::find_if(symbol.pins, [&](const ScenePin &each) { return each.name == name && each.count == count; });
        return it == symbol.pins.end() ? nullptr : &*it;
    }
}

TEST(SchematicScene, AGroupIsOneSymbolWithItsMembersPins)
{
    Clocked design;
    const Scene scene = checked_scene(design.root, design.contents);
    const SceneLevel &level = scene.levels[0];
    ASSERT_EQ(level.symbols.size(), 4u); // two ports, the buffer and the group
    const SceneSymbol &group = level.symbols.back();
    EXPECT_EQ(group.kind, SymbolKind::GROUP);
    EXPECT_EQ(group.reference, "3 DFF");
    EXPECT_EQ(group.members, (std::vector<InstanceId>{design.r0, design.r1, design.r2}));
    // All on one net, or tied to one value: one pin.
    ASSERT_NE(pin(group, "CK", 3), nullptr);
    EXPECT_EQ(pin_label(*pin(group, "CK", 3)), "CK x3");
    ASSERT_NE(pin(group, "T", 3), nullptr);
    EXPECT_EQ(pin(group, "T", 3)->tied_to, "0");
    // d leads to its port; the others' data to nothing shown but the group.
    ASSERT_NE(pin(group, "D", 1), nullptr);
    ASSERT_NE(pin(group, "D", 2), nullptr);
    ASSERT_NE(pin(group, "Z", 3), nullptr);
    EXPECT_EQ(group.pins.size(), 5u);
    EXPECT_EQ(level.graph.nets[net(level, "ck")].pins.size(), 2u);
    EXPECT_EQ(level.graph.nets[net(level, "d")].pins.size(), 2u);
    EXPECT_EQ(net(level, "q0"), -1);
    EXPECT_FALSE(level.nets[net(level, "ck")].leads_on);
}

TEST(SchematicScene, GroupsAreNotTiedByWhatNothingShownDrives)
{
    Clocked design;
    const InstanceId r3 = design.place(design.top, design.reg, "r3", {{"D", "x"}, {"CK", "ck2"}, {"Z", "q3"}});
    const InstanceId r4 = design.place(design.top, design.reg, "r4", {{"D", "x"}, {"CK", "ck2"}, {"Z", "q2"}});
    design.contents.add({r3, {}});
    design.contents.add({r4, {}});
    design.contents.group({}, {r3, r4});
    const Scene scene = checked_scene(design.root, design.contents);
    EXPECT_EQ(net(scene.levels[0], "x"), -1);
    EXPECT_EQ(net(scene.levels[0], "ck2"), -1);
    const auto group = std::ranges::find(scene.levels[0].symbols, r3, &SceneSymbol::instance);
    ASSERT_NE(group, scene.levels[0].symbols.end());
    EXPECT_NE(pin(*group, "D", 2), nullptr);
    EXPECT_NE(pin(*group, "CK", 2), nullptr);
}

TEST(SchematicScene, AGroupHasOnlyMembersThatAreThere)
{
    Clocked design;
    design.root.delete_instance(design.r0);
    Scene scene = checked_scene(design.root, design.contents);
    EXPECT_EQ(scene.levels[0].symbols.back().reference, "2 DFF");
    EXPECT_EQ(net(scene.levels[0], "d"), 1); // to nothing, from its port
    // One left is itself.
    design.root.delete_instance(design.r1);
    scene = checked_scene(design.root, design.contents);
    EXPECT_EQ(scene.levels[0].symbols.back().kind, SymbolKind::CELL);
    EXPECT_EQ(scene.levels[0].symbols.back().name, "r2");
}

TEST(SchematicScene, AGroupOfDifferentCellsAndAClosedOneOfBlocks)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    contents.open(design.root, {design.block, {}});
    contents.group({}, {design.block, design.last});
    const Scene scene = checked_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 1u); // the open block isn't seen
    const SceneSymbol &group = *std::ranges::find(scene.levels[0].symbols, SymbolKind::GROUP, &SceneSymbol::kind);
    EXPECT_EQ(group.reference, "2 cells");
    EXPECT_EQ(group.pins.size(), 4u); // a, z, A and Z: names stay apart
}

TEST(SchematicScene, AChosenPathIsInOneRow)
{
    // Three gates in a row; the first also drives the last, whose path input
    // is the lower one.
    Netlist design;
    const DesignId nand = design.cell("NAND3", {"A", "B", "C"});
    const SchematicId top = design.module("TOP").second;
    const InstanceId u0 = design.place(top, nand, "u0", {{"A", "in"}, {"B", "x0"}, {"C", "x1"}, {"Z", "n0"}});
    const InstanceId u1 = design.place(top, nand, "u1", {{"A", "x2"}, {"B", "x3"}, {"C", "n0"}, {"Z", "n1"}});
    const InstanceId u2 = design.place(top, nand, "u2", {{"A", "n0"}, {"B", "x4"}, {"C", "n1"}, {"Z", "out"}});
    const auto pin_of = [&](InstanceId instance, const std::string &name) -> OccurrenceOf<PinId>
    {
        for (const PinId pin : design.root.get_instance_pins(instance))
            if (design.root.get_pin(pin)->name == name)
                return {pin, {}};
        return {};
    };
    Contents contents(top);
    contents.add_all(design.root);
    contents.set_path({pin_of(u0, "A"), pin_of(u0, "Z"), pin_of(u1, "C"), pin_of(u1, "Z"), pin_of(u2, "C"), pin_of(u2, "Z")});
    const auto y_of = [](const SceneLevel &level, const std::string &name, const std::string &pin_name)
    {
        const SceneSymbol &at = *symbol(level, name);
        return level.layout.nodes[static_cast<std::size_t>(&at - level.symbols.data())].y + kRowPitch * pin(at, pin_name)->row;
    };
    const Scene scene = checked_scene(design.root, contents);
    const SceneLevel &level = scene.levels[0];
    ASSERT_EQ(level.graph.spine.size(), 3u);
    for (const char *name : {"u0", "u1", "u2"})
        EXPECT_EQ(y_of(level, name, "Z"), y_of(level, "u0", "Z")) << name;
    EXPECT_EQ(y_of(level, "u1", "C"), y_of(level, "u0", "Z"));
    EXPECT_EQ(y_of(level, "u2", "C"), y_of(level, "u0", "Z"));

    // What is gone, or not shown, is left out of it.
    design.root.delete_instance(u1);
    EXPECT_EQ(checked_scene(design.root, contents).levels[0].graph.spine.size(), 2u);
    contents.remove(OccurrenceOf<InstanceId>{u0, {}});
    EXPECT_EQ(checked_scene(design.root, contents).levels[0].graph.spine.size(), 1u);
    contents.set_path({});
    EXPECT_TRUE(checked_scene(design.root, contents).levels[0].graph.spine.empty());
}

TEST(SchematicScene, AGroupIsWiredToPinsOfNoKnownDirection)
{
    // A pad's pin goes both ways, and nothing says what the black box's do.
    Netlist design;
    const DesignId inv = design.cell("INV", {"A"});
    const DesignId pad = design.root.create_design(DesignData{.library = design.library, .name = "PAD"});
    const AbstractId abstract = design.root.create_abstract(AbstractData{.design = pad});
    design.root.create_terminal(TerminalData{.abstract = abstract, .name = "P", .direction = SignalDirection::INOUT});
    const DesignId box = design.root.create_design(DesignData{.library = design.library, .name = "BOX"});
    const SchematicId top = design.module("TOP").second;
    const InstanceId u0 = design.place(top, inv, "u0", {{"A", "x"}, {"Z", "x0"}});
    const InstanceId u1 = design.place(top, inv, "u1", {{"A", "y"}, {"Z", "y0"}});
    design.place(top, pad, "pad", {{"P", "x"}});
    design.place(top, box, "box", {{"Q", "y"}});
    Contents contents(top);
    contents.add_all(design.root);
    contents.group({}, {u0, u1});
    const Scene scene = checked_scene(design.root, contents);
    for (const char *name : {"x", "y"})
    {
        const int at = net(scene.levels[0], name);
        ASSERT_GE(at, 0) << name;
        EXPECT_EQ(scene.levels[0].graph.nets[at].pins.size(), 2u) << name;
    }
}

TEST(SchematicScene, APathGoesThroughABlockByItsPins)
{
    TwoLevels design;
    const auto pin_of = [&](InstanceId instance, const std::string &name)
    {
        PinId found;
        for (const PinId pin : design.root.get_instance_pins(instance))
            if (design.root.get_pin(pin)->name == name)
                found = pin;
        return found;
    };
    const Occurrence inside{{design.block}};
    Contents contents(design.top);
    contents.add_all(design.root);
    contents.set_path({{pin_of(design.block, "a"), {}}, {pin_of(design.first, "A"), inside}, {pin_of(design.first, "Z"), inside}, {pin_of(design.second, "A"), inside},
                       {pin_of(design.second, "Z"), inside}, {pin_of(design.block, "z"), {}}, {pin_of(design.last, "A"), {}}, {pin_of(design.last, "Z"), {}}});
    for (const bool open : {false, true})
    {
        if (open)
            contents.open(design.root, {design.block, {}});
        const Scene scene = checked_scene(design.root, contents);
        ASSERT_EQ(scene.levels.size(), open ? 2u : 1u);
        for (const SceneLevel &level : scene.levels)
        {
            const std::vector<SpineStep> &steps = level.graph.spine;
            ASSERT_EQ(steps.size(), 2u);
            EXPECT_EQ(level.layout.nodes[steps[0].node].y + kRowPitch * steps[0].out_row, level.layout.nodes[steps[1].node].y + kRowPitch * steps[1].in_row);
        }
    }
}

namespace
{
    // in -> a NAND2 (with `side` on B) -> n -> a register, clocked by `ck`.
    struct WithLogic : Netlist
    {
        DesignId nand = cell("NAND2", {"A", "B"});
        DesignId flop = cell("DFF", {"D", "CK"});
        SchematicId top = module("TOP").second;
        InstanceId gate = place(top, nand, "gate", {{"A", "in"}, {"B", "side"}, {"Z", "n"}});
        InstanceId r0 = place(top, flop, "r0", {{"D", "n"}, {"CK", "ck"}, {"Z", "q0"}});
        InstanceId r1 = place(top, flop, "r1", {{"D", "n"}, {"CK", "ck"}, {"Z", "q1"}});
        Contents contents{top};
        CellLogicLibrary logic{{"NAND2", {.output = "Z", .gates = gates_of("!(A&B)").value()}}, {"DFF", {.kind = CellLogic::Kind::FLOP, .clock = "CK"}}};

        WithLogic() { contents.add_all(root); }
        Scene scene() const
        {
            Scene built = build_scene(root, contents, {.logic = &logic});
            for (const SceneLevel &level : built.levels)
                check_layout(level.graph, level.layout);
            return built;
        }
    };
}

TEST(SchematicScene, CellsOfKnownFunctionAreDrawnAsWhatTheyAre)
{
    WithLogic design;
    Scene scene = design.scene();
    const SceneSymbol *gate = symbol(scene.levels[0], "gate");
    ASSERT_TRUE(gate->drawing.has_value());
    EXPECT_EQ(scene.drawings.at(*gate->drawing).bubbles.size(), 1u);
    EXPECT_NE(pin(*gate, "A")->row, pin(*gate, "B")->row);
    ASSERT_TRUE(symbol(scene.levels[0], "r0")->drawing.has_value());

    // None for a cell it doesn't have.
    design.logic.erase("NAND2");
    scene = design.scene();
    EXPECT_FALSE(symbol(scene.levels[0], "gate")->drawing.has_value());
    EXPECT_TRUE(symbol(scene.levels[0], "r0")->drawing.has_value());
}

// A function of other pins than the cell's is of another cell with its name.
TEST(SchematicScene, AFunctionOfOtherPinsIsNotDrawn)
{
    WithLogic design;
    for (const char *function : {"!(A&C)", "!(A&B&C)", "!A"})
    {
        design.logic["NAND2"].gates = gates_of(function).value();
        EXPECT_FALSE(symbol(design.scene().levels[0], "gate")->drawing.has_value()) << function;
    }
    design.logic["NAND2"] = {.output = "Y", .gates = gates_of("!(A&B)").value()};
    EXPECT_FALSE(symbol(design.scene().levels[0], "gate")->drawing.has_value());
}

TEST(SchematicScene, APathThroughAGateIsStraightAndAGroupOfRegistersIsMarked)
{
    WithLogic design;
    const PinId in = design.root.get_pin_by_name(design.gate, "B"), out = design.root.get_pin_by_name(design.gate, "Z"), end = design.root.get_pin_by_name(design.r0, "D");
    design.contents.set_path({{in, {}}, {out, {}}, {end, {}}});
    Scene scene = design.scene();
    const SceneSymbol *gate = symbol(scene.levels[0], "gate");
    ASSERT_TRUE(gate->drawing.has_value());
    EXPECT_EQ(pin(*gate, "B")->row, pin(*gate, "Z")->row);

    design.contents.set_path({});
    design.contents.group({}, {design.r0, design.r1});
    scene = design.scene();
    const auto group = std::ranges::find(scene.levels[0].symbols, SymbolKind::GROUP, &SceneSymbol::kind);
    ASSERT_NE(group, scene.levels[0].symbols.end());
    EXPECT_TRUE(group->drawing.has_value());
}
