#include "../collapse.hpp"

#include "../bit_names.hpp"
#include "../pick.hpp"
#include "../routes.hpp"
#include "../scene.hpp"
#include "../svg.hpp"
#include "layout_checks.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <optional>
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
            logic["DFF"] = logic["DFF_BIG"] = {.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"RN"}, .sets = {}, .resets = {"RN"}};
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

        // Every pin is on a net that has its bits in its order, and all nets
        // with a signal are joined, by taps that have it on both sides.
        void check_bits(const SceneLevel &level) const
        {
            std::map<std::pair<std::uint32_t, int>, std::uint32_t> net_at[2]; // by side, node and row
            for (std::uint32_t n = 0; n < level.nets.size(); ++n)
                for (const GridPin &at : level.graph.nets[n].pins)
                    EXPECT_TRUE(net_at[at.side == Side::RIGHT].emplace(std::pair(at.node, at.row), n).second);
            const auto bits_of = [&](std::uint32_t net) { return level.nets[net].bits.empty() ? std::vector{level.nets[net].net} : level.nets[net].bits; };
            std::map<std::pair<std::uint32_t, NetId>, std::pair<std::uint32_t, NetId>> parent;
            const auto find = [&](std::pair<std::uint32_t, NetId> at)
            {
                while (parent.contains(at) && parent.at(at) != at)
                    at = parent.at(at);
                return at;
            };
            for (std::uint32_t node = 0; node < level.symbols.size(); ++node)
            {
                const SceneSymbol &symbol = level.symbols[node];
                const auto on = [&](const ScenePin &pin) -> std::optional<std::uint32_t>
                {
                    const auto it = net_at[pin.side == Side::RIGHT].find({node, pin.row});
                    return it == net_at[pin.side == Side::RIGHT].end() ? std::nullopt : std::optional(it->second);
                };
                if (symbol.kind == SymbolKind::BUS_TAP)
                {
                    ASSERT_GE(symbol.pins.size(), 2u);
                    const std::optional<std::uint32_t> bus = on(symbol.pins.front());
                    ASSERT_TRUE(bus.has_value());
                    for (std::size_t i = 1; i < symbol.pins.size(); ++i)
                    {
                        EXPECT_FALSE(symbol.pins[i].name.empty());
                        const std::optional<std::uint32_t> part = on(symbol.pins[i]);
                        ASSERT_TRUE(part.has_value());
                        for (const NetId bit : bits_of(*part))
                        {
                            EXPECT_TRUE(std::ranges::contains(bits_of(*bus), bit)) << symbol.pins[i].name;
                            parent[find({*part, bit})] = find({*bus, bit});
                        }
                    }
                    continue;
                }
                for (const ScenePin &pin : symbol.pins)
                {
                    const std::optional<std::uint32_t> net = on(pin);
                    if (!net)
                        continue;
                    std::vector<NetId> nets;
                    if (!symbol.ports.empty())
                        for (const PortId port : symbol.ports)
                            nets.push_back(root.get_port(port)->net);
                    else if (!pin.bits.empty())
                        for (const PinId bit : pin.bits)
                            nets.push_back(root.get_pin(bit)->net);
                    else
                        continue;
                    const std::vector<NetId> bits = bits_of(*net);
                    ASSERT_TRUE(bits.size() == 1 || bits.size() == nets.size());
                    for (std::size_t i = 0; i < nets.size(); ++i)
                        EXPECT_TRUE(std::ranges::contains(joined_nets(root, nets[i]), bits[bits.size() == 1 ? 0 : i])) << symbol.name << "/" << pin_label(pin);
                }
            }
            std::map<NetId, std::pair<std::uint32_t, NetId>> whole;
            for (std::uint32_t n = 0; n < level.nets.size(); ++n)
                for (const NetId bit : bits_of(n))
                    EXPECT_EQ(whole.emplace(bit, find({n, bit})).first->second, find({n, bit})) << root.get_net(bit)->name << " is in pieces";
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
            {
                check_layout(level.graph, level.layout);
                check_bits(level);
            }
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
    EXPECT_EQ(range_name({"d_0_", "d_3_"}), "d[3,0]");
    EXPECT_EQ(range_name({"d[0]$_DFF_P_", "d[1]$_DFF_P_"}), "d[1:0]");
    EXPECT_EQ(range_name({"d[0]", "e[1]"}), "d[0] ..");
    EXPECT_EQ(range_name({"d[0]", "e"}), "d[0] ..");
}

TEST(SchematicBitNames, BitsInTheirOrder)
{
    EXPECT_EQ(bits_name({}), "");
    EXPECT_EQ(bits_name({"clk"}), "clk");
    EXPECT_EQ(bits_name({"d_reg_3_"}), "d_reg_3_");
    EXPECT_EQ(bits_name({"d[2]", "d[1]", "d[0]"}), "d[2:0]");
    EXPECT_EQ(bits_name({"d[0]", "d[1]", "d[2]"}), "d[0:2]");
    EXPECT_EQ(bits_name({"d[3]", "d[1]", "d[2]", "d[0]"}), "d[3,1:2,0]");
    EXPECT_EQ(bits_name({"d[1]", "d[1]", "d[0]"}), "d[1,1:0]");
    EXPECT_EQ(bits_name({"a[1]", "a[0]", "b[7]", "b[6]", "en"}), "a[1:0],b[7:6],en");
    EXPECT_EQ(bits_name({"n1", "n2", "n3", "n4"}), "n1,n2,n3,n4");
    EXPECT_EQ(bits_name({"n1", "n2", "n3", "n4", "n5"}), "n1,n2,n3,n4 ..");
    EXPECT_EQ(bits_name({"d[9]", "d[7]", "d[5]", "d[3]", "d[1]"}), "d[9,7,5,3 ..]");
    EXPECT_EQ(bits_name({"x", "y", "z", "d[3]", "d[1]"}), "x,y,z,d[3 ..]");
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

namespace
{
    // Each tap: its bus, and what leaves it (>) or makes it (<), from the top.
    using Taps = std::vector<std::pair<std::string, std::vector<std::string>>>;
    Taps taps(const SceneLevel &level)
    {
        Taps found;
        for (std::uint32_t node = 0; node < level.symbols.size(); ++node)
            if (const SceneSymbol &tap = level.symbols[node]; tap.kind == SymbolKind::BUS_TAP)
            {
                const GridPin bus{node, tap.pins.front().side, tap.pins.front().row};
                for (std::size_t n = 0; n < level.nets.size(); ++n)
                    if (std::ranges::contains(level.graph.nets[n].pins, bus))
                        found.push_back({level.nets[n].name, {}});
                for (std::size_t i = 1; i < tap.pins.size(); ++i)
                    found.back().second.push_back((tap.pins[i].side == Side::RIGHT ? ">" : "<") + tap.pins[i].name);
            }
        return found;
    }

    // addr[first:last] from a port to pins of blocks: those on `to` of one
    // block, and the others on a buffer each.
    struct Address : Design
    {
        Address(int msb, int lsb)
        {
            root.create_port_bus(PortBusData{.schematic = top, .name = "addr", .msb = msb, .lsb = lsb});
            for (int i = std::min(msb, lsb); i <= std::max(msb, lsb); ++i)
                port(top, bit("addr", i), SignalDirection::INPUT);
        }
        // A block with the input bus A, and A's bit i on addr[bit_of(i)].
        InstanceId block(const std::string &name, int msb, int lsb, const std::function<int(int)> &bit_of)
        {
            const auto [design, schematic] = module(name + "_type");
            root.create_port_bus(PortBusData{.schematic = schematic, .name = "A", .msb = msb, .lsb = lsb});
            const InstanceId instance = place(top, design, name, {});
            for (int i = std::min(msb, lsb); i <= std::max(msb, lsb); ++i)
            {
                port(schematic, bit("A", i), SignalDirection::INPUT);
                pin(instance, bit("A", i), bit("addr", bit_of(i)));
            }
            return instance;
        }
        Taps collapsed() const
        {
            Contents contents = all();
            collapse(root, logic, contents);
            return taps(scene(contents).levels[0]);
        }
    };
}

// The whole bus, with a branch for the odd bit.
TEST(SchematicCollapse, AnOddBitBranchesOff)
{
    Address design(0, 15);
    design.block("ram", 0, 14, [](int i) { return i; });
    design.place(design.top, design.buf, "u", {{"A", "addr[15]"}, {"Z", "n"}});
    EXPECT_EQ(design.collapsed(), (Taps{{"addr[0:15]", {">addr[0:14]", ">addr[15]"}}}));

    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    const Scene scene = design.scene(contents);
    const SceneLevel &level = scene.levels[0];
    EXPECT_EQ(symbol(level, "addr[0:15]").ports.size(), 16u);
    EXPECT_EQ(symbol(level, "ram").pins.size(), 1u);
    EXPECT_EQ(symbol(level, "ram").pins[0].name, "A[0:14]");
    EXPECT_EQ(net_of(level, "addr[0:14]").bits.size(), 15u);
    EXPECT_TRUE(net_of(level, "addr[15]").bits.empty());
    const std::string drawn = svg(scene);
    EXPECT_NE(drawn.find(">addr[0:14]<"), std::string::npos);
    EXPECT_NE(drawn.find(">addr[15]<"), std::string::npos);
}

TEST(SchematicCollapse, ABranchSaysTheOrderOfItsBits)
{
    {
        Address design(15, 0);
        design.block("low", 7, 0, [](int i) { return i; });
        design.block("high", 7, 0, [](int i) { return i + 8; });
        EXPECT_EQ(design.collapsed(), (Taps{{"addr[15:0]", {">addr[15:8]", ">addr[7:0]"}}}));
    }
    {
        Address design(7, 0);
        design.block("straight", 7, 0, [](int i) { return i; });
        EXPECT_EQ(design.collapsed(), Taps{});
        design.block("reversed", 7, 0, [](int i) { return 7 - i; });
        EXPECT_EQ(design.collapsed(), (Taps{{"addr[7:0]", {">addr[0:7]"}}}));
        design.block("shuffled", 3, 0, [](int i) { return std::array{6, 3, 2, 5}[static_cast<std::size_t>(i)]; });
        EXPECT_EQ(design.collapsed(), (Taps{{"addr[7:0]", {">addr[5,2:3,6]", ">addr[0:7]"}}}));
    }
    {
        // Left is left on both, as Verilog connects them: no bit changes place,
        // but their numbers do.
        Address design(0, 3);
        design.block("down", 3, 0, [](int i) { return 3 - i; });
        EXPECT_EQ(design.collapsed(), Taps{});
        design.block("same_numbers", 3, 0, [](int i) { return i; });
        EXPECT_EQ(design.collapsed(), (Taps{{"addr[0:3]", {">addr[3:0]"}}}));
    }
}

// A pin that has its bits from two buses, a single net twice, and one bit that
// nothing shown drives.
TEST(SchematicCollapse, ABusMadeOfSeveral)
{
    Address design(3, 0);
    for (const char *name : {"x[0]", "x[1]", "en"})
        design.port(design.top, name, SignalDirection::INPUT);
    const InstanceId sink = design.place(design.top, design.bus_block("SINK", 8), "sink", {});
    const char *const on[] = {"addr[2]", "addr[3]", "x[0]", "x[1]", "en", "en", "dark", "addr[0]"};
    for (int i = 0; i < 8; ++i)
        design.pin(sink, bit("a", i), on[i]);
    EXPECT_EQ(design.collapsed(), (Taps{{"addr[3:0]", {">addr[0,3:2]"}}, {"addr[0],dark,en,en ..", {"<a[7,1:0]=addr[0,3:2]", "<a[5:4]", "<a[3:2]=x[1:0]"}}}));
}

// A single wire that two buses take goes to each, not through one to the other.
TEST(SchematicCollapse, ASingleWireInTwoBusesIsDrawnOnce)
{
    Design design;
    const DesignId block = design.bus_block("SINK", 3);
    const InstanceId a = design.place(design.top, block, "a", {}), b = design.place(design.top, block, "b", {});
    for (int i = 0; i < 3; ++i)
    {
        design.pin(a, bit("a", i), bit("m", i));
        design.pin(b, bit("a", i), i == 1 ? "m[1]" : bit("k", i));
    }
    design.place(design.top, design.buf, "u", {{"A", "x"}, {"Z", "m[1]"}});
    Contents contents = design.all();
    collapse(design.root, {}, contents);
    EXPECT_EQ(taps(design.scene(contents).levels[0]), (Taps{{"m[2:0]", {"<m[1]"}}, {"k[2],m[1],k[0]", {"<m[1]"}}}));
}

TEST(SchematicCollapse, ABusOnlyLoadsShowIsWhole)
{
    Design design;
    const InstanceId a = design.place(design.top, design.bus_block("WIDE", 4), "a", {});
    const InstanceId b = design.place(design.top, design.bus_block("NARROW", 2), "b", {});
    for (int i = 0; i < 4; ++i)
        design.pin(a, bit("a", i), bit("m", i));
    for (int i = 0; i < 2; ++i)
        design.pin(b, bit("a", i), bit("m", i));
    Contents contents = design.all();
    collapse(design.root, {}, contents);
    const Scene scene = design.scene(contents);
    EXPECT_EQ(taps(scene.levels[0]), (Taps{{"m[3:0]", {">m[1:0]"}}}));
}

TEST(SchematicCollapse, ATapIsPickedAsItsNets)
{
    Address design(0, 15);
    design.block("ram", 0, 14, [](int i) { return i; });
    design.place(design.top, design.buf, "u", {{"A", "addr[15]"}, {"Z", "n"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    const Scene scene = design.scene(contents);
    const SceneLevel &level = scene.levels[0];
    const std::size_t node = static_cast<std::size_t>(std::ranges::find(level.symbols, SymbolKind::BUS_TAP, &SceneSymbol::kind) - level.symbols.begin());
    const GridPoint at = level.layout.nodes[node];
    const int bus_y = at.y + kRowPitch * level.symbols[node].pins[0].row;
    const auto all = [](SchematicLayer) { return true; };
    const auto net_name = [&](double x, double y) -> std::string
    {
        const std::optional<SceneItem> item = item_at(scene, x, y, 0.1, all);
        return item && item->kind == SceneItem::Kind::NET ? level.nets[item->index].name : "";
    };
    EXPECT_EQ(net_name(at.x + 0.5, bus_y), "addr[0:15]");
    EXPECT_EQ(net_name(at.x + 4, bus_y - 2), "addr[0:14]");
    EXPECT_EQ(net_name(at.x + 4, bus_y + 2), "addr[15]");
    EXPECT_EQ(net_name(at.x + 4, bus_y), "");
    for (const SceneItem &item : items_in(scene, -5, -5, level.layout.width + 5, level.layout.height + 5, all))
        EXPECT_FALSE(item.kind == SceneItem::Kind::SYMBOL && item.index == node);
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
    // The bus is whole, and the bit parts from it.
    EXPECT_EQ(net_of(level, "m[3:0]").bits.size(), 4u);
    EXPECT_TRUE(net_of(level, "m[2]").bits.empty());
    EXPECT_EQ(symbol(level, "b").pins.size(), 2u);
    EXPECT_EQ(taps(level), (Taps{{"m[3:0]", {">m[2]"}}}));
}

TEST(SchematicCollapse, ANetOnTwoBitsIsInTheBusTwice)
{
    Design design;
    const InstanceId a = design.place(design.top, design.bus_block("BLOCK", 3), "a", {});
    design.pin(a, "a[0]", "n");
    design.pin(a, "a[1]", "n");
    design.pin(a, "a[2]", "m");
    Contents contents = design.all();
    collapse(design.root, {}, contents);
    EXPECT_EQ(symbol(design.scene(contents).levels[0], "a").pins.size(), 1u);
    EXPECT_EQ(net_of(design.scene(contents).levels[0], "m,n,n").nets.size(), 2u);
    // On all bits it is one wire.
    design.pin(design.place(design.top, design.bus_block("ALL", 2), "b", {}), "a[0]", "n");
    design.pin(design.root.get_instance_by_name(design.top, "b"), "a[1]", "n");
    contents = design.all();
    collapse(design.root, {}, contents);
    EXPECT_TRUE(net_of(design.scene(contents).levels[0], "n").bits.empty());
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
    EXPECT_EQ(net_of(scene.levels[0], "m[3:2,0]").bits.size(), 3u);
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
    // The other block is closed: its bus is made of the single wires.
    EXPECT_EQ(symbol(scene.levels[0], "b").pins.size(), 2u);
    EXPECT_EQ(taps(scene.levels[0]), (Taps{{"d[3:0]", {">d[3]", ">d[2]", ">d[1]", ">d[0]"}}, {"m[3:0]", {"<m[3]", "<m[2]", "<m[1]", "<m[0]"}}}));
}

TEST(SchematicCollapse, TheRegistersOfABus)
{
    Design design;
    for (int i = 0; i < 4; ++i)
        design.flop("r_reg" + (i % 2 ? "[" + std::to_string(i) + "]" : "_" + std::to_string(i) + "_"), bit("d", i), bit("q", i), "ck", "rst", i == 3);
    design.flop("lone", "x", "y");
    for (int i = 0; i < 4; ++i)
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
    EXPECT_EQ(pin_label(*d), "D[3:0]");
    EXPECT_EQ(std::ranges::count(bits.pins, "D", &ScenePin::name), 1);
    EXPECT_EQ(symbol(scene.levels[0], "d[3:0]").ports.size(), 4u);
}

namespace
{
    // Eight bits, with their clocks, sets and resets each from two drivers.
    struct Register : Design
    {
        DesignId with_set = cell("DFFS", {"D", "CK", "RN", "SN"});

        Register()
        {
            logic["DFFS"] = {.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"RN", "SN"}, .sets = {"SN"}, .resets = {"RN"}};
            for (const char *name : {"ck0", "ck1", "rst0", "rst1", "set0", "set1"})
                port(top, name, SignalDirection::INPUT);
            for (int i = 0; i < 8; ++i)
                place(top, with_set, bit("r", i),
                      {{"D", bit("d", i).c_str()}, {"CK", i < 4 ? "ck0" : "ck1"}, {"RN", i % 2 ? "rst1" : "rst0"}, {"SN", i % 4 < 2 ? "set0" : "set1"}, {"Z", bit("q", i).c_str()}});
        }
        std::vector<std::size_t> sizes(const RegisterSplit &split) const
        {
            Contents contents = all();
            collapse(root, logic, contents, {.split = split});
            scene(contents);
            std::vector<std::size_t> found;
            for (const std::set<InstanceId> &group : contents.groups({}))
                found.push_back(group.size());
            return found;
        }
    };
    using Sizes = std::vector<std::size_t>;
}

TEST(SchematicCollapse, EachNetThatKeepsARegistersBitsApart)
{
    const Register design;
    EXPECT_EQ(design.sizes({}), Sizes{8});
    EXPECT_EQ(design.sizes({.clock = true}), (Sizes{4, 4}));
    EXPECT_EQ(design.sizes({.set = true}), (Sizes{4, 4}));
    EXPECT_EQ(design.sizes({.reset = true}), (Sizes{4, 4}));
    EXPECT_EQ(design.sizes({.clock = true, .set = true}), (Sizes{2, 2, 2, 2}));
    EXPECT_EQ(design.sizes({.clock = true, .set = true, .reset = true}), Sizes{});
}

TEST(SchematicCollapse, TheNamesOfOneNetDontKeepARegistersBitsApart)
{
    Design design;
    design.root.create_net(NetData{.schematic = design.top, .name = "ck1", .joined_to = design.net(design.top, "ck0")});
    for (int i = 0; i < 4; ++i)
        design.flop(bit("r", i), bit("d", i), bit("q", i), i < 2 ? "ck0" : "ck1");
    Contents contents = design.all();
    collapse(design.root, design.logic, contents, {.split = {.clock = true}});
    ASSERT_EQ(contents.groups({}).size(), 1u);
    EXPECT_EQ(contents.groups({})[0].size(), 4u);
}

// Nothing says that there is one clock where there are two.
TEST(SchematicCollapse, ARegisterHasAPinForEachClockNamedByItsBits)
{
    const Register design;
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    const Scene scene = design.scene(contents);
    const SceneSymbol &bits = symbol(scene.levels[0], "r[7:0]");
    std::vector<std::string> labels;
    for (const ScenePin &pin : bits.pins)
        labels.push_back(pin_label(pin));
    std::ranges::sort(labels);
    EXPECT_EQ(labels, (std::vector<std::string>{"CK[3:0]", "CK[7:4]", "D[7:0]", "RN[6,4,2,0]", "RN[7,5,3,1]", "SN[5:4,1:0]", "SN[7:6,3:2]", "Z[7:0]"}));
    ASSERT_TRUE(bits.drawing.has_value());
}

// A register whose bits are set or reset to a value has cells of both kinds.
TEST(SchematicCollapse, BitsWithASetAndBitsWithAResetAreMarkedAsARegister)
{
    Design design;
    const DesignId sets = design.cell("DFFS", {"D", "CK", "SN"});
    design.logic["DFFS"] = {.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"SN"}, .sets = {"SN"}, .resets = {}};
    design.flop("r[0]", "d0", "q0");
    design.place(design.top, sets, "r[1]", {{"D", "d1"}, {"CK", "ck"}, {"SN", "rst"}, {"Z", "q1"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    EXPECT_TRUE(symbol(design.scene(contents).levels[0], "r[1:0]").drawing.has_value());
    // The same pin acting when 1 in one and when 0 in the other can't be marked.
    design.logic["DFFS"] = {.kind = CellLogic::Kind::FLOP, .clock = "CK", .active_low = {"CK"}, .sets = {}, .resets = {}};
    EXPECT_FALSE(symbol(design.scene(contents).levels[0], "r[1:0]").drawing.has_value());
}

TEST(SchematicCollapse, AChainOfBuffersIsOne)
{
    Design design;
    design.port(design.top, "in", SignalDirection::INPUT);
    const InstanceId a = design.place(design.top, design.buf, "a", {{"A", "in"}, {"Z", "n1"}});
    const InstanceId b = design.place(design.top, design.inv, "b", {{"A", "n1"}, {"Z", "n2"}});
    const InstanceId c = design.place(design.top, design.inv, "c", {{"A", "n2"}, {"Z", "n3"}});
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
    EXPECT_FALSE(chain->inverts);
    EXPECT_TRUE(buffer_chain(design.root, design.logic, {a, b})->inverts);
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

// With an odd number of inverters one is drawn, so that the inversion shows.
TEST(SchematicCollapse, AChainHidesAnEvenNumberOfInverters)
{
    const auto collapsed = [](const std::string &kinds)
    {
        Design design;
        std::map<InstanceId, char> letter;
        for (std::size_t i = 0; i < kinds.size(); ++i)
            letter[design.place(design.top, kinds[i] == 'i' ? design.inv : design.buf, "u" + std::to_string(i),
                                {{"A", ("n" + std::to_string(i)).c_str()}, {"Z", ("n" + std::to_string(i + 1)).c_str()}})] = static_cast<char>('0' + i);
        Contents contents = design.all();
        collapse(design.root, design.logic, contents);
        design.scene(contents);
        std::vector<std::string> found;
        for (const std::set<InstanceId> &group : contents.groups({}))
        {
            found.emplace_back();
            for (const InstanceId cell : group)
                found.back() += letter.at(cell);
            EXPECT_FALSE(buffer_chain(design.root, design.logic, {group.begin(), group.end()})->inverts) << kinds;
        }
        return found;
    };
    using Groups = std::vector<std::string>;
    EXPECT_EQ(collapsed("ii"), Groups{"01"});
    EXPECT_EQ(collapsed("bi"), Groups{});
    EXPECT_EQ(collapsed("iii"), Groups{"01"});
    EXPECT_EQ(collapsed("ibb"), Groups{"12"});
    EXPECT_EQ(collapsed("bbi"), Groups{"01"});
    EXPECT_EQ(collapsed("bbibb"), (Groups{"01", "34"}));
    EXPECT_EQ(collapsed("ibibib"), Groups{"12345"});
    EXPECT_EQ(collapsed("bibibi"), Groups{"01234"});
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

TEST(SchematicCollapse, LeavesThePathsRegistersAndOtherGroupsAlone)
{
    Design design;
    std::vector<InstanceId> cells;
    for (int i = 0; i < 4; ++i)
        cells.push_back(design.place(design.top, design.buf, "u" + std::to_string(i), {{"A", bit("n", i).c_str()}, {"Z", bit("n", i + 1).c_str()}}));
    std::vector<InstanceId> flops;
    for (int i = 0; i < 3; ++i)
        flops.push_back(design.flop(bit("r", i), bit("d", i), bit("q", i)));
    Contents contents = design.all();
    contents.set_path({{design.root.get_pin_by_name(flops[1], "Z"), {}}});
    contents.group({}, {cells[2], cells[3]});
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{cells[2], cells[3]}, {cells[0], cells[1]}, {flops[0], flops[2]}}));
    design.scene(contents);
}

// The path runs on through a chain of its buffers in one row.
TEST(SchematicCollapse, ThePathsBuffersAreOneOnThePath)
{
    Design design;
    const InstanceId from = design.flop("from", "d", "n0");
    std::vector<InstanceId> cells;
    for (int i = 0; i < 4; ++i)
        cells.push_back(design.place(design.top, design.buf, "u" + std::to_string(i), {{"A", ("n" + std::to_string(i)).c_str()}, {"Z", ("n" + std::to_string(i + 1)).c_str()}}));
    const InstanceId to = design.flop("to", "n4", "q");
    const auto pin = [&](InstanceId cell, const char *name) { return OccurrenceOf<PinId>{design.root.get_pin_by_name(cell, name), {}}; };
    std::vector<OccurrenceOf<PinId>> path{pin(from, "Z")};
    for (const InstanceId cell : cells)
        path.insert(path.end(), {pin(cell, "A"), pin(cell, "Z")});
    path.push_back(pin(to, "D"));
    Contents contents = design.all();
    contents.set_path(path);
    collapse(design.root, design.logic, contents);
    ASSERT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{cells.begin(), cells.end()}}));

    const Scene scene = design.scene(contents);
    const SceneLevel &level = scene.levels[0];
    EXPECT_TRUE(symbol(level, "u0 ..").is_chain);
    EXPECT_EQ(level.graph.spine.size(), 3u);
    for (const char *const name : {"n0", "n4"})
    {
        ASSERT_EQ(net_of(level, name).on_path.size(), 1u) << name;
        EXPECT_EQ(net_of(level, name).on_path[0].a.y, net_of(level, "n0").on_path[0].a.y) << "in one row";
    }

    // A path that starts or ends at a buffer keeps that one.
    contents = design.all();
    contents.set_path({pin(cells[0], "Z"), pin(cells[1], "A"), pin(cells[1], "Z"), pin(cells[2], "A"), pin(cells[2], "Z"), pin(cells[3], "A")});
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{cells[1], cells[2]}}));
    design.scene(contents);

    // Nor do the buffers before it join those on it.
    contents = design.all();
    contents.set_path({pin(cells[2], "A"), pin(cells[2], "Z"), pin(cells[3], "A"), pin(cells[3], "Z"), pin(to, "D")});
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{cells[2], cells[3]}, {cells[0], cells[1]}}));
    EXPECT_EQ(design.scene(contents).levels[0].graph.spine.size(), 2u);
}

// One pin, and what drives which bit of it.
TEST(SchematicCollapse, ARegisterHasOneBusPin)
{
    Design design;
    for (int i = 0; i < 3; ++i)
        design.flop(bit("r", i), bit("d", i), bit("q", i));
    design.place(design.top, design.buf, "u1", {{"A", "x"}, {"Z", "d[1]"}});
    design.place(design.top, design.inv, "u2", {{"A", "y"}, {"Z", "d[2]"}});
    Contents contents = design.all();
    collapse(design.root, design.logic, contents);
    const auto shown = [&]
    {
        const Scene scene = design.scene(contents);
        const SceneSymbol &bits = symbol(scene.levels[0], "r[2:0]");
        EXPECT_EQ(std::ranges::count(bits.pins, "D", &ScenePin::name), 1);
        EXPECT_EQ(pin_label(*std::ranges::find(bits.pins, "D", &ScenePin::name)), "D[2:0]");
        return taps(scene.levels[0]);
    };
    EXPECT_EQ(shown(), (Taps{{"d[2:0]", {"<d[2]", "<d[1]"}}}));
    contents.remove(OccurrenceOf<InstanceId>{design.root.get_instance_by_name(design.top, "u2"), {}});
    EXPECT_EQ(shown(), (Taps{{"d[2:0]", {"<d[1]"}}}));
    contents.remove(OccurrenceOf<InstanceId>{design.root.get_instance_by_name(design.top, "u1"), {}});
    EXPECT_EQ(shown(), Taps{});

    // Nets without numbers, or with others, are named by the register's bits.
    for (int i = 0; i < 2; ++i)
        design.flop(bit("s", i), i == 0 ? "left" : "d[0]", bit("p", i));
    design.place(design.top, design.buf, "u3", {{"A", "z"}, {"Z", "left"}});
    design.place(design.top, design.buf, "u4", {{"A", "w"}, {"Z", "d[0]"}});
    contents = design.all();
    for (const char *name : {"r[0]", "r[1]", "r[2]"})
        contents.remove(OccurrenceOf<InstanceId>{design.root.get_instance_by_name(design.top, name), {}});
    collapse(design.root, design.logic, contents);
    EXPECT_EQ(taps(design.scene(contents).levels[0]), (Taps{{"d[0],left", {"<D[1]=d[0]", "<D[0]"}}}));
}

// Blocks, registers and buffers wired at random: each net is still there, in
// one piece, and expanding gives the drawing there was.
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
                seen.insert(id);
        // But for those that nothing shown drives, or within one symbol.
        std::map<InstanceId, std::size_t> symbol_of;
        for (std::size_t i = 0; i < scene.levels[0].symbols.size(); ++i)
            for (const InstanceId member : scene.levels[0].symbols[i].members)
                symbol_of.emplace(member, i);
        for (std::size_t n = 0; n < before.levels[0].nets.size(); ++n)
        {
            const SceneNet &each = before.levels[0].nets[n];
            std::set<std::size_t> symbols;
            for (const PinId pin : design.root.get_net_pins(each.net))
            {
                const InstanceId instance = design.root.get_pin(pin)->instance;
                symbols.insert(symbol_of.contains(instance) ? symbol_of.at(instance) : scene.levels[0].symbols.size() + instance.index);
            }
            const bool driven = std::ranges::any_of(before.levels[0].graph.nets[n].pins, [](const GridPin &pin) { return pin.side == Side::RIGHT; });
            EXPECT_TRUE(!driven || symbols.size() < 2 || seen.contains(each.net)) << "seed " << seed << " lacks " << each.name;
        }
        std::size_t shown = 0;
        for (const SceneSymbol &each : scene.levels[0].symbols)
            shown += each.kind == SymbolKind::BUS_TAP ? 0 : std::max({each.members.size(), each.ports.size(), std::size_t{1}});
        EXPECT_EQ(shown, contents.size()) << "seed " << seed;
        contents.ungroup_all();
        EXPECT_TRUE(design.scene(contents) == before) << "seed " << seed;
    }
}
