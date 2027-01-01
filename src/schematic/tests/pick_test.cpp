#include "../pick.hpp"
#include "../routes.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

using namespace le;
using namespace le::schematic;
using le::schematic::test::Netlist;
using le::schematic::test::TwoLevels;
using Kind = SceneItem::Kind;

namespace
{
    const auto everything = [](SchematicLayer) { return true; };

    // The middle of a symbol of a level, or a pin of it, in the top's units.
    struct At
    {
        double x, y;
    };
    At middle(const SceneLevel &level, std::size_t symbol)
    {
        const GridPoint at = level.layout.nodes[symbol];
        const GridNode &node = level.graph.nodes[symbol];
        return {level.origin.x + at.x + node.width / 2.0, level.origin.y + at.y - 1.0 + node.rows};
    }
    std::uint32_t named(const SceneLevel &level, const std::string &name)
    {
        const auto it = std::ranges::find(level.symbols, name, &SceneSymbol::name);
        EXPECT_NE(it, level.symbols.end()) << name;
        return static_cast<std::uint32_t>(it - level.symbols.begin());
    }

    struct Picked : TwoLevels
    {
        Contents contents{top};
        Scene scene;

        explicit Picked(bool open = true)
        {
            contents.add_all(root);
            if (open)
                contents.open(root, {block, {}});
            scene = build_scene(root, contents);
        }
    };
}

TEST(SchematicPick, CellsPortsAndPins)
{
    Picked design(false);
    const SceneLevel &top = design.scene.levels[0];
    const std::uint32_t last = named(top, "last");
    const At at = middle(top, last);
    const auto cell = item_at(design.scene, at.x, at.y, 0.3, everything);
    EXPECT_EQ(cell, (SceneItem{Kind::SYMBOL, 0, last}));
    EXPECT_EQ(objects_of(design.scene, *cell), (std::vector<SchematicObject>{{design.last, {}}}));
    EXPECT_EQ(layer_of(design.scene, *cell), SchematicLayer::CELLS);

    // Its first pin, at the left edge, before the wire that ends there.
    const ScenePin &a = top.symbols[last].pins[0];
    ASSERT_EQ(a.side, Side::LEFT);
    const double pin_x = top.layout.nodes[last].x, pin_y = top.layout.nodes[last].y + kRowPitch * a.row;
    const auto pin = item_at(design.scene, pin_x - 0.1, pin_y, 0.3, everything);
    EXPECT_EQ(pin, (SceneItem{Kind::PIN, 0, last, 0}));
    EXPECT_EQ(objects_of(design.scene, *pin), (std::vector<SchematicObject>{{a.pin, {}}}));

    const auto net = item_at(design.scene, pin_x - 0.1, pin_y, 0.3, [](SchematicLayer layer) { return layer == SchematicLayer::NETS; });
    ASSERT_TRUE(net);
    EXPECT_EQ(top.nets[net->index].name, "n");
    EXPECT_EQ(objects_of(design.scene, *net), (std::vector<SchematicObject>{{design.net(design.top, "n"), {}}}));

    const std::uint32_t in = named(top, "in");
    const At port_at = middle(top, in);
    const auto port = item_at(design.scene, port_at.x, port_at.y, 0.3, everything);
    ASSERT_TRUE(port);
    EXPECT_EQ(layer_of(design.scene, *port), SchematicLayer::PORTS);
    EXPECT_EQ(objects_of(design.scene, *port), (std::vector<SchematicObject>{{design.in, {}}}));

    EXPECT_FALSE(item_at(design.scene, -5, -5, 0.3, everything));
    EXPECT_FALSE(item_at(design.scene, at.x, at.y, 0.3, [](SchematicLayer) { return false; }));
}

TEST(SchematicPick, InsideAnOpenBlockComesBeforeIt)
{
    Picked design;
    const SceneLevel &top = design.scene.levels[0];
    const SceneLevel &inside = design.scene.levels[1];
    const Occurrence in_block{{design.block}};

    const At at = middle(inside, named(inside, "second"));
    const auto cell = item_at(design.scene, at.x, at.y, 0.3, everything);
    ASSERT_TRUE(cell);
    EXPECT_EQ(objects_of(design.scene, *cell), (std::vector<SchematicObject>{{design.second, in_block}}));

    // The block is hit at its title.
    const std::uint32_t block = named(top, "block");
    const GridPoint corner = top.layout.nodes[block];
    const double x = corner.x + top.graph.nodes[block].width / 2.0;
    const auto title = item_at(design.scene, x, corner.y, 0.3, everything);
    ASSERT_TRUE(title);
    EXPECT_EQ(objects_of(design.scene, *title), (std::vector<SchematicObject>{{design.block, {}}}));
    EXPECT_EQ(layer_of(design.scene, *title), SchematicLayer::BLOCKS);
    EXPECT_FALSE(item_at(design.scene, x, corner.y + 2.0 * top.graph.nodes[block].rows - 1.2, 0.05, everything));
}

TEST(SchematicPick, ARectangleTakesWhatIsAllWithinIt)
{
    Picked design;
    const GridLayout &all = design.scene.levels[0].layout;
    std::vector<SceneItem> items = items_in(design.scene, all.width + 1, all.height + 1, -1, -1, everything);
    // in, out, block, last and three nets; nothing inside the block as well.
    EXPECT_EQ(items.size(), 7u);
    EXPECT_TRUE(std::ranges::all_of(items, [](const SceneItem &item) { return item.level == 0; }));

    items = items_in(design.scene, -1, -1, all.width + 1, all.height + 1, [](SchematicLayer layer) { return layer == SchematicLayer::CELLS; });
    EXPECT_EQ(items.size(), 3u); // last, and the two in the block, which isn't taken

    const SceneLevel &inside = design.scene.levels[1];
    const At at = middle(inside, named(inside, "first"));
    EXPECT_TRUE(items_in(design.scene, at.x - 1, at.y - 1, at.x + 1, at.y + 1, everything).empty());
}

TEST(SchematicPick, AGroupIsAllOfItsMembers)
{
    Netlist design;
    const SchematicId top = design.module("TOP").second;
    const DesignId reg = design.cell("DFF", {"CK"});
    const InstanceId r0 = design.place(top, reg, "r0", {{"CK", "c"}});
    const InstanceId r1 = design.place(top, reg, "r1", {{"CK", "c"}});
    Contents contents(top);
    contents.add_all(design.root);
    contents.group({}, {r0, r1});
    const Scene scene = build_scene(design.root, contents);
    const std::vector<SchematicObject> both{{r0, {}}, {r1, {}}};
    EXPECT_EQ(objects_of(scene, {Kind::SYMBOL, 0, 0}), both);
    EXPECT_EQ(objects_of(scene, {Kind::PIN, 0, 0, 0}), both);
}

TEST(SchematicPick, FollowingANetGroupsOnlyTheNewCellsOfALargeOne)
{
    Netlist design;
    const SchematicId top = design.module("TOP").second;
    const DesignId reg = design.cell("DFF", {"CK"});
    const DesignId buf = design.cell("BUF", {"A"});
    const InstanceId b = design.place(top, buf, "b", {{"Z", "c"}});
    const InstanceId r0 = design.place(top, reg, "r0", {{"CK", "c"}});
    const InstanceId r1 = design.place(top, reg, "r1", {{"CK", "c"}});
    const InstanceId r2 = design.place(top, reg, "r2", {{"CK", "c"}});
    const NetId net = design.net(top, "c");

    Contents contents(top);
    contents.add({r0, {}});
    show_net(design.root, contents, {net, {}}, 3);
    EXPECT_EQ(contents.instances({}), (std::set<InstanceId>{b, r0, r1, r2}));
    EXPECT_EQ(contents.groups({}), (std::vector<std::set<InstanceId>>{{r1, r2}}));
    show_net(design.root, contents, {net, {}}, 3);
    EXPECT_EQ(contents.groups({}).size(), 1u) << "a group stays one";
    show_net(design.root, contents, {net, {}}, 4);
    EXPECT_TRUE(contents.groups({}).empty()) << "of a small net each is shown";
}

TEST(SchematicPick, ANetCountsThePinsThatAreNotShown)
{
    Picked design(false);
    const auto net_named = [&](const std::string &name) { return *std::ranges::find(design.scene.levels[0].nets, name, &SceneNet::name); };
    EXPECT_EQ(net_named("n").pins_not_shown, 0u);
    design.contents.remove(OccurrenceOf<InstanceId>{design.last, {}});
    design.scene = build_scene(design.root, design.contents);
    EXPECT_EQ(net_named("n").pins_not_shown, 1u);
    EXPECT_EQ(net_named("n").nets, (std::vector<NetId>{design.net(design.top, "n")}));
}
