// Inverse lists (Field inverse=): Root keeps Net.pins, Net.ports,
// Instance.placements and Design.instances current through create, update,
// delete, retire/restore and batches.

#include "../database.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

using namespace le;

namespace
{
    bool set_net(Root &root, PinId pin, NetId net)
    {
        return root.update_pin(pin, InstanceId{}, net, std::nullopt, std::nullopt, std::nullopt);
    }

    template <typename IdT>
    std::vector<IdT> sorted(std::vector<IdT> ids)
    {
        std::ranges::sort(ids, [](IdT a, IdT b) { return a.index < b.index; });
        return ids;
    }

    struct Netlist
    {
        Root root;
        DesignId cell, top;
        SchematicId schematic;
        InstanceId u1, u2;
        NetId a, b;

        Netlist()
        {
            const LibraryId library = root.create_library(LibraryData{.name = "lib"});
            cell = root.create_design(DesignData{.library = library, .name = "INV"});
            top = root.create_design(DesignData{.library = library, .name = "TOP"});
            schematic = root.create_schematic(SchematicData{.design = top});
            a = root.create_net(NetData{.schematic = schematic, .name = "a"});
            b = root.create_net(NetData{.schematic = schematic, .name = "b"});
            u1 = root.create_instance(InstanceData{.schematic = schematic, .name = "u1", .reference_design = cell});
            u2 = root.create_instance(InstanceData{.schematic = schematic, .name = "u2", .reference_design = cell});
        }

        PinId pin(InstanceId instance, const char *name, NetId net)
        {
            return root.create_pin(PinData{.instance = instance, .name = name, .net = net});
        }

        std::vector<PinId> pins(NetId net) const { return sorted(root.get_net_pins(net)); }
    };
}

TEST(Inverse, CreateAddsAndUpdateMoves)
{
    Netlist n;
    const PinId p1 = n.pin(n.u1, "A", n.a), p2 = n.pin(n.u1, "Z", n.b), p3 = n.pin(n.u2, "A", n.b), loose = n.pin(n.u2, "Z", NetId{});
    EXPECT_EQ(n.pins(n.a), (std::vector{p1}));
    EXPECT_EQ(n.pins(n.b), (std::vector{p2, p3}));
    EXPECT_EQ(n.pins(NetId{}), std::vector<PinId>{});

    ASSERT_TRUE(set_net(n.root, p2, n.a));
    EXPECT_EQ(n.pins(n.a), (std::vector{p1, p2}));
    EXPECT_EQ(n.pins(n.b), (std::vector{p3}));

    // Unset, then set again; an update that leaves the net alone keeps it.
    ASSERT_TRUE(set_net(n.root, p1, NetId{}));
    EXPECT_EQ(n.pins(n.a), (std::vector{p2}));
    ASSERT_TRUE(set_net(n.root, loose, n.a));
    ASSERT_TRUE(n.root.update_pin(loose, InstanceId{}, std::nullopt, "ZN", std::nullopt, std::nullopt));
    EXPECT_EQ(n.pins(n.a), (std::vector{p2, loose}));

    EXPECT_EQ(sorted(n.root.get_design_instances(n.cell)), (std::vector{n.u1, n.u2}));
    ASSERT_TRUE(n.root.update_instance(n.u2, SchematicId{}, n.top, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt));
    EXPECT_EQ(n.root.get_design_instances(n.cell), (std::vector{n.u1}));
    EXPECT_EQ(n.root.get_design_instances(n.top), (std::vector{n.u2}));
}

TEST(Inverse, RemovingFromTheMiddleKeepsTheRestFindable)
{
    Netlist n;
    std::vector<PinId> pins;
    for (int i = 0; i < 50; ++i)
        pins.push_back(n.pin(i % 2 ? n.u1 : n.u2, ("P" + std::to_string(i)).c_str(), n.a));
    // Take every third out, from the front, the back and the middle.
    std::vector<PinId> kept;
    for (int i = 0; i < 50; ++i)
        if (i % 3 == 0)
            ASSERT_TRUE(set_net(n.root, pins[static_cast<size_t>(i)], n.b));
        else
            kept.push_back(pins[static_cast<size_t>(i)]);
    EXPECT_EQ(n.pins(n.a), sorted(kept));
    for (const PinId pin : kept)
        ASSERT_TRUE(n.root.delete_pin(pin));
    EXPECT_TRUE(n.root.get_net_pins(n.a).empty());
    EXPECT_EQ(n.pins(n.b).size(), 17u);
}

TEST(Inverse, DeleteAndRetireTakeTheObjectOut)
{
    Netlist n;
    const PinId p1 = n.pin(n.u1, "A", n.a), p2 = n.pin(n.u2, "A", n.a);
    std::optional<PinRetired> retired = n.root.retire(p1);
    ASSERT_TRUE(retired);
    EXPECT_EQ(n.pins(n.a), (std::vector{p2}));
    ASSERT_TRUE(n.root.restore(p1, *retired));
    EXPECT_EQ(n.pins(n.a), (std::vector{p1, p2}));

    auto batch = n.root.retire_batch(std::vector{p1, p2});
    EXPECT_TRUE(n.root.get_net_pins(n.a).empty());
    ASSERT_TRUE(n.root.restore_batch(batch));
    EXPECT_EQ(n.pins(n.a), (std::vector{p1, p2}));

    ASSERT_TRUE(n.root.delete_pin(p2));
    EXPECT_EQ(n.pins(n.a), (std::vector{p1}));
}

TEST(Inverse, ADeletedTargetKeepsWhatStillNamesIt)
{
    Netlist n;
    const PinId p1 = n.pin(n.u1, "A", n.a);
    std::optional<NetRetired> net = n.root.retire(n.a);
    ASSERT_TRUE(net);
    // The Pin still names the retired Net, so the list does too, and both
    // are right again once it's restored.
    EXPECT_EQ(n.pins(n.a), (std::vector{p1}));
    ASSERT_TRUE(n.root.restore(n.a, *net));
    EXPECT_EQ(n.pins(n.a), (std::vector{p1}));
    ASSERT_TRUE(set_net(n.root, p1, n.b));
    EXPECT_TRUE(n.root.get_net_pins(n.a).empty());
}

TEST(Inverse, PortsAndPlacements)
{
    Netlist n;
    const PortId in = n.root.create_port(PortData{.schematic = n.schematic, .name = "a", .net = n.a});
    EXPECT_EQ(n.root.get_net_ports(n.a), (std::vector{in}));
    const LayoutId layout = n.root.create_layout(LayoutData{.design = n.top});
    const PlacementId placed = n.root.create_placement(PlacementData{.layout = layout, .name = "u1", .reference_design = n.cell, .instance = n.u1});
    EXPECT_EQ(n.root.get_instance_placements(n.u1), (std::vector{placed}));
    ASSERT_TRUE(n.root.delete_placement(placed));
    EXPECT_TRUE(n.root.get_instance_placements(n.u1).empty());
}

TEST(Inverse, RebuildingTheIndexRefillsThem)
{
    Netlist n;
    const PinId p1 = n.pin(n.u1, "A", n.a), p2 = n.pin(n.u2, "A", n.a);
    ASSERT_TRUE(set_net(n.root, p1, n.b));
    EXPECT_TRUE(n.root.rebuild_indexes().empty());
    EXPECT_EQ(n.pins(n.a), (std::vector{p2}));
    EXPECT_EQ(n.pins(n.b), (std::vector{p1}));
    // And keep working: the slots were rebuilt too.
    ASSERT_TRUE(set_net(n.root, p2, n.b));
    EXPECT_TRUE(n.root.get_net_pins(n.a).empty());
    EXPECT_EQ(n.pins(n.b), (std::vector{p1, p2}));
}
