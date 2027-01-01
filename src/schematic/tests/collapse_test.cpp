#include "../collapse.hpp"

#include "../bit_names.hpp"
#include "../pick.hpp"
#include "../scene.hpp"
#include "../svg.hpp"
#include "layout_checks.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <set>
#include <string>

using namespace le;
using namespace le::schematic;
using le::schematic::test::check_layout;
using le::schematic::test::Netlist;

namespace
{
    CellLogic buffer(bool inverted)
    {
        return {.output = "Z", .gates = {.shape = Gate::Shape::BUFFER, .inverted = inverted, .inputs = {{.shape = Gate::Shape::PIN, .inputs = {}, .pin = "A"}}, .pin = {}}};
    }

    struct Design : Netlist
    {
        DesignId buf = cell("BUF", {"A"}), big = cell("BUF_BIG", {"A"}), inv = cell("INV", {"A"});
        DesignId reg = cell("DFF", {"D", "CK", "RN"}), strong = cell("DFF_BIG", {"D", "CK", "RN"});
        SchematicId top = module("TOP").second;
        CellLogicLibrary logic;

        Design()
        {
            logic["BUF"] = logic["BUF_BIG"] = buffer(false);
            logic["INV"] = buffer(true);
            logic["DFF"] = logic["DFF_BIG"] = {.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"RN"}, .controls = {"RN"}};
        }

        InstanceId flop(const std::string &name, const std::string &d, const std::string &q, const char *clock = "ck", const char *reset = "rst", bool is_strong = false)
        {
            return place(top, is_strong ? strong : reg, name, {{"D", d.c_str()}, {"CK", clock}, {"RN", reset}, {"Z", q.c_str()}});
        }

        // A block's bus pins and ports, `width` bits of each.
        DesignId bus_block(const std::string &name, int width)
        {
            const auto [design, schematic] = module(name);
            for (int i = 0; i < width; ++i)
            {
                port(schematic, "a[" + std::to_string(i) + "]", SignalDirection::INPUT);
                port(schematic, "z[" + std::to_string(i) + "]", SignalDirection::OUTPUT);
            }
            return design;
        }
        PinId pin(InstanceId instance, const std::string &name, const std::string &on)
        {
            return root.create_pin(PinData{.instance = instance, .name = name, .net = net(top, on)});
        }

        Contents all() const
        {
            Contents contents(top);
            contents.add_all(root);
            return contents;
        }
        Scene scene(const Contents &contents) const
        {
            Scene built = build_scene(root, contents, {.logic = &logic});
            for (const SceneLevel &level : built.levels)
                check_layout(level.graph, level.layout);
            return built;
        }
    };

    std::string bit(const std::string &name, int i) { return name + "[" + std::to_string(i) + "]"; }

    const SceneSymbol &symbol(const SceneLevel &level, const std::string &name)
    {
        static const SceneSymbol none;
        const auto it = std::ranges::find(level.symbols, name, &SceneSymbol::name);
        EXPECT_NE(it, level.symbols.end()) << name;
        return it == level.symbols.end() ? none : *it;
    }
    const SceneNet &net_of(const SceneLevel &level, const std::string &name)
    {
        static const SceneNet none;
        const auto it = std::ranges::find(level.nets, name, &SceneNet::name);
        EXPECT_NE(it, level.nets.end()) << name;
        return it == level.nets.end() ? none : *it;
    }

    // d[3:0] -> block a -> m[3:0] -> block b -> q[3:0].
    struct TwoBlocks : Design
    {
        DesignId block = bus_block("BLOCK", 4);
        InstanceId a = place(top, block, "a", {}), b = place(top, block, "b", {});

        TwoBlocks()
        {
            for (int i = 0; i < 4; ++i)
            {
                port(top, bit("d", i), SignalDirection::INPUT);
                port(top, bit("q", i), SignalDirection::OUTPUT);
                pin(a, bit("a", i), bit("d", i));
                pin(a, bit("z", i), bit("m", i));
                pin(b, bit("a", i), bit("m", i));
                pin(b, bit("z", i), bit("q", i));
            }
        }
    };
}

TEST(SchematicBitNames, TheLastIndexIsTheBit)
{
    EXPECT_EQ(bit_name("d[3]")->base, "d");
    EXPECT_EQ(bit_name("d[3]")->index, 3u);
    EXPECT_EQ(bit_name("d[2][13]")->base, "d[2]");
    EXPECT_EQ(bit_name("d_reg_12_", true)->base, "d_reg");
    EXPECT_EQ(bit_name("d_reg_12_", true)->index, 12u);
    for (const char *const name : {"", "d", "d3", "[3]", "d[]", "d[x]", "d[-1]", "d[3", "d_reg_12_", "d[99999999999]"})
        EXPECT_FALSE(bit_name(name)) << name;
    EXPECT_EQ(bit_name("d_q[7]$_DFFE_PN0P_", true)->base, "d_q");
    EXPECT_EQ(bit_name("d_q[7]$_DFFE_PN0P_", true)->index, 7u);
    EXPECT_EQ(bit_name("d_q_7_$_DFF_P_", true)->index, 7u);
    EXPECT_FALSE(bit_name("d_q[7]$_DFFE_PN0P_"));
    for (const char *const name : {"d$_DFF_P_", "$_DFF_P_", "$_", "_", "__", "d__", "d_x_", "_3_"})
        EXPECT_FALSE(bit_name(name, true)) << name;
}

TEST(SchematicBitNames, ARange)
{
    EXPECT_EQ(range_name({}), "");
    EXPECT_EQ(range_name({"d"}), "d");
    EXPECT_EQ(range_name({"d[3]"}), "d[3]");
    EXPECT_EQ(range_name({"d[1]", "d[0]", "d[2]"}), "d[2:0]");
    EXPECT_EQ(range_name({"d_0_", "d_3_"}), "d[3..0]");
    EXPECT_EQ(range_name({"d[0]$_DFF_P_", "d[1]$_DFF_P_"}), "d[1:0]");
    EXPECT_EQ(range_name({"d[0]", "e[1]"}), "d[0] ..");
    EXPECT_EQ(range_name({"d[0]", "e"}), "d[0] ..");
}

TEST(SchematicCollapse, BitsOfABusAreOnePortPinAndWire)
{
    TwoBlocks design;
    Contents contents = design.all();
    EXPECT_EQ(design.scene(contents).levels[0].nets.size(), 12u);

    collapse(design.root, {}, contents);
    const Scene scene = design.scene(contents);
    const SceneLevel &level = scene.levels[0];
    ASSERT_EQ(level.symbols.size(), 4u);
    ASSERT_EQ(level.nets.size(), 3u);
    EXPECT_EQ(symbol(level, "d[3:0]").ports.size(), 4u);
    EXPECT_EQ(symbol(level, "q[3:0]").kind, SymbolKind::OUTPUT_PORT);
    const SceneSymbol &a = symbol(level, "a");
    ASSERT_EQ(a.pins.size(), 2u);
    EXPECT_EQ(a.pins[0].name, "a[3:0]");
    EXPECT_EQ(a.pins[0].bits.size(), 4u);
    EXPECT_EQ(net_of(level, "m[3:0]").bits.size(), 4u);
    EXPECT_FALSE(net_of(level, "m[3:0]").leads_on);
    EXPECT_NE(svg(scene).find(">/4<"), std::string::npos);

    // Each stands for all its bits.
    const auto index = [&](const std::string &name) { return static_cast<std::uint32_t>(std::ranges::find(level.symbols, name, &SceneSymbol::name) - level.symbols.begin()); };
    EXPECT_EQ(objects_of(scene, {SceneItem::Kind::NET, 0, 0}).size(), 4u);
    EXPECT_EQ(objects_of(scene, {SceneItem::Kind::SYMBOL, 0, index("d[3:0]")}).size(), 4u);
    EXPECT_EQ(objects_of(scene, {SceneItem::Kind::PIN, 0, index("a"), 0}).size(), 4u);
    EXPECT_EQ(objects_of(scene, {SceneItem::Kind::SYMBOL, 0, index("a")}).size(), 1u);

    contents.ungroup_all();
    EXPECT_EQ(design.scene(contents).levels[0].nets.size(), 12u);
}

TEST(SchematicCollapse, ABusPartsWhereItsBitsGoDifferentWays)
{
    TwoBlocks design;
    // One bit also goes to a cell, and one is tied.
    design.place(design.top, design.buf, "tap", {{"A", "m[2]"}, {"Z", "t"}});
    Contents contents = design.all();
    collapse(design.root, {}, contents);
    const Scene scene = design.scene(contents);
    const SceneLevel &level = scene.levels[0];
    EXPECT_EQ(net_of(level, "m[3..0]").bits.size(), 3u);
    EXPECT_TRUE(net_of(level, "m[2]").bits.empty());
    ASSERT_EQ(symbol(level, "b").pins.size(), 3u);
}

TEST(SchematicCollapse, ANetOnTwoBitsIsNotOneOfTheBus)
{
    Design design;
    const InstanceId a = design.place(design.top, design.bus_block("BLOCK", 3), "a", {});
    design.pin(a, "a[0]", "n");
    design.pin(a, "a[1]", "n");
    design.pin(a, "a[2]", "m");
    Contents contents = design.all();
    collapse(design.root, {}, contents);
    EXPECT_EQ(design.scene(contents).levels[0].symbols[0].pins.size(), 3u);
}

TEST(SchematicCollapse, ThePathKeepsItsOwnWire)
{
    TwoBlocks design;
    const auto pin = [&](InstanceId instance, const char *name) { return design.root.get_pin_by_name(instance, name); };
    Contents contents = design.all();
    contents.set_path({{pin(design.a, "z[1]"), {}}, {pin(design.b, "a[1]"), {}}});
    collapse(design.root, {}, contents);
    const Scene scene = design.scene(contents);
    EXPECT_FALSE(net_of(scene.levels[0], "m[1]").on_path.empty());
    EXPECT_EQ(net_of(scene.levels[0], "m[3..0]").bits.size(), 3u);
}

TEST(SchematicCollapse, AnOpenBlockKeepsEachPin)
{
    TwoBlocks design;
    const SchematicId below = design.root.get_design_schematic(design.block);
    for (int i = 0; i < 4; ++i)
        design.place(below, design.buf, "u" + std::to_string(i), {{"A", bit("a", i).c_str()}, {"Z", bit("z", i).c_str()}});
    Contents contents = design.all();
    contents.open(design.root, {design.a, {}});
    collapse(design.root, design.logic, contents);
    const Scene scene = design.scene(contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_EQ(symbol(scene.levels[0], "a").pins.size(), 8u);
    // The other block is closed, but its wires lead to pins that are apart.
    EXPECT_EQ(symbol(scene.levels[0], "b").pins.size(), 5u);
}

TEST(SchematicCollapse, RegistersOfABusWithTheSameControls)
{
    Design design;
    for (int i = 0; i < 4; ++i)
        design.flop("r_reg" + (i % 2 ? "[" + std::to_string(i) + "]" : "_" + std::to_string(i) + "_"), bit("d", i), bit("q", i), "ck", "rst", i == 3);
    design.flop("r_reg[4]", "d[4]", "q[4]", "other");
    design.flop("r_reg[5]", "d[5]", "q[5]", "ck", "other");
    design.flop("lone", "x", "y");
    for (int i = 0; i < 6; ++i)
        design.port(design.top, bit("d", i), SignalDirection::INPUT);
    Contents contents = design.all();
    collapse(design.root, design.logic, contents, {.buses = false, .buffers = false});
    ASSERT_EQ(contents.groups({}).size(), 1u);
    EXPECT_EQ(contents.groups({})[0].size(), 4u);
    EXPECT_FALSE(contents.joins_buses());

    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}).size(), 1u);
    const Scene scene = design.scene(contents);
    const SceneSymbol &bits = symbol(scene.levels[0], "r_reg[3:0]");
    EXPECT_EQ(bits.reference, "4 cells");
    EXPECT_TRUE(bits.drawing.has_value()) << "of two sizes, but alike";
    const auto d = std::ranges::find(bits.pins, "D", &ScenePin::name);
    ASSERT_NE(d, bits.pins.end());
    EXPECT_EQ(d->count, 4u);
    EXPECT_EQ(std::ranges::count(bits.pins, "D", &ScenePin::name), 1);
    EXPECT_EQ(symbol(scene.levels[0], "d[3:0]").ports.size(), 4u);
}

TEST(SchematicCollapse, AChainOfBuffersIsOne)
{
    Design design;
    design.port(design.top, "in", SignalDirection::INPUT);
    const InstanceId a = design.place(design.top, design.buf, "a", {{"A", "in"}, {"Z", "n1"}});
    const InstanceId b = design.place(design.top, design.inv, "b", {{"A", "n1"}, {"Z", "n2"}});
    const InstanceId c = design.place(design.top, design.buf, "c", {{"A", "n2"}, {"Z", "n3"}});
    // n3 has two loads, so each of them starts its own.
    const InstanceId d = design.place(design.top, design.buf, "d", {{"A", "n3"}, {"Z", "n4"}});
    const InstanceId e = design.place(design.top, design.buf, "e", {{"A", "n4"}, {"Z", "n5"}});
    design.place(design.top, design.buf, "f", {{"A", "n3"}, {"Z", "n6"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{a, b, c}, {d, e}}));

    const auto chain = buffer_chain(design.root, design.logic, {c, a, b});
    ASSERT_TRUE(chain);
    EXPECT_EQ(chain->cells, (std::vector<InstanceId>{a, b, c}));
    EXPECT_TRUE(chain->inverts);
    EXPECT_FALSE(buffer_chain(design.root, design.logic, {a, c}));
    EXPECT_FALSE(buffer_chain(design.root, design.logic, {a, b, c, d}));

    Scene scene = design.scene(contents);
    ASSERT_EQ(scene.levels[0].symbols.size(), 4u);
    const SceneSymbol &first = symbol(scene.levels[0], "a ..");
    EXPECT_EQ(first.pins.size(), 2u);
    EXPECT_EQ(first.reference, "3 cells");
    EXPECT_TRUE(first.drawing.has_value());
    EXPECT_EQ(symbol(scene.levels[0], "d ..").reference, "2 BUF");

    // Something new on a wire inside it: a group like any other.
    design.place(design.top, design.buf, "tap", {{"A", "n1"}, {"Z", "n7"}});
    EXPECT_FALSE(buffer_chain(design.root, design.logic, {a, b, c}));
    contents.add_all(design.root);
    scene = design.scene(contents);
    EXPECT_GT(symbol(scene.levels[0], "a ..").pins.size(), 2u);
}

TEST(SchematicCollapse, WhatIsNotAChainStays)
{
    Design design;
    // A ring, a wire that is a port too, and one an `assign` joins.
    design.place(design.top, design.inv, "r0", {{"A", "x0"}, {"Z", "x1"}});
    design.place(design.top, design.inv, "r1", {{"A", "x1"}, {"Z", "x0"}});
    design.port(design.top, "p", SignalDirection::OUTPUT);
    design.place(design.top, design.buf, "p0", {{"A", "y0"}, {"Z", "p"}});
    design.place(design.top, design.buf, "p1", {{"A", "p"}, {"Z", "y1"}});
    design.place(design.top, design.buf, "j0", {{"A", "z0"}, {"Z", "z1"}});
    design.place(design.top, design.buf, "j1", {{"A", "z1"}, {"Z", "z2"}});
    design.root.create_net(NetData{.schematic = design.top, .name = "z", .joined_to = design.net(design.top, "z1")});
    design.place(design.top, design.buf, "self", {{"A", "s"}, {"Z", "s"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    EXPECT_TRUE(contents.groups({}).empty());
    design.scene(contents);
}

TEST(SchematicCollapse, LeavesThePathAndOtherGroupsAlone)
{
    Design design;
    std::vector<InstanceId> cells;
    for (int i = 0; i < 6; ++i)
        cells.push_back(design.place(design.top, design.buf, "u" + std::to_string(i), {{"A", bit("n", i).c_str()}, {"Z", bit("n", i + 1).c_str()}}));
    Contents contents = design.all();
    contents.set_path({{design.root.get_pin_by_name(cells[2], "Z"), {}}});
    contents.group({}, {cells[4], cells[5]});
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{cells[4], cells[5]}, {cells[0], cells[1]}}));
    design.scene(contents);
}

TEST(SchematicCollapse, ARegistersPinsNameTheirBits)
{
    Design design;
    for (int i = 0; i < 3; ++i)
        design.flop(bit("r", i), bit("d", i), bit("q", i));
    design.place(design.top, design.buf, "u1", {{"A", "x"}, {"Z", "d[1]"}});
    design.place(design.top, design.inv, "u2", {{"A", "y"}, {"Z", "d[2]"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    const auto labels = [&]
    {
        const Scene scene = design.scene(contents);
        std::vector<std::string> found;
        for (const ScenePin &pin : symbol(scene.levels[0], "r[2:0]").pins)
            if (pin.name == "D")
                found.push_back(pin_label(pin));
        std::ranges::sort(found);
        return found;
    };
    EXPECT_EQ(labels(), (std::vector<std::string>{"D[0]", "D[1]", "D[2]"}));
    // d[2] has nothing shown at its other end either.
    contents.remove(OccurrenceOf<InstanceId>{design.root.get_instance_by_name(design.top, "u2"), {}});
    EXPECT_EQ(labels(), (std::vector<std::string>{"D x2", "D[1]"}));
}

// Blocks, registers and buffers wired at random: each net is still there once,
// and expanding gives the drawing there was.
TEST(SchematicCollapse, NothingIsLostFromRandomNetlists)
{
    for (unsigned seed = 0; seed < 12; ++seed)
    {
        std::mt19937 random(seed);
        const auto any = [&](int below) { return static_cast<int>(random() % static_cast<unsigned>(below)); };
        const auto net = [&] { return any(4) == 0 ? "n" + std::to_string(any(6)) : bit("b" + std::to_string(any(3)), any(4)); };
        Design design;
        const DesignId block = design.bus_block("BLOCK", 4);
        for (int i = 0; i < 3; ++i)
            design.port(design.top, bit("b0", i), any(2) == 0 ? SignalDirection::INPUT : SignalDirection::OUTPUT);
        std::vector<InstanceId> blocks;
        for (int b = 0; b < 3; ++b)
        {
            blocks.push_back(design.place(design.top, block, "block" + std::to_string(b), {}));
            const std::string in = "b" + std::to_string(any(3)), out = "b" + std::to_string(any(3));
            for (int i = 0; i < 4; ++i)
            {
                design.pin(blocks.back(), bit("a", i), any(6) == 0 ? net() : bit(in, i));
                design.pin(blocks.back(), bit("z", i), any(6) == 0 ? net() : bit(out, i));
            }
        }
        for (int i = 0; i < 6; ++i)
            design.flop("r" + std::to_string(i / 4) + "_" + std::to_string(i % 4) + "_", net(), net(), any(5) == 0 ? "ck2" : "ck");
        for (int i = 0; i < 6; ++i)
            design.place(design.top, any(3) == 0 ? design.inv : design.buf, "u" + std::to_string(i), {{"A", net().c_str()}, {"Z", net().c_str()}});

        Contents contents = design.all();
        const Scene before = design.scene(contents);
        collapse(design.root, design.logic, contents);
        const Scene scene = design.scene(contents);
        std::set<NetId> seen;
        for (const SceneNet &each : scene.levels[0].nets)
            for (const NetId id : each.nets)
                EXPECT_TRUE(seen.insert(id).second) << "seed " << seed;
        std::size_t shown = 0;
        for (const SceneSymbol &each : scene.levels[0].symbols)
            shown += std::max({each.members.size(), each.ports.size(), std::size_t{1}});
        EXPECT_EQ(shown, contents.size()) << "seed " << seed;
        contents.ungroup_all();
        EXPECT_TRUE(design.scene(contents) == before) << "seed " << seed;
    }
}
