// Inverse lists through the edit ops: undo/redo, a net-deleting cascade, and
// a .led round trip, which rebuilds them.

#include "views.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>

namespace
{
    std::vector<le::PinId> sorted(std::vector<le::PinId> ids)
    {
        std::ranges::sort(ids, [](le::PinId a, le::PinId b) { return a.index < b.index; });
        return ids;
    }

    struct Design
    {
        le::Session session;
        le::SchematicId schematic;
        le::InstanceId u;
        le::NetId a, b;

        Design()
        {
            le::WriteView view = session.write();
            const le::LibraryId library = view.create_library({.name = "lib"}).value();
            const le::DesignId top = view.create_design({.library = library, .name = "TOP"}).value();
            schematic = view.create_schematic({.design = top}).value();
            a = view.create_net({.schematic = schematic, .name = "a"}).value();
            b = view.create_net({.schematic = schematic, .name = "b"}).value();
            u = view.create_instance({.schematic = schematic, .name = "u"}).value();
        }

        std::vector<le::PinId> pins(le::NetId net) { return sorted(session.read().root().get_net_pins(net)); }
    };
}

TEST(InverseEdits, UndoAndRedoKeepThemCurrent)
{
    Design d;
    const le::PinId p = d.session.write("add").create_pin({.instance = d.u, .name = "A", .net = d.a}).value();
    EXPECT_EQ(d.pins(d.a), (std::vector{p}));
    ASSERT_TRUE(d.session.write("move").update_pin(p, {.net = d.b}).has_value());
    EXPECT_TRUE(d.pins(d.a).empty());
    EXPECT_EQ(d.pins(d.b), (std::vector{p}));

    ASSERT_TRUE(d.session.write().undo().value());
    EXPECT_EQ(d.pins(d.a), (std::vector{p}));
    EXPECT_TRUE(d.pins(d.b).empty());
    ASSERT_TRUE(d.session.write().undo().value());
    EXPECT_TRUE(d.pins(d.a).empty());
    ASSERT_TRUE(d.session.write().redo().value());
    ASSERT_TRUE(d.session.write().redo().value());
    EXPECT_EQ(d.pins(d.b), (std::vector{p}));
}

TEST(InverseEdits, DeletingANetClearsItsPinsUndoably)
{
    Design d;
    le::PinId p1, p2;
    {
        le::WriteView view = d.session.write("add");
        p1 = view.create_pin({.instance = d.u, .name = "A", .net = d.a}).value();
        p2 = view.create_pin({.instance = d.u, .name = "Z", .net = d.a}).value();
    }
    ASSERT_TRUE(d.session.write("delete").delete_net_cascade(d.a).has_value());
    EXPECT_TRUE(d.pins(d.a).empty());
    ASSERT_TRUE(d.session.write().undo().value());
    EXPECT_EQ(d.pins(d.a), (std::vector{p1, p2}));
}

TEST(InverseEdits, ALedRoundTripRebuildsThem)
{
    Design d;
    {
        le::WriteView view = d.session.write("add");
        view.create_pin({.instance = d.u, .name = "A", .net = d.a}).value();
        view.create_pin({.instance = d.u, .name = "Z", .net = d.b}).value();
    }
    const std::string path = le::test::scratch_path("inverse_test/design.led");
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    ASSERT_TRUE(d.session.write().write_db(path).has_value());

    le::Session loaded;
    ASSERT_TRUE(loaded.write().read_db(path).has_value());
    le::ReadView view = loaded.read();
    const le::Root &root = view.root();
    size_t nets = 0;
    root.for_each_net_id([&](le::NetId net) {
        ++nets;
        const auto &pins = root.get_net_pins(net);
        ASSERT_EQ(pins.size(), 1u);
        EXPECT_EQ(root.get_pin(pins[0])->net, net);
    });
    EXPECT_EQ(nets, 2u);
}
