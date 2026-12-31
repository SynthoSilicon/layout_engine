#include "../routes.hpp"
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
    PinId pin_of(const Root &root, InstanceId instance, const std::string &name)
    {
        for (const PinId pin : root.get_instance_pins(instance))
            if (root.get_pin(pin)->name == name)
                return pin;
        return {};
    }

    // The path's part of each net, in one piece from a pin to a pin.
    std::size_t nets_on_path(const Scene &scene)
    {
        std::size_t nets = 0;
        for (const SceneLevel &level : scene.levels)
        {
            check_layout(level.graph, level.layout);
            for (const SceneNet &net : level.nets)
            {
                nets += !net.on_path.empty();
                for (std::size_t i = 0; i + 1 < net.on_path.size(); ++i)
                    EXPECT_TRUE(test::meet(net.on_path[i], net.on_path[i + 1])) << net.name;
            }
        }
        return nets;
    }

    // clk -> root buffer -> c -> r0, r1, a gate -> g -> r2, r3 (another cell).
    struct Clock : Netlist
    {
        DesignId buf = cell("BUF", {"A"});
        DesignId gate = cell("GATE", {"CK", "EN"});
        DesignId reg = cell("DFF", {"D", "CK"});
        DesignId reg2 = cell("DFF2", {"D", "CK"});
        DesignId design;
        SchematicId top;
        PortId clk;
        InstanceId b, g, r0, r1, r2, r3, other;

        Clock()
        {
            std::tie(design, top) = module("TOP");
            clk = port(top, "clk", SignalDirection::INPUT);
            b = place(top, buf, "b", {{"A", "clk"}, {"Z", "c"}});
            g = place(top, gate, "g", {{"CK", "c"}, {"EN", "en"}, {"Z", "g"}});
            r0 = place(top, reg, "r0", {{"D", "x"}, {"CK", "c"}, {"Z", "y"}});
            r1 = place(top, reg, "r1", {{"D", "y"}, {"CK", "c"}, {"Z", "z"}});
            r2 = place(top, reg, "r2", {{"D", "x"}, {"CK", "g"}});
            r3 = place(top, reg2, "r3", {{"D", "x"}, {"CK", "g"}});
            other = place(top, buf, "other", {{"A", "z"}, {"Z", "x"}});
        }
        Contents clock(NetId from, const ClockOptions &options = {})
        {
            const auto connectivity = FlatConnectivity::build(root, design);
            EXPECT_TRUE(connectivity.has_value());
            Contents contents(top);
            show_clock(root, **connectivity, contents, std::vector{(*connectivity)->net(OccurrenceOf<NetId>{from, {}})}, options);
            return contents;
        }
    };
}

TEST(SchematicRoutes, AClockGoesThroughBuffersUpToOtherCells)
{
    Clock design;
    const Contents contents = design.clock(port_net(design.root, design.clk));
    EXPECT_EQ(contents.instances({}), (std::set<InstanceId>{design.b, design.g, design.r0, design.r1}));
    EXPECT_EQ(contents.ports(), std::set<PortId>{design.clk});
    // The gate is another cell, so it isn't with the registers.
    ASSERT_EQ(contents.groups({}).size(), 1u);
    EXPECT_EQ(contents.groups({})[0], (std::set<InstanceId>{design.r0, design.r1}));
}

TEST(SchematicRoutes, AClockGoesThroughTheCellsNamed)
{
    Clock design;
    const Contents contents = design.clock(design.net(design.top, "c"), {.through = {design.gate}});
    // With the buffer that drives the net it starts at.
    EXPECT_EQ(contents.instances({}), (std::set<InstanceId>{design.b, design.g, design.r0, design.r1, design.r2, design.r3}));
    EXPECT_TRUE(contents.ports().empty());
    EXPECT_EQ(contents.groups({}).size(), 1u); // r2 and r3 are different cells
    EXPECT_TRUE(design.clock(design.net(design.top, "c"), {.group = false}).groups({}).empty());
}

TEST(SchematicRoutes, AClockThatDrivesItselfEnds)
{
    Netlist design;
    const DesignId buf = design.cell("BUF", {"A"});
    const auto [module, top] = design.module("TOP");
    const InstanceId a = design.place(top, buf, "a", {{"A", "x"}, {"Z", "y"}});
    const InstanceId b = design.place(top, buf, "b", {{"A", "y"}, {"Z", "x"}});
    const auto connectivity = FlatConnectivity::build(design.root, module);
    Contents contents(top);
    show_clock(design.root, **connectivity, contents, std::vector{(*connectivity)->net(OccurrenceOf<NetId>{design.net(top, "x"), {}}), FlatConnectivity::none});
    EXPECT_EQ(contents.instances({}), (std::set<InstanceId>{a, b}));
}

TEST(SchematicRoutes, APathFindsTheBlockPinsItGoesThrough)
{
    // From the top's in, through both inverters of the block, to its out.
    TwoLevels design;
    const Occurrence inside{{design.block}};
    Contents contents(design.top);
    contents.group({}, {design.block, design.last});
    const std::vector<PathPoint> points{design.in,
                                        OccurrenceOf<PinId>{pin_of(design.root, design.first, "A"), inside},
                                        OccurrenceOf<PinId>{pin_of(design.root, design.first, "Z"), inside},
                                        OccurrenceOf<PinId>{pin_of(design.root, design.second, "A"), inside},
                                        OccurrenceOf<PinId>{pin_of(design.root, design.second, "Z"), inside},
                                        OccurrenceOf<PinId>{pin_of(design.root, design.last, "A"), {}},
                                        OccurrenceOf<PinId>{pin_of(design.root, design.last, "Z"), {}},
                                        design.out};
    show_path(design.root, contents, points);
    ASSERT_EQ(contents.path().size(), 8u);
    EXPECT_EQ(contents.path()[0], (OccurrenceOf<PinId>{pin_of(design.root, design.block, "a"), {}}));
    EXPECT_EQ(contents.path()[5], (OccurrenceOf<PinId>{pin_of(design.root, design.block, "z"), {}}));
    EXPECT_TRUE(contents.is_open({design.block, {}}));
    EXPECT_EQ(contents.ports(), (std::set<PortId>{design.in, design.out}));

    const Scene scene = build_scene(design.root, contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_EQ(scene.levels[0].graph.spine.size(), 2u);
    EXPECT_EQ(scene.levels[1].graph.spine.size(), 2u);
    EXPECT_EQ(nets_on_path(scene), 4u); // a, m and z inside, n outside
}

TEST(SchematicRoutes, APathLeavesABlockByAnAssignedPort)
{
    TwoLevels design;
    // The second inverter drives a wire that is assigned to the port.
    const NetId wire = design.net(design.below, "w");
    ASSERT_TRUE(design.root.update_pin(pin_of(design.root, design.second, "Z"), {}, wire, {}, {}, {}));
    ASSERT_TRUE(design.root.update_net(design.net(design.below, "z"), {}, {}, wire, {}, {}, {}, {}, {}, {}));
    Contents contents(design.top);
    show_path(design.root, contents,
              std::vector<PathPoint>{OccurrenceOf<PinId>{pin_of(design.root, design.second, "Z"), {{design.block}}},
                                     OccurrenceOf<PinId>{pin_of(design.root, design.last, "A"), {}}});
    ASSERT_EQ(contents.path().size(), 3u);
    EXPECT_EQ(contents.path()[1].id, pin_of(design.root, design.block, "z"));
}

TEST(SchematicRoutes, OnlyThePathsPartOfANetIsOnIt)
{
    // u0 drives three; the path takes the last.
    Netlist design;
    const DesignId inv = design.cell("INV", {"A"});
    const SchematicId top = design.module("TOP").second;
    const InstanceId u0 = design.place(top, inv, "u0", {{"A", "in"}, {"Z", "n"}});
    design.place(top, inv, "u1", {{"A", "n"}, {"Z", "x1"}});
    design.place(top, inv, "u2", {{"A", "n"}, {"Z", "x2"}});
    const InstanceId u3 = design.place(top, inv, "u3", {{"A", "n"}, {"Z", "x3"}});
    Contents contents(top);
    contents.add_all(design.root);
    show_path(design.root, contents, std::vector<PathPoint>{OccurrenceOf<PinId>{pin_of(design.root, u0, "Z"), {}}, OccurrenceOf<PinId>{pin_of(design.root, u3, "A"), {}}});
    const Scene scene = build_scene(design.root, contents);
    EXPECT_EQ(nets_on_path(scene), 1u);
    const SceneLevel &level = scene.levels[0];
    const auto length = [](const std::vector<GridLine> &lines)
    {
        int total = 0;
        for (const GridLine &line : lines)
            total += line.b.x - line.a.x + line.b.y - line.a.y;
        return total;
    };
    for (std::size_t n = 0; n < level.nets.size(); ++n)
        if (level.nets[n].name == "n")
        {
            EXPECT_GT(length(level.layout.nets[n].lines), length(level.nets[n].on_path));
            // All of it is level: the two are in one row.
            EXPECT_TRUE(std::ranges::all_of(level.nets[n].on_path, [](const GridLine &line) { return line.a.y == line.b.y; }));
        }
}

TEST(SchematicRoutes, WhatIsGoneIsLeftOutOfAPath)
{
    TwoLevels design;
    const PinId pin = pin_of(design.root, design.last, "A");
    design.root.delete_pin(pin);
    Contents contents(design.top);
    show_path(design.root, contents, std::vector<PathPoint>{OccurrenceOf<PinId>{pin, {}}, OccurrenceOf<PinId>{pin_of(design.root, design.last, "Z"), {}}, PortId{}});
    EXPECT_EQ(contents.path().size(), 1u);
    EXPECT_EQ(contents.instances({}), std::set<InstanceId>{design.last});
}

TEST(SchematicRoutes, APathLeavesABlockByThePortThatLeadsOn)
{
    // The block's output is on two ports, and only the later one is used.
    TwoLevels design;
    const NetId z = design.net(design.below, "z");
    design.root.create_port(PortData{.schematic = design.below, .name = "y", .direction = SignalDirection::OUTPUT, .net = z});
    design.root.create_port(PortData{.schematic = design.below, .name = "z2", .direction = SignalDirection::OUTPUT, .net = z});
    const PinId z_pin = pin_of(design.root, design.block, "z");
    const NetId n = design.root.get_pin(z_pin)->net;
    ASSERT_TRUE(design.root.update_pin(z_pin, {}, NetId{}, {}, {}, {}));
    design.root.create_pin(PinData{.instance = design.block, .name = "y", .net = design.net(design.top, "unused")});
    const PinId used = design.root.create_pin(PinData{.instance = design.block, .name = "z2", .net = n});
    Contents contents(design.top);
    show_path(design.root, contents,
              std::vector<PathPoint>{OccurrenceOf<PinId>{pin_of(design.root, design.second, "Z"), {{design.block}}},
                                     OccurrenceOf<PinId>{pin_of(design.root, design.last, "A"), {}}});
    ASSERT_EQ(contents.path().size(), 3u);
    EXPECT_EQ(contents.path()[1].id, used);
}

TEST(SchematicRoutes, WhatIsShownIsTakenOutOfItsGroup)
{
    Clock design;
    const auto connectivity = FlatConnectivity::build(design.root, design.design);
    Contents contents(design.top);
    contents.group({}, {design.b, design.r0, design.r1, design.other});
    const std::vector nets{(*connectivity)->net(OccurrenceOf<NetId>{design.net(design.top, "c"), {}})};
    show_clock(design.root, **connectivity, contents, nets, {.group = false});
    EXPECT_TRUE(contents.groups({}).empty());
}

namespace
{
    // in -> i0 -> n0 -> r0 -> q0 -> nand (B: side) -> n1 -> block(first, second)
    // -> n2 -> r1 -> out.
    struct Trace : TwoLevels
    {
        DesignId nand = cell("NAND2", {"A", "B"});
        DesignId flop = cell("DFF", {"D", "CK"});
        DesignId design;
        SchematicId chip;
        PortId start, side, end;
        InstanceId i0, r0, gate, u, r1;
        CellLogicLibrary logic{{"DFF", {.kind = CellLogic::Kind::FLOP, .clock = "CK"}}};

        Trace()
        {
            std::tie(design, chip) = module("CHIP");
            start = port(chip, "start", SignalDirection::INPUT);
            side = port(chip, "side", SignalDirection::INPUT);
            end = port(chip, "end", SignalDirection::OUTPUT);
            i0 = place(chip, inv, "i0", {{"A", "start"}, {"Z", "n0"}});
            r0 = place(chip, flop, "r0", {{"D", "n0"}, {"CK", "ck"}, {"Z", "q0"}});
            gate = place(chip, nand, "gate", {{"A", "q0"}, {"B", "side"}, {"Z", "n1"}});
            u = place(chip, pair, "u", {{"a", "n1"}, {"z", "n2"}});
            r1 = place(chip, flop, "r1", {{"D", "n2"}, {"CK", "ck"}, {"Z", "end"}});
        }
        std::expected<Contents, std::string> fan(const SchematicObject &from, FanOptions options) const
        {
            const auto connectivity = FlatConnectivity::build(root, design);
            EXPECT_TRUE(connectivity.has_value());
            Contents contents(chip);
            const auto done = show_fan(root, **connectivity, contents, std::vector{from}, options);
            if (!done)
            {
                EXPECT_EQ(contents, Contents(chip));
                return std::unexpected(done.error());
            }
            return contents;
        }
        SchematicObject pin(InstanceId instance, const char *name, Occurrence in = {}) const { return {pin_of(root, instance, name), std::move(in)}; }
    };
    using Instances = std::set<InstanceId>;
}

TEST(SchematicFan, GoesAsManyCellsDeepAsAsked)
{
    const Trace design;
    auto shown = design.fan(design.pin(design.r1, "D"), {.fanin = true});
    ASSERT_TRUE(shown.has_value()) << shown.error();
    EXPECT_EQ(shown->instances({}), (Instances{design.r1, design.u}));
    EXPECT_EQ(shown->instances({{design.u}}), Instances{design.second});
    shown = design.fan(design.pin(design.r1, "D"), {.fanin = true, .levels = 3});
    EXPECT_EQ(shown->instances({}), (Instances{design.r1, design.u, design.gate}));
    EXPECT_EQ(shown->instances({{design.u}}), (Instances{design.first, design.second}));
    // Without knowing r0 as a register, on through it.
    shown = design.fan(design.pin(design.r1, "D"), {.fanin = true, .levels = 9});
    EXPECT_EQ(shown->instances({}), (Instances{design.r1, design.u, design.gate, design.r0, design.i0}));
    EXPECT_EQ(shown->ports(), (std::set<PortId>{design.start, design.side}));
}

TEST(SchematicFan, StopsAtRegistersAndPorts)
{
    const Trace design;
    const FanOptions fanin{.fanin = true, .levels = 0, .logic = &design.logic}, fanout{.levels = 0, .logic = &design.logic};
    const Instances between{design.r0, design.gate, design.u, design.r1};
    auto shown = design.fan(design.pin(design.r1, "D"), fanin);
    ASSERT_TRUE(shown.has_value()) << shown.error();
    EXPECT_EQ(shown->instances({}), between);
    EXPECT_EQ(shown->ports(), std::set<PortId>{design.side});
    shown = design.fan(design.pin(design.r0, "Z"), fanout);
    EXPECT_EQ(shown->instances({}), between);
    EXPECT_TRUE(shown->ports().empty());
    // A register that is given is traced from its own far side.
    EXPECT_EQ(design.fan({design.r0, {}}, fanout)->instances({}), between);
    EXPECT_EQ(design.fan({design.r0, {}}, fanin)->instances({}), (Instances{design.r0, design.i0}));
    // But a pin that ends at one goes no further.
    EXPECT_EQ(design.fan(design.pin(design.r0, "D"), fanout)->instances({}), Instances{design.r0});
    // And one that enters a cell goes through it.
    EXPECT_EQ(design.fan(design.pin(design.gate, "B"), fanout)->instances({}), (Instances{design.gate, design.u, design.r1}));
}

TEST(SchematicFan, StartsAtPortsNetsAndPinsOfBlocks)
{
    const Trace design;
    const FanOptions one;
    EXPECT_EQ(design.fan({design.start, {}}, one)->instances({}), Instances{design.i0});
    EXPECT_EQ(design.fan({design.start, {}}, one)->ports(), std::set<PortId>{design.start});
    EXPECT_EQ(design.fan({design.root.get_net_by_name(design.chip, "n0"), {}}, one)->instances({}), Instances{design.r0});
    // Inside a block, on its net out of it.
    EXPECT_EQ(design.fan({design.root.get_net_by_name(design.below, "z"), {{design.u}}}, one)->instances({}), Instances{design.r1});
    const auto of_block = design.fan(design.pin(design.u, "a"), one);
    ASSERT_TRUE(of_block.has_value());
    EXPECT_EQ(of_block->instances({{design.u}}), Instances{design.first});
    // All of a block, which stays closed.
    EXPECT_EQ(design.fan({design.u, {}}, one)->instances({}), (Instances{design.u, design.r1}));
    EXPECT_EQ(design.fan({design.u, {}}, {.fanin = true})->instances({}), (Instances{design.u, design.gate}));
    EXPECT_FALSE(design.fan({design.u, {}}, one)->is_open({design.u, {}}));
}

TEST(SchematicFan, ErrorsChangeNothing)
{
    const Trace design;
    EXPECT_FALSE(design.fan({design.r1, {}}, {.fanin = true, .levels = 0}).has_value());       // registers not known
    EXPECT_FALSE(design.fan({InstanceId{}, {}}, {}).has_value());                              // gone
    EXPECT_FALSE(design.fan(design.pin(design.r1, "D"), {.fanin = true, .levels = 9, .most = 3}).has_value());
}

TEST(SchematicFan, ALoopOfGatesEnds)
{
    Netlist design;
    const DesignId inv = design.cell("INV", {"A"});
    const auto [module, top] = design.module("TOP");
    const InstanceId a = design.place(top, inv, "a", {{"A", "x"}, {"Z", "y"}, {"VDD", "VDD"}});
    const InstanceId b = design.place(top, inv, "b", {{"A", "y"}, {"Z", "x"}, {"VDD", "VDD"}});
    design.place(top, inv, "other", {{"A", "o"}, {"Z", "p"}, {"VDD", "VDD"}}); // only by the supply
    const auto connectivity = FlatConnectivity::build(design.root, module);
    for (const bool fanin : {false, true})
    {
        Contents contents(top);
        ASSERT_TRUE(show_fan(design.root, **connectivity, contents, std::vector<SchematicObject>{{a, {}}}, {.fanin = fanin, .levels = 50}).has_value());
        EXPECT_EQ(contents.instances({}), (Instances{a, b}));
    }
}
