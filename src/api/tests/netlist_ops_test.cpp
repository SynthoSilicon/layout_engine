#include "views.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

// Netlist edits that keep the Layout linked, property paths and the
// hierarchical path searches, through the C++ API.

namespace
{
    // TOP's Schematic holds Instance u1 (of LEAF) with Pin A on Net n1; its
    // Layout holds Placement u1 and Route n1, linked to them.
    struct NetlistFixture : public ::testing::Test
    {
        void SetUp() override
        {
            le::WriteView view = session.write();
            le::Root &root = view.unrecorded_root();
            const le::LibraryId library = root.create_library({.name = "lib"});
            const le::DesignId leaf = root.create_design({.library = library, .name = "LEAF"});
            const le::DesignId top = root.create_design({.library = library, .name = "TOP"});
            schematic = root.create_schematic({.design = top});
            instance = root.create_instance({.schematic = schematic, .name = "u1", .reference_design = leaf});
            net = root.create_net({.schematic = schematic, .name = "n1"});
            pin = root.create_pin({.instance = instance, .name = "A", .net = net});
            const le::LayoutId layout = root.create_layout({.design = top});
            placement = root.create_placement({.layout = layout, .name = "u1", .instance = instance});
            route = root.create_route({.layout = layout, .name = "n1", .net = net});
        }

        size_t library_count() { return session.read().root().get_library_ids().size(); }

        le::Session session;
        le::SchematicId schematic;
        le::InstanceId instance;
        le::NetId net;
        le::PinId pin;
        le::PlacementId placement;
        le::RouteId route;
    };
}

TEST_F(NetlistFixture, DeleteNetCascadeJoinsAnOpenUndoStep)
{
    {
        le::Transaction transaction = session.transaction("delete and add");
        session.write().create_library({.name = "BEFORE"}).value();
        ASSERT_TRUE(session.write().delete_net_cascade(net));
        session.write().create_library({.name = "AFTER"}).value();
    }
    EXPECT_EQ(session.read().root().get_net(net), nullptr);
    EXPECT_EQ(session.read().root().get_route(route), nullptr);
    EXPECT_FALSE(session.read().root().get_pin(pin)->net.valid());
    EXPECT_EQ(library_count(), 3u);

    EXPECT_EQ(session.write().undo(), true);
    EXPECT_EQ(library_count(), 1u);
    EXPECT_NE(session.read().root().get_net(net), nullptr);
    EXPECT_EQ(session.read().root().get_pin(pin)->net, net);
    EXPECT_FALSE(session.read().can_undo());
}

TEST_F(NetlistFixture, RenamesJoinAnOpenUndoStep)
{
    {
        le::Transaction transaction = session.transaction("renames");
        ASSERT_TRUE(session.write().rename_net(net, "n2"));
        ASSERT_TRUE(session.write().rename_instance(instance, "u2"));
        session.write().create_library({.name = "AFTER"}).value();
    }
    EXPECT_EQ(session.read().root().get_route(route)->name, "n2");
    EXPECT_EQ(session.read().root().get_placement(placement)->name, "u2");

    EXPECT_EQ(session.write().undo(), true);
    const le::ReadView view = session.read();
    EXPECT_EQ(view.root().get_net(net)->name, "n1");
    EXPECT_EQ(view.root().get_route(route)->name, "n1");
    EXPECT_EQ(view.root().get_instance(instance)->name, "u1");
    EXPECT_EQ(view.root().get_placement(placement)->name, "u1");
    EXPECT_EQ(view.root().get_library_ids().size(), 1u);
    EXPECT_FALSE(view.can_undo());
}

TEST_F(NetlistFixture, NetlistEditsGiveTheirReasons)
{
    le::WriteView view = session.write();
    EXPECT_EQ(view.delete_net_cascade(le::NetId{}).error(), "no such Net exists");
    EXPECT_EQ(view.rename_net(net, "").error(), "the new name may not be empty");
    view.unrecorded_root().create_route({.layout = view.root().get_placement(placement)->layout, .name = "taken"});
    const std::expected<void, std::string> clash = view.rename_net(net, "taken");
    ASSERT_FALSE(clash);
    EXPECT_NE(clash.error().find("would rename a linked object onto a taken name"), std::string::npos) << clash.error();
    EXPECT_EQ(view.root().get_net(net)->name, "n1");
}

TEST_F(NetlistFixture, BeginAndEndCommandSpanSeveralViews)
{
    session.write().begin_command("two views");
    session.write().create_library({.name = "A"}).value();
    session.write().create_library({.name = "B"}).value();
    session.write().end_command(true);

    EXPECT_EQ(library_count(), 3u);
    EXPECT_EQ(session.write().undo(), true);
    EXPECT_EQ(library_count(), 1u);
    const le::ReadView view = session.read();
    ASSERT_EQ(view.command_history_size(), 1u);
    EXPECT_EQ(view.command_history_at(0), "two views");
}

TEST_F(NetlistFixture, PropertyPathsReadThroughReferences)
{
    const le::ReadView view = session.read();
    const auto name = view.property(pin, ".name");
    ASSERT_TRUE(name && *name);
    EXPECT_EQ((*name)->string_value, "A");

    const auto net_name = view.property(pin, ".net.name");
    ASSERT_TRUE(net_name && *net_name) << (net_name ? "" : net_name.error());
    EXPECT_EQ((*net_name)->string_value, "n1");

    EXPECT_EQ(view.property(le::PinId{}, ".name"), std::nullopt); // no such Pin
    ASSERT_FALSE(view.property(pin, ".colour"));
    EXPECT_EQ(view.property(pin, ".colour").error(), "unknown field 'colour' on Pin");
    EXPECT_FALSE(view.property(pin, "name")); // a path starts with '.'
}

TEST_F(NetlistFixture, PropertyPathsEndingOnObjectsGiveTokens)
{
    {
        le::WriteView view = session.write();
        le::Root &root = view.unrecorded_root();
        const le::InstanceId u2 = root.create_instance({.schematic = schematic, .name = "u2", .reference_design = root.get_instance(instance)->reference_design});
        root.create_pin({.instance = u2, .name = "A", .net = net});
        root.create_route({.layout = root.get_route(route)->layout, .name = "n2"});
    }
    const le::ReadView view = session.read();
    const auto tokens = [&](auto id, const char *path) -> std::string
    {
        const auto value = view.property(id, path);
        EXPECT_TRUE(value && *value) << path << ": " << (value ? "no value" : value.error());
        if (!value || !*value)
            return "";
        EXPECT_EQ((*value)->name, std::string_view(path).substr(std::string_view(path).rfind('.') + 1));
        return (*value)->string_value;
    };

    const le::LayoutId layout = view.root().get_route(route)->layout;
    EXPECT_EQ(view.resolve_token(tokens(route, ".layout")).value(), le::ObjectId(layout)); // a parent
    EXPECT_EQ(tokens(layout, ".routes"), "route:n1 route:n2");                             // a child list
    EXPECT_EQ(tokens(route, ".layout.placements"), "placement:u1");
    EXPECT_EQ(tokens(schematic, ".instances.pins.net"), "net:n1"); // every pin's net, once
    EXPECT_EQ(tokens(pin, ".net"), "net:n1");
    EXPECT_EQ(tokens(route, ".wires"), "");

    EXPECT_EQ(view.property(placement, ".instance.pins.colour").error(), "unknown field 'colour' on Pin");
}

TEST_F(NetlistFixture, PropertyPathsThroughListsGiveEveryValue)
{
    {
        le::WriteView view = session.write();
        le::Root &root = view.unrecorded_root();
        const le::InstanceId u2 = root.create_instance({.schematic = schematic, .name = "u2", .reference_design = root.get_instance(instance)->reference_design});
        root.create_pin({.instance = u2, .name = "B"});
    }
    const le::ReadView view = session.read();
    const auto text = [&](auto id, const char *path) -> std::string
    {
        const auto value = view.property(id, path);
        EXPECT_TRUE(value && *value) << path << ": " << (value ? "no value" : value.error());
        return value && *value ? le::format_property_text(**value) : "";
    };

    EXPECT_EQ(text(schematic, ".instances.name"), "u1 u2");     // a field through a list hop
    EXPECT_EQ(text(schematic, ".instances.pins.name"), "A B");  // through nested list hops
    EXPECT_EQ(text(pin, ".instance.name"), "u1");               // one object: its value
    EXPECT_EQ(text(schematic, ".instances.pins.net"), "net:n1"); // still the objects, each once
    EXPECT_EQ(text(route, ".wires.segments"), "");               // a list field, no wires
    EXPECT_EQ(view.property(schematic, ".instances.colour").error(), "unknown field 'colour' on Instance");
    EXPECT_EQ(view.property(route, ".wires.colour").error(), "unknown field 'colour' on Wire"); // no wires to read it off
}

TEST(PropertyText, DoublesReadBackExactly)
{
    EXPECT_EQ(le::format_property_text(le::PropertyValue::make_double("v", 1.5e-11)), "1.5e-11");
    EXPECT_EQ(le::format_property_text(le::PropertyValue::make_double("v", 0.1)), "0.1");
    EXPECT_EQ(le::format_property_text(le::PropertyValue::make_double("v", 2.0)), "2");
}

TEST_F(NetlistFixture, PathSearchesFindAndFilter)
{
    const le::ReadView view = session.read();
    EXPECT_EQ(view.get_instances_by_path(schematic, "u*").value(), std::vector<le::InstanceId>{instance});
    EXPECT_EQ(view.get_nets_by_path(schematic, "n1").value(), std::vector<le::NetId>{net});
    EXPECT_TRUE(view.get_nets_by_path(schematic, "n1", ".name == other").value().empty());
    EXPECT_FALSE(view.get_ports_by_path(schematic, "*", ".name ==")); // no value
}

TEST_F(NetlistFixture, UpdateClearsAnOptionalReferenceGivenAnInvalidId)
{
    ASSERT_TRUE(session.write("update_pin").update_pin(pin, {.net = le::NetId{}}));
    EXPECT_FALSE(session.read().root().get_pin(pin)->net.valid());

    EXPECT_EQ(session.write().undo(), true);
    EXPECT_EQ(session.read().root().get_pin(pin)->net, net);
    EXPECT_EQ(session.write().redo(), true);
    EXPECT_FALSE(session.read().root().get_pin(pin)->net.valid());
}

TEST_F(NetlistFixture, UpdateRefusesARequiredReferenceGivenAnInvalidId)
{
    const std::expected<void, std::string> updated = session.write().update_placement(placement, {.reference_design = le::DesignId{}});
    ASSERT_FALSE(updated);
    EXPECT_EQ(updated.error(), "unknown reference_design - no such Design exists");
}

TEST_F(NetlistFixture, UpdateRefusesAReferenceToNoObject)
{
    le::NetId dangling = net;
    ++dangling.generation;
    const std::expected<void, std::string> updated = session.write().update_pin(pin, {.net = dangling});
    ASSERT_FALSE(updated);
    EXPECT_EQ(updated.error(), "unknown net - no such Net exists");
    EXPECT_EQ(session.read().root().get_pin(pin)->net, net);
}

// Netlist objects are selected as the layout's are, but there is nothing of
// them to move, resize or delete there.
TEST_F(NetlistFixture, SelectsNetlistObjects)
{
    {
        le::WriteView view = session.write();
        const le::DesignId top = view.root().get_schematic(schematic)->design;
        ASSERT_TRUE(view.open_layout(top).has_value());
        const std::vector<le::SelectedObject> objects{le::SchematicObject{instance, {}}, le::SchematicObject{net, {}}, le::SchematicObject{pin, {}}};
        for (const le::SelectedObject &object : objects)
            EXPECT_TRUE(view.select_entry(object).has_value());
        EXPECT_TRUE(view.select(le::SchematicObject{net, {}}).has_value()); // once only
        EXPECT_TRUE(std::ranges::equal(view.selection(), objects));

        EXPECT_FALSE(view.select(le::SchematicObject{le::PortId{}, {}}).has_value());
        EXPECT_FALSE(view.select(le::SchematicObject{net, {{le::InstanceId{}}}}).has_value());

        view.set_mode(le::InteractionMode::EDIT);
        view.arm_move();
        view.arm_resize();
        EXPECT_EQ(view.delete_selected_pieces(), 0u);
        EXPECT_NE(view.root().get_net(net), nullptr);

        view.deselect(objects[0]);
        EXPECT_EQ(view.selection().size(), 2u);
    }
    EXPECT_FALSE(session.read().move_armed());
    EXPECT_FALSE(session.read().resize_armed());
}

TEST_F(NetlistFixture, OpenSchematicShowsAllOfASmallOneAndThePortsOfALargeOne)
{
    le::WriteView view = session.write();
    const le::DesignId top = view.root().get_schematic(schematic)->design;
    const uint64_t version = view.schematic_version();
    ASSERT_TRUE(view.open_schematic(top).has_value());
    EXPECT_EQ(view.schematic_contents().size(), 1u);
    EXPECT_EQ(view.current_schematic(), schematic);
    EXPECT_NE(view.schematic_version(), version);

    le::Root &root = view.unrecorded_root();
    root.create_port({.schematic = schematic, .name = "p", .net = net});
    for (int i = 0; i < 5000; ++i)
        root.create_instance({.schematic = schematic, .name = "x" + std::to_string(i)});
    ASSERT_TRUE(view.open_schematic(top).has_value());
    EXPECT_EQ(view.schematic_contents().ports().size(), 1u);
    EXPECT_EQ(view.schematic_contents().size(), 1u);

    const le::DesignId leaf = root.get_instance(instance)->reference_design;
    EXPECT_FALSE(view.open_schematic(leaf).has_value());
    EXPECT_FALSE(view.open_schematic({}).has_value());
    EXPECT_EQ(view.current_schematic(), schematic);
}
