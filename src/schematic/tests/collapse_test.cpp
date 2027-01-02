#include "../collapse.hpp"

#include "../bit_names.hpp"
#include "flat_connectivity.hpp"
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
                // A tree's outputs may have a signal in common.
                std::map<NetId, std::uint32_t> of_tree;
                for (const ScenePin &pin : symbol.pins)
                {
                    const std::optional<std::uint32_t> net = on(pin);
                    if (!net)
                        continue;
                    if (symbol.is_tree && pin.side == Side::RIGHT)
                        for (const NetId bit : bits_of(*net))
                            if (const auto [it, added] = of_tree.emplace(bit, *net); !added)
                                parent[find({*net, bit})] = find({it->second, bit});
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

namespace
{
    constexpr CollapseOptions kTrees{.buses = false, .registers = false, .buffers = false, .trees = true};

    // Buffers by name, `i…` an inverter, and the loads of a clock.
    struct ClockTree : Design
    {
        DesignId gate = cell("GATE", {"CK", "EN"});
        std::map<std::string, InstanceId> at;

        ClockTree()
        {
            port(top, "clk", SignalDirection::INPUT);
            logic["GATE"] = {.kind = CellLogic::Kind::CLOCK_GATE, .output = "Z", .clock = "CK"};
        }
        void add(const std::string &name, const std::string &from, const std::string &to)
        {
            at[name] = place(top, name.starts_with("i") ? inv : buf, name, {{"A", from.c_str()}, {"Z", to.c_str()}});
        }
        void clocked(const std::string &name, const std::string &clock, bool is_strong = false)
        {
            at[name] = flop(name, name + "_d", name + "_q", clock.c_str(), "rst", is_strong);
        }
        void gated(const std::string &name, const std::string &from, const std::string &to)
        {
            at[name] = place(top, gate, name, {{"CK", from.c_str()}, {"EN", "en"}, {"Z", to.c_str()}});
        }
        // Each group's names, in order.
        std::set<std::string> groups(const Contents &contents) const
        {
            std::set<std::string> found;
            for (const std::set<InstanceId> &group : contents.groups({}))
            {
                std::set<std::string> names;
                for (const InstanceId cell : group)
                    names.insert(root.get_instance(cell)->name);
                std::string text;
                for (const std::string &name : names)
                    text += (text.empty() ? "" : " ") + name;
                found.insert(text);
            }
            return found;
        }
        const SceneSymbol &of(const Scene &scene, const std::string &cell) const
        {
            static const SceneSymbol none;
            for (const SceneSymbol &symbol : scene.levels[0].symbols)
                if (symbol.instance == at.at(cell) || std::ranges::contains(symbol.members, at.at(cell)))
                    return symbol;
            ADD_FAILURE() << "no symbol of " << cell;
            return none;
        }
        // From one cell's symbol to another's: how many nets the wire is.
        std::size_t wire(const Scene &scene, const std::string &from, const std::string &to) const
        {
            const SceneLevel &level = scene.levels[0];
            const auto node = [&](const std::string &cell) { return static_cast<std::uint32_t>(&of(scene, cell) - level.symbols.data()); };
            const std::uint32_t a = node(from), b = node(to);
            std::size_t found = 0, wires = 0;
            for (std::size_t n = 0; n < level.nets.size(); ++n)
            {
                const auto has = [&](std::uint32_t at, Side side) { return std::ranges::any_of(level.graph.nets[n].pins, [&](const GridPin &pin) { return pin.node == at && pin.side == side; }); };
                if (!has(a, Side::RIGHT) || !has(b, Side::LEFT))
                    continue;
                found = std::max<std::size_t>(1, level.nets[n].bits.size());
                ++wires;
            }
            EXPECT_LE(wires, 1u) << from << " to " << to;
            return found;
        }
    };
}

TEST(SchematicTrees, ATreeIsOneBufferWithAnOutputForEachGroupOfLoads)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    tree.add("b3", "n2", "n3"); // one level deeper
    for (const char *net : {"n1", "n2", "n3"})
        for (int i = 0; i < 3; ++i)
            tree.clocked("r" + std::string(net) + std::to_string(i), net);
    tree.clocked("s1", "n1", true);
    tree.clocked("s2", "n3", true);
    tree.gated("g1", "n3", "gn");
    tree.add("b4", "gn", "g0");
    tree.add("b5", "g0", "g1");
    tree.clocked("t1", "g1");
    Contents contents = tree.all();
    // As show_clock groups them: one net's cells of one Design.
    contents.group({}, {tree.at["rn10"], tree.at["rn11"], tree.at["rn12"]});
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1 b2 b3", "b4 b5", "rn10 rn11 rn12 rn20 rn21 rn22 rn30 rn31 rn32", "s1 s2"}));

    const Scene scene = tree.scene(contents);
    const SceneSymbol &clock = tree.of(scene, "b0");
    EXPECT_TRUE(clock.is_tree);
    EXPECT_EQ(clock.reference, "4 buffers, 2 to 3 levels");
    ASSERT_EQ(clock.pins.size(), 4u); // in, DFF, DFF_BIG, the gate
    EXPECT_EQ(std::ranges::count(clock.pins, Side::RIGHT, &ScenePin::side), 3);
    EXPECT_TRUE(clock.drawing.has_value());
    EXPECT_EQ(tree.wire(scene, "b0", "rn10"), 3u);
    EXPECT_EQ(tree.wire(scene, "b0", "s1"), 2u);
    EXPECT_EQ(tree.wire(scene, "b0", "g1"), 1u);
    EXPECT_EQ(tree.of(scene, "rn10").reference, "9 DFF");
    EXPECT_EQ(std::ranges::count(tree.of(scene, "rn10").pins, "CK", &ScenePin::name), 1);
    // After the gate is a chain, a tree of its own.
    EXPECT_TRUE(tree.of(scene, "b4").is_chain);
    EXPECT_EQ(tree.wire(scene, "b4", "t1"), 1u);
    EXPECT_NE(svg(scene).find(">3 nets<"), std::string::npos);

    // The wire stands for each of its nets, and is no bus.
    const SceneLevel &level = scene.levels[0];
    const auto wire = std::ranges::find_if(level.nets, [](const SceneNet &net) { return net.bits.size() == 3; });
    ASSERT_NE(wire, level.nets.end());
    EXPECT_TRUE(wire->of_tree);
    EXPECT_EQ(net_label(*wire), "3 nets");
    std::set<std::string> names;
    for (const SchematicObject &object : objects_of(scene, {SceneItem::Kind::NET, 0, static_cast<std::uint32_t>(wire - level.nets.begin())}))
        names.insert(tree.root.get_net(std::get<NetId>(object.id))->name);
    EXPECT_EQ(names, (std::set<std::string>{"n1", "n2", "n3"}));

    // Again is the same, and taken apart as well.
    const Contents once = contents;
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_TRUE(contents == once);
    contents.ungroup({tree.at["b2"], {}});
    EXPECT_FALSE(tree.of(tree.scene(contents), "b0").is_tree);
}

TEST(SchematicTrees, LoadsOnTheSameNetsShareAnOutput)
{
    ClockTree tree;
    for (const char *name : {"b0", "b1"})
        tree.add(name, name == std::string("b0") ? "clk" : "n0", name == std::string("b0") ? "n0" : "n1");
    tree.add("b2", "n0", "n2");
    tree.gated("g1", "n1", "x1");
    tree.gated("g2", "n1", "x2");
    tree.gated("g3", "n2", "x3");
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    const Scene scene = tree.scene(contents);
    EXPECT_EQ(tree.of(scene, "b0").pins.size(), 3u);
    for (const char *gate : {"g1", "g2", "g3"})
        EXPECT_EQ(tree.wire(scene, "b0", gate), 1u) << gate;
}

TEST(SchematicTrees, AnOddNumberOfInvertersLeavesOneDrawn)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("i1", "n0", "n1"); // odd: registers
    tree.add("i2", "n0", "n2"); // odd: registers
    tree.add("b3", "n0", "n3"); // even
    tree.add("i4", "n0", "n4");
    tree.add("i5", "n4", "n5"); // even, two levels further
    for (const char *net : {"n1", "n2", "n3", "n5"})
        tree.clocked(std::string("r") + net, net);
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b3 i4 i5", "i1 i2", "rn1 rn2", "rn3 rn5"}));
    const Scene scene = tree.scene(contents);
    EXPECT_EQ(tree.of(scene, "b0").reference, "4 buffers, 1 to 3 levels"); // n0 leads out, to i1 and i2
    EXPECT_EQ(tree.of(scene, "i1").reference, "2 inverters");
    EXPECT_TRUE(tree.of(scene, "i1").is_tree);
    EXPECT_EQ(tree.wire(scene, "b0", "i1"), 1u);
    EXPECT_EQ(tree.wire(scene, "b0", "rn3"), 2u);
    EXPECT_EQ(tree.wire(scene, "i1", "rn1"), 2u);
    EXPECT_EQ(tree.wire(scene, "b0", "rn1"), 0u);
    ASSERT_TRUE(tree.of(scene, "i1").drawing);
    EXPECT_EQ(scene.drawings[*tree.of(scene, "i1").drawing].bubbles.size(), 1u);
    EXPECT_TRUE(scene.drawings[*tree.of(scene, "b0").drawing].bubbles.empty());
}

TEST(SchematicTrees, WithAllBranchesOddTheFirstInverterIsDrawn)
{
    ClockTree tree;
    tree.add("i0", "clk", "n0");
    for (int i = 1; i < 4; ++i)
    {
        const std::string n = std::to_string(i);
        tree.add("b" + n, "n0", "n" + n);
        tree.add("i" + n, "n" + n, "m" + n);
        tree.add("j" + n, "m" + n, "k" + n);
        tree.add("i9" + n, "k" + n, "l" + n);
        tree.clocked("r" + n, "l" + n);
    }
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b1 b2 b3 i1 i2 i3 i91 i92 i93 j1 j2 j3", "r1 r2 r3"}));
    EXPECT_EQ(tree.of(tree.scene(contents), "b1").reference, "12 buffers, 4 levels");
}

// Behind the inverters that are drawn, the buffers of all branches are one.
TEST(SchematicTrees, WhatFollowsSeveralInvertersIsOneTree)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.clocked("even", "n0");
    for (int i = 1; i < 4; ++i)
    {
        const std::string n = std::to_string(i);
        tree.add("b" + n, "n0", "n" + n);
        tree.add("i" + n, "n" + n, "m" + n);
        tree.add("c" + n, "m" + n, "k" + n);
        tree.clocked("r" + n, "k" + n);
    }
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1 b2 b3", "i1 i2 i3", "c1 c2 c3", "r1 r2 r3"}));
    const Scene scene = tree.scene(contents);
    EXPECT_TRUE(tree.of(scene, "c1").is_tree);
    EXPECT_EQ(tree.wire(scene, "b0", "i1"), 3u);
    EXPECT_EQ(tree.wire(scene, "i1", "c1"), 3u);
    EXPECT_EQ(tree.wire(scene, "c1", "r1"), 3u);
    EXPECT_EQ(tree.wire(scene, "b0", "even"), 1u);
}

// An inverter on the clock itself and one in the tree are fed by two symbols.
TEST(SchematicTrees, InvertersBesideAndBehindATreeStayApart)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.clocked("even", "n1");
    tree.add("i1", "clk", "m1");
    tree.add("i2", "clk", "m2");
    tree.add("i3", "n1", "m3");
    tree.add("i4", "n0", "m4");
    for (const char *net : {"m1", "m2", "m3", "m4"})
        tree.clocked(std::string("r") + net, net);
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1", "i1 i2", "i3 i4", "rm1 rm2", "rm3 rm4"}));
    const Scene scene = tree.scene(contents);
    EXPECT_EQ(tree.wire(scene, "b0", "i3"), 2u);
    EXPECT_EQ(tree.wire(scene, "i1", "rm1"), 2u);
    EXPECT_EQ(tree.wire(scene, "i3", "rm3"), 2u);
}

TEST(SchematicTrees, APathThroughATreeStaysOut)
{
    ClockTree tree;
    for (int i = 0; i < 3; ++i)
    {
        const std::string from = i == 0 ? "clk" : "p" + std::to_string(i - 1), n = std::to_string(i);
        tree.add("p" + n, from, "p" + n);
        for (const char *side : {"x", "y"})
        {
            tree.add(side + n, from, side + n + "a");
            tree.add(side + n + "_", side + n + "a", side + n + "b");
            tree.clocked("r" + (side + n), side + n + "b");
        }
    }
    tree.clocked("end", "p2");
    Contents contents = tree.all();
    std::vector<OccurrenceOf<PinId>> path;
    for (const char *cell : {"p0", "p1", "p2"})
        for (const char *pin : {"A", "Z"})
            path.push_back({tree.root.get_pin_by_name(tree.at[cell], pin), {}});
    path.push_back({tree.root.get_pin_by_name(tree.at["end"], "CK"), {}});
    contents.set_path(path);
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"x0 x0_ y0 y0_", "x1 x1_ y1 y1_", "x2 x2_ y2 y2_", "rx0 ry0", "rx1 ry1", "rx2 ry2"}));
    const Scene scene = tree.scene(contents);
    EXPECT_EQ(tree.of(scene, "p1").kind, SymbolKind::CELL);
    EXPECT_EQ(tree.wire(scene, "p0", "p1"), 1u);
    EXPECT_EQ(tree.wire(scene, "p0", "x1"), 1u);
    EXPECT_EQ(std::ranges::count_if(scene.levels[0].nets, [](const SceneNet &net) { return !net.on_path.empty(); }), 3);

    // A path shown later takes its cells out; what is left is no tree.
    contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_TRUE(tree.of(tree.scene(contents), "p1").is_tree);
    std::vector<PathPoint> points(path.begin(), path.end());
    show_path(tree.root, contents, points);
    const Scene after = tree.scene(contents);
    EXPECT_FALSE(tree.of(after, "x1").is_tree);
    EXPECT_GE(tree.wire(after, "p0", "p1"), 1u);
}

TEST(SchematicTrees, WhatIsNotShownIsCounted)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    tree.add("b3", "n0", "n3");
    for (const char *net : {"n1", "n2", "n3"})
        for (int i = 0; i < 2; ++i)
            tree.clocked("r" + std::string(net) + std::to_string(i), net);
    Contents contents = tree.all();
    for (const char *hidden : {"rn11", "rn20", "rn21", "rn30", "rn31"})
        contents.remove({tree.at[hidden], {}});
    collapse(tree.root, tree.logic, contents, kTrees);
    const Scene scene = tree.scene(contents);
    ASSERT_EQ(tree.of(scene, "b0").pins.size(), 3u);
    std::set<std::string> labels;
    for (const SceneNet &net : scene.levels[0].nets)
        labels.insert(net_label(net));
    EXPECT_TRUE(labels.contains("+1"));
    EXPECT_TRUE(labels.contains("2 nets +4"));
}

TEST(SchematicTrees, LoopsAndDriversSideBySide)
{
    ClockTree tree;
    // Two that drive one net, one level down.
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n1");
    tree.clocked("r1", "n1");
    // A ring, and one with a way in.
    tree.add("i3", "x0", "x1");
    tree.add("i4", "x1", "x0");
    tree.port(tree.top, "in", SignalDirection::INPUT);
    tree.add("b5", "in", "y0");
    tree.add("b6", "y0", "y1");
    tree.add("b7", "y1", "y0");
    // Two nets that lead to one.
    tree.add("b8", "in2", "z0");
    tree.add("b9", "in3", "z0");
    tree.add("c0", "z0", "z1");
    tree.add("c1", "z0", "z2");
    // One that drives nothing is a load.
    tree.at["idle"] = tree.place(tree.top, tree.inv, "idle", {{"A", "n1"}});
    tree.root.create_pin(PinData{.instance = tree.at["idle"], .name = "Z"});
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_TRUE(tree.groups(contents).contains("b0 b1 b2"));
    for (const char *alone : {"i3", "b5", "b6", "b7", "idle"})
        EXPECT_TRUE(std::ranges::none_of(contents.groups({}), [&](const auto &group) { return group.contains(tree.at[alone]); })) << alone;
    std::set<InstanceId> seen;
    for (const std::set<InstanceId> &group : contents.groups({}))
        for (const InstanceId cell : group)
            EXPECT_TRUE(seen.insert(cell).second) << tree.root.get_instance(cell)->name;
    EXPECT_TRUE(tree.of(tree.scene(contents), "b0").is_tree);
}

// A wire that something else drives too shows both.
TEST(SchematicTrees, ANetWithAnotherDriverIsAWireOfItsOwn)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    tree.add("b3", "n0", "n3");
    tree.gated("g", "other", "n1");
    for (const char *net : {"n1", "n2", "n3"})
        tree.clocked(std::string("r") + net, net);
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1 b2 b3", "rn1 rn2 rn3"}));
    const Scene scene = tree.scene(contents);
    const SceneSymbol &registers = tree.of(scene, "rn1");
    EXPECT_EQ(std::ranges::count(registers.pins, "CK", &ScenePin::name), 2);
    EXPECT_EQ(tree.of(scene, "b0").pins.size(), 3u);
    EXPECT_EQ(tree.wire(scene, "g", "rn1"), 1u);
    const SceneNet &shared = net_of(scene.levels[0], "n1");
    EXPECT_EQ(scene.levels[0].graph.nets[static_cast<std::size_t>(&shared - scene.levels[0].nets.data())].pins.size(), 3u);
}

TEST(SchematicTrees, EndAtTheEdgeOfAnOpenBlock)
{
    ClockTree tree;
    const auto [inner, below] = tree.module("INNER");
    tree.port(below, "ck", SignalDirection::INPUT);
    tree.port(below, "co", SignalDirection::OUTPUT);
    for (const auto &[name, from, to] : {std::tuple("e0", "ck", "w0"), std::tuple("e1", "w0", "w1"), std::tuple("e2", "w0", "co")})
        tree.place(below, tree.buf, name, {{"A", from}, {"Z", to}});
    tree.place(below, tree.reg, "q1", {{"D", "d1"}, {"CK", "w1"}, {"Z", "o1"}});
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    tree.clocked("r1", "n1");
    tree.at["block"] = tree.place(tree.top, inner, "block", {{"ck", "n2"}, {"co", "after"}});
    tree.add("b3", "after", "a1");
    tree.add("b4", "after", "a2");
    tree.clocked("r2", "a1");
    tree.clocked("r3", "a2");
    Contents contents = tree.all();
    ASSERT_TRUE(contents.open(tree.root, {tree.at["block"], {}}));
    collapse(tree.root, tree.logic, contents, kTrees);
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1 b2", "b3 b4", "r2 r3"}));
    const Scene scene = tree.scene(contents);
    ASSERT_EQ(scene.levels.size(), 2u);
    EXPECT_EQ(std::ranges::count_if(scene.levels[1].symbols, &SceneSymbol::is_tree), 1);
    EXPECT_EQ(tree.wire(scene, "b0", "block"), 1u);
    EXPECT_EQ(tree.wire(scene, "block", "b3"), 1u);
}

TEST(SchematicTrees, WithRegistersABusStaysOneSymbol)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    for (int i = 0; i < 4; ++i)
        tree.clocked(bit("bus", i), i < 2 ? "n1" : "n2");
    tree.clocked("r1", "n1");
    tree.clocked("r2", "n2");
    Contents contents = tree.all();
    collapse(tree.root, tree.logic, contents, {.trees = true});
    EXPECT_EQ(tree.groups(contents), (std::set<std::string>{"b0 b1 b2", "bus[0] bus[1] bus[2] bus[3]", "r1 r2"}));
    const Scene scene = tree.scene(contents);
    EXPECT_EQ(tree.of(scene, "b0").pins.size(), 2u); // both are on the same two nets
    EXPECT_EQ(tree.wire(scene, "b0", "bus[0]"), 2u);
    EXPECT_EQ(tree.wire(scene, "b0", "r1"), 2u);
}

// Whatever is collapsed: every cell once, groups that are trees alone have
// several nets on a wire, and no inversion is hidden or made up.
TEST(SchematicTrees, NothingIsLostFromRandomTrees)
{
    for (unsigned seed = 0; seed < 30; ++seed)
    {
        std::mt19937 random(seed);
        const auto any = [&](std::size_t below) { return random() % below; };
        ClockTree tree;
        std::vector<std::string> nets{"clk", "clk2"};
        for (int i = 0; i < 24; ++i)
        {
            const std::string from = nets[any(nets.size())], to = "n" + std::to_string(i);
            if (any(10) == 0)
                tree.gated("g" + std::to_string(i), from, to);
            else
                tree.add((any(3) == 0 ? "i" : "b") + std::to_string(i), from, seed % 2 == 1 && any(15) == 0 ? nets[any(nets.size())] : to);
            nets.push_back(to);
        }
        for (int i = 0; i < 20; ++i)
            tree.clocked(any(2) == 0 ? "r_" + std::to_string(i) + "_" : "s" + std::to_string(i) + "x", nets[any(nets.size())], any(3) == 0);
        Contents contents = tree.all();
        for (int i = 0; i < 4; ++i)
            contents.remove({std::next(tree.at.begin(), static_cast<std::ptrdiff_t>(any(tree.at.size())))->second, {}});
        const Scene before = tree.scene(contents);
        collapse(tree.root, tree.logic, contents, {.buses = any(2) == 0, .registers = any(2) == 0, .buffers = any(2) == 0, .trees = true});
        const Scene scene = tree.scene(contents);
        std::size_t shown = 0;
        for (const SceneSymbol &each : scene.levels[0].symbols)
            shown += each.kind == SymbolKind::BUS_TAP ? 0 : std::max({each.members.size(), each.ports.size(), std::size_t{1}});
        EXPECT_EQ(shown, contents.size()) << "seed " << seed;

        // What each load's clock comes from, and whether it is inverted, by
        // following the symbols and by following the cells.
        const SceneLevel &level = scene.levels[0];
        const auto single = [&](const SceneSymbol &symbol) -> bool { return symbol.is_tree || symbol.is_chain || (symbol.instance.valid() && symbol.members.empty() && (symbol.reference == "BUF" || symbol.reference == "INV")); };
        const auto trace = [&](const SceneLevel &in, std::uint32_t node, int row)
        {
            std::set<std::pair<std::string, bool>> ends;
            std::set<std::tuple<std::uint32_t, int, bool>> seen;
            std::vector<std::tuple<std::uint32_t, int, bool>> next{{node, row, false}};
            while (!next.empty())
            {
                const auto [at, at_row, inverted] = next.back();
                next.pop_back();
                if (!seen.emplace(at, at_row, inverted).second)
                    continue;
                for (std::size_t n = 0; n < in.nets.size(); ++n)
                {
                    const auto &pins = in.graph.nets[n].pins;
                    if (std::ranges::find(pins, GridPin{at, Side::LEFT, at_row}) == pins.end())
                        continue;
                    for (const GridPin &pin : pins)
                    {
                        if (pin.side != Side::RIGHT)
                            continue;
                        const SceneSymbol &driver = in.symbols[pin.node];
                        const Scene &whole = &in == &level ? scene : before;
                        if (single(driver))
                            next.emplace_back(pin.node, driver.pins.front().side == Side::LEFT ? driver.pins.front().row : driver.pins.back().row,
                                              inverted != (driver.drawing && whole.drawings[*driver.drawing].bubbles.size() == 1));
                        else
                            ends.emplace(driver.name, inverted);
                    }
                }
            }
            return ends;
        };
        // Nets with several drivers may leave a group of buffers that is a box.
        const bool has_box = std::ranges::any_of(level.symbols, [&](const SceneSymbol &symbol)
                                                 {
                                                     if (symbol.kind != SymbolKind::GROUP || symbol.is_tree || symbol.is_chain)
                                                         return false;
                                                     const DesignId design = tree.root.get_instance(symbol.instance)->reference_design;
                                                     return design == tree.buf || design == tree.inv;
                                                 });
        EXPECT_TRUE(seed % 2 == 1 || !has_box) << "seed " << seed;
        if (!has_box)
            for (std::uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                if (symbol.port.valid() || single(symbol) || symbol.kind == SymbolKind::BUS_TAP)
                    continue;
                std::set<std::pair<std::string, bool>> is, was;
                for (const ScenePin &pin : symbol.pins)
                    if (pin.name == "CK")
                        is.merge(trace(level, i, pin.row));
                const std::vector<InstanceId> cells = symbol.members.empty() ? std::vector{symbol.instance} : symbol.members;
                const SceneLevel &old = before.levels[0];
                for (std::uint32_t o = 0; o < old.symbols.size(); ++o)
                    if (std::ranges::contains(cells, old.symbols[o].instance))
                        for (const ScenePin &pin : old.symbols[o].pins)
                            if (pin.name == "CK")
                                was.merge(trace(old, o, pin.row));
                EXPECT_EQ(is, was) << "seed " << seed << " " << symbol.name;
            }
        contents.ungroup_all();
        contents.set_joins_buses(false);
        EXPECT_TRUE(tree.scene(contents) == before) << "seed " << seed;
    }
}

// What drives one of the tree's loads is the tree.
TEST(SchematicTrees, ATraceLeavesATreeWhole)
{
    ClockTree tree;
    tree.add("b0", "clk", "n0");
    tree.add("b1", "n0", "n1");
    tree.add("b2", "n0", "n2");
    tree.gated("g1", "n1", "x1");
    tree.clocked("r2", "n2");
    tree.clocked("r3", "n2");
    Contents contents = tree.all();
    contents.remove({tree.at["r3"], {}});
    collapse(tree.root, tree.logic, contents, kTrees);
    const auto connectivity = FlatConnectivity::build(tree.root, tree.root.get_schematic(tree.top)->design);
    ASSERT_TRUE(connectivity);
    const std::vector<SchematicObject> from{{tree.at["g1"], {}}};
    Contents traced = contents;
    ASSERT_TRUE(show_fan(tree.root, **connectivity, traced, from, {.fanin = true, .logic = &tree.logic}));
    EXPECT_TRUE(traced == contents);
    Contents followed = contents;
    show_net(tree.root, followed, {tree.net(tree.top, "n2"), {}});
    EXPECT_FALSE(tree.groups(followed).contains("b0 b1 b2"));
    keep_trees(tree.root, tree.logic, contents, followed);
    EXPECT_TRUE(followed.shows({tree.at["r3"], {}}));
    EXPECT_TRUE(tree.of(tree.scene(followed), "b0").is_tree);
}

// Groups are as they were, the netlist isn't: each drawing finds anew what is
// still a tree.
TEST(SchematicTrees, EditsAfterCollapsingAreDrawn)
{
    for (unsigned seed = 0; seed < 30; ++seed)
    {
        std::mt19937 random(seed);
        const auto any = [&](std::size_t below) { return random() % below; };
        ClockTree tree;
        std::vector<std::string> nets{"clk"};
        for (int i = 0; i < 14; ++i)
        {
            nets.push_back("n" + std::to_string(i));
            tree.add((any(3) == 0 ? "i" : "b") + std::to_string(i), nets[any(nets.size() - 1)], nets.back());
        }
        for (int i = 0; i < 8; ++i)
            tree.clocked("r_" + std::to_string(i) + "_", nets[any(nets.size())]);
        for (int i = 0; i < 3; ++i)
            tree.port(tree.top, "out" + std::to_string(i), SignalDirection::OUTPUT);
        Contents contents = tree.all();
        collapse(tree.root, tree.logic, contents, {.trees = true});
        for (int edit = 0; edit < 6; ++edit)
        {
            const InstanceId cell = std::next(tree.at.begin(), static_cast<std::ptrdiff_t>(any(tree.at.size())))->second;
            const NetId net = tree.net(tree.top, nets[any(nets.size())]);
            switch (any(5))
            {
            case 0:
                tree.root.delete_instance(cell);
                break;
            case 1: // another net, or none
                if (const auto &pins = tree.root.get_instance_pins(cell); !pins.empty())
                    tree.root.update_pin(*pins.begin(), cell, any(3) == 0 ? NetId{} : net, {}, {}, {});
                break;
            case 2:
                tree.root.create_net(NetData{.schematic = tree.top, .name = "joined" + std::to_string(edit), .joined_to = net});
                break;
            case 3:
                tree.root.update_net(net, tree.top, {}, {}, {}, {}, {}, {}, {}, LogicValue::ZERO);
                break;
            case 4:
                tree.root.update_port(tree.root.get_port_by_name(tree.top, "out" + std::to_string(any(3))), tree.top, {}, net, {}, {}, {}, {});
                break;
            }
            SCOPED_TRACE("seed " + std::to_string(seed) + " edit " + std::to_string(edit));
            tree.scene(contents);
        }
        // Collapsed again, its trees are those of a view that never was. What
        // is in a loop now stays in the group it is in.
        Contents fresh = tree.all();
        collapse(tree.root, tree.logic, contents, kTrees);
        collapse(tree.root, tree.logic, fresh, kTrees);
        tree.scene(contents);
        for (const std::set<InstanceId> &group : fresh.groups({}))
            EXPECT_TRUE(std::ranges::contains(contents.groups({}), group)) << "seed " << seed;
    }
}
