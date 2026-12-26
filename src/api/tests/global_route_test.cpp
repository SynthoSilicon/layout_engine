// GlobalRoute's contract (docs/GLOBAL_ROUTES.md): GlobalRouteBuilder,
// le::edit::check_global_route, and the edits every core class has.

#include "session_test.hpp"
#include "../edit_ops.hpp"
#include "../../extension/le/global_route.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <filesystem>
#include <gtest/gtest.h>
#include <string>

namespace
{
    using namespace le;

    struct GlobalRoutes : test::SessionTest
    {
        LayerId m1, v1, m2, m3;
        LayoutId layout;
        SchematicId schematic;
        OccurrenceOf<NetId> net;

        void SetUp() override
        {
            WriteView view = write();
            const TechnologyId technology = view.create_technology({.database_units_microns = 1000}).value();
            m1 = view.create_layer({.technology = technology, .name = "M1", .type = "ROUTING"}).value();
            v1 = view.create_layer({.technology = technology, .name = "V1", .type = "CUT"}).value();
            m2 = view.create_layer({.technology = technology, .name = "M2", .type = "ROUTING"}).value();
            m3 = view.create_layer({.technology = technology, .name = "M3", .type = "ROUTING"}).value();
            const LibraryId library = view.create_library({.name = "lib"}).value();
            const DesignId top = view.create_design({.library = library, .name = "top"}).value();
            layout = view.create_layout({.design = top}).value();
            schematic = view.create_schematic({.design = top}).value();
            net.id = view.create_net({.schematic = schematic, .name = "n1"}).value();
        }

        // M2 along, up through a stack to M1 and M3, then M3 up.
        static ext::GlobalRouteBuilder bend(LayerId low, LayerId along, LayerId up)
        {
            ext::GlobalRouteBuilder route;
            route.add_wire(up, {4000, 1000}, {4000, 9000});
            route.add_wire(along, {4000, 1000}, {1000, 1000});
            route.add_via(low, up, {4000, 1000});
            return route;
        }

        // What check_global_route says of bend() once `change` has altered it.
        std::string error_of(auto change)
        {
            const ReadView view = read();
            GlobalRouteData data = bend(m1, m2, m3).data(view.root(), layout, net, "test").value();
            change(data);
            return edit::check_global_route(view.root(), data).value_or("");
        }
    };

    using Ints = SharedArray<unsigned int>;
    using Lengths = SharedArray<int64_t>;
}

TEST_F(GlobalRoutes, BuilderListsLayersFromTheLowestUp)
{
    WriteView view = write();
    const GlobalRouteId id = bend(m1, m2, m3).create(view, layout, net, "test").value();
    const GlobalRouteData &data = *view.root().get_global_route(id);
    EXPECT_EQ(data.net, net);
    EXPECT_EQ(data.source, "test");
    EXPECT_EQ(data.layers, (std::vector<LayerId>{m1, m2, m3}));
    EXPECT_EQ(data.wire_layer, (Ints{2, 1}));
    EXPECT_EQ(data.wire_x1, (Lengths{4000, 4000}));
    EXPECT_EQ(data.wire_y2, (Lengths{9000, 1000}));
    EXPECT_EQ(data.via_from, Ints{0});
    EXPECT_EQ(data.via_to, Ints{2});
    EXPECT_TRUE(data.wire_width.empty());
    EXPECT_TRUE(data.via_cuts.empty()) << "one cut each";
    EXPECT_EQ(view.root().get_layout_global_routes(layout), std::vector<GlobalRouteId>{id});
}

TEST_F(GlobalRoutes, BuilderKeepsWidthsAndCuts)
{
    const ReadView view = read();
    ext::GlobalRouteBuilder route;
    route.add_wire(m2, {0, 0}, {5000, 0}, 200);
    route.add_wire(m3, {5000, 0}, {5000, 5000}, 400);
    route.add_via(m2, m3, {5000, 0}, 4);
    const GlobalRouteData data = route.data(view.root(), layout, net, "test").value();
    EXPECT_EQ(data.wire_width, (Lengths{200, 400}));
    EXPECT_EQ(data.via_cuts, Ints{4});

    route.add_wire(m3, {5000, 5000}, {5000, 6000});
    EXPECT_EQ(route.data(view.root(), layout, net, "test").error(), "give every wire a width, or none");
}

TEST_F(GlobalRoutes, BuilderRefusesALayerThatIsGone)
{
    ASSERT_TRUE(write().delete_layer(m3).has_value());
    const ReadView view = read();
    EXPECT_EQ(bend(m1, m2, m3).data(view.root(), layout, net, "test").error(), "a wire or via is on a layer that doesn't exist");
    EXPECT_FALSE(bend(m1, m2, LayerId{}).data(view.root(), layout, net, "test").has_value());
}

TEST_F(GlobalRoutes, CheckFindsWrongArrays)
{
    EXPECT_EQ(error_of([](GlobalRouteData &) {}), "");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_x2 = Lengths{1}; }), "wires: wire_layer has 2 entries, wire_x2 has 1");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.via_to = Ints{}; }), "vias: via_x has 1 entries, via_to has 0");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_width = Lengths{100}; }), "wire_width needs one entry per wire (2), or none; got 1");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_width = Lengths{100, 0}; }), "wire_width[1] must be positive, got 0");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.via_cuts = Ints{1, 1}; }), "via_cuts needs one entry per via (1), or none; got 2");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.via_cuts = Ints{0}; }), "via_cuts[0] is 0");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_layer = Ints{2, 3}; }), "wire_layer[1] is 3, but there are 3 layers");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.via_to = Ints{3}; }), "via_to[0] is 3, but there are 3 layers");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.via_from = Ints{2}; }), "via 0 goes from layer 2 to 2: via_from must be the lower one");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_y2 = Lengths{9000, 2000}; }), "wire 1 from (4000, 1000) to (1000, 2000) is neither horizontal nor vertical");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.wire_x2 = Lengths{4000, 4000}; }), "wire 1 from (4000, 1000) to (4000, 1000) has no length");
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d = {.layout = d.layout, .net = d.net, .layers = d.layers}; }), "it has no wires or vias");
}

TEST_F(GlobalRoutes, CheckFindsWrongLayers)
{
    EXPECT_EQ(error_of([](GlobalRouteData &d) { d.layers.clear(); }), "it has no layers");
    EXPECT_EQ(error_of([&](GlobalRouteData &d) { d.layers = {m1, m3, m2}; }), "layer M2 is out of order: layers go from the lowest up, each once");
    EXPECT_EQ(error_of([&](GlobalRouteData &d) { d.layers = {m1, m2, m2}; }), "layer M2 is out of order: layers go from the lowest up, each once");
    EXPECT_EQ(error_of([&](GlobalRouteData &d) { d.layers = {m1, v1, m3}; }), "layer V1 is a CUT layer, not a routing layer");
    EXPECT_EQ(error_of([&](GlobalRouteData &d) { d.layers = {m1, LayerId{}, m3}; }), "layers[1] isn't a layer");
}

// Wires join where they touch on one layer, and layers only through vias.
TEST_F(GlobalRoutes, CheckFindsPiecesThatArentConnected)
{
    const ReadView view = read();
    const auto error = [&](auto add) {
        ext::GlobalRouteBuilder route;
        route.add_wire(m2, {0, 1000}, {10000, 1000});
        add(route);
        const auto data = route.data(view.root(), layout, net, "test");
        return data ? std::string() : data.error();
    };
    const std::string apart = "wire 1 isn't connected to wire 0";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {10000, 1000}, {12000, 1000}); }), "") << "end to end";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {5000, 1000}, {5000, 3000}); }), "") << "a branch from the middle";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {5000, 0}, {5000, 3000}); }), "") << "crossing";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {2000, 1000}, {3000, 1000}); }), "") << "one along the other";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {10001, 1000}, {12000, 1000}); }), apart);
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {0, 1001}, {9000, 1001}); }), apart);
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {5000, 1001}, {5000, 3000}); }), apart);
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m3, {5000, 1000}, {5000, 3000}); }), apart) << "on another layer, with no via";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m3, {5000, 1000}, {5000, 3000}); r.add_via(m2, m3, {5000, 2000}); }), apart) << "a via off the first wire";
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m3, {5000, 0}, {5000, 3000}); r.add_via(m2, m3, {5000, 1000}); }), "") << "a via in the middle of both";
    EXPECT_EQ(error([&](auto &r) { r.add_via(m1, m2, {0, 1001}); }), "via 0 isn't connected to wire 0");
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m1, {0, 5000}, {10, 5000}); r.add_wire(m3, {0, 0}, {0, 5000}); r.add_via(m1, m3, {0, 5000}); r.add_via(m1, m3, {0, 1000}); }), "")
        << "a stack touches the layer it passes through";
    // Several on one line: a long one reaches past a short one after it.
    EXPECT_EQ(error([&](auto &r) { r.add_wire(m2, {1000, 1000}, {2000, 1000}); r.add_wire(m2, {9000, 1000}, {11000, 1000}); }), "");

    ext::GlobalRouteBuilder stack;
    stack.add_via(m1, m2, {0, 0});
    stack.add_via(m2, m3, {0, 0});
    EXPECT_TRUE(stack.data(view.root(), layout, net, "test").has_value()) << "vias alone, one above the other";
}

TEST_F(GlobalRoutes, ManyWiresAreCheckedQuickly)
{
    const ReadView view = read();
    // A comb: 20000 teeth on a spine, which comparing every pair would make
    // 4e8 comparisons of.
    ext::GlobalRouteBuilder comb;
    comb.add_wire(m2, {0, 0}, {20'000'000, 0});
    for (int64_t i = 0; i < 20'000; ++i)
        comb.add_wire(m2, {i * 1000, 0}, {i * 1000, 500});
    EXPECT_TRUE(comb.data(view.root(), layout, net, "test").has_value());
}

// Deleting a layer leaves its place in the list, so the others keep theirs.
TEST_F(GlobalRoutes, ADeletedLayerKeepsItsIndex)
{
    GlobalRouteId id;
    {
        WriteView view = write();
        id = bend(m1, m2, m3).create(view, layout, net, "test").value();
        ASSERT_TRUE(view.delete_layer(m2).has_value());
    }
    const ReadView view = read();
    const GlobalRouteData &data = *view.root().get_global_route(id);
    ASSERT_EQ(data.layers.size(), 3u);
    EXPECT_EQ(data.layers[2], m3);
    EXPECT_EQ(edit::check_global_route(view.root(), data), "layers[1] isn't a layer");
}

TEST_F(GlobalRoutes, UndoAndTheLayoutsDeletion)
{
    GlobalRouteId id;
    {
        WriteView view = write("route");
        id = bend(m1, m2, m3).create(view, layout, net, "test").value();
    }
    write().undo();
    EXPECT_EQ(read().root().get_global_route(id), nullptr);
    write().redo();
    ASSERT_NE(read().root().get_global_route(id), nullptr);
    EXPECT_EQ(read().root().get_global_route(id)->via_to, Ints{2});
    ASSERT_TRUE(write().delete_layout(layout).has_value());
    EXPECT_EQ(read().root().get_global_route(id), nullptr);
}

TEST_F(GlobalRoutes, WriteDbLeavesThemOut)
{
    {
        WriteView view = write();
        ASSERT_TRUE(bend(m1, m2, m3).create(view, layout, net, "test").has_value());
    }
    const auto path = test::scratch_path("global_routes.led");
    ASSERT_TRUE(write().write_db(path, false).has_value());
    test::SessionHelpers other;
    ASSERT_TRUE(other.write().read_db(path, false).has_value());
    std::filesystem::remove(path);
    const ReadView view = other.read();
    ASSERT_EQ(view.root().get_layout_ids().size(), 1u);
    EXPECT_TRUE(view.root().get_global_route_ids().empty());
}
