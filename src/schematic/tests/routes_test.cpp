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
