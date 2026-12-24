// A net's wires have its non-default rule's width, except where a DEF tapers
// them: after reading, linking, editing the net or rule, undo, write_def and
// write_db.

#include "session_test.hpp"
#include "../le_handle.hpp"
#include "../../database/wire_helpers.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <string>

namespace
{
    namespace fs = std::filesystem;
    using namespace le;
    using Widths = std::map<std::string, int64_t>;

    // What each piece of `route`'s regular wiring is, by its start point.
    Widths widths_of(const Root &root, const std::string &route_name)
    {
        Widths widths;
        for (const LayoutId layout : root.get_layout_ids())
        {
            const RouteId route = root.get_route_by_name(layout, route_name);
            const auto add = [&](const ShapeData &shape)
            {
                for (const Path &path : shape.paths)
                    widths[root.get_layer(shape.layer)->name + "@" + std::to_string(path.polygon.points.front().x)] = path.width;
            };
            for (const WireId id : root.get_route_wires(route))
                add(wire_to_shape(root, *root.get_wire(id)));
            for (const ShapeId id : root.get_route_shapes(route))
                add(*root.get_shape(id));
        }
        return widths;
    }

    struct WireRuleWidth : test::SessionTest
    {
        fs::path dir;
        TechnologyId technology;
        NonDefaultRuleId wide, wider;

        void SetUp() override
        {
            dir = test::scratch_path("le_wire_rule_width");
            fs::create_directories(dir);
            WriteView view = write();
            technology = view.create_technology({.database_units_microns = 1000}).value();
            view.create_layer({.technology = technology, .name = "M1", .type = "ROUTING", .width = 100}).value();
            view.create_layer({.technology = technology, .name = "M2", .type = "ROUTING", .width = 120}).value();
            wide = rule(view, "WIDE", 250); // M1 only
            wider = rule(view, "WIDER", 400);
        }
        void TearDown() override { fs::remove_all(dir); }

        NonDefaultRuleId rule(WriteView &view, const std::string &name, int64_t width)
        {
            const NonDefaultRuleId id = view.create_non_default_rule({.technology = technology, .name = name}).value();
            view.create_non_default_rule_layer({.non_default_rule = id, .layer_name = "M1", .width = width}).value();
            return id;
        }

        static std::string def_text(const std::string &sections)
        {
            return "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN top ;\nUNITS DISTANCE MICRONS 1000 ;\n" + sections + "END DESIGN\n";
        }
        bool read_text(const std::string &sections)
        {
            const fs::path path = dir / "in.def";
            std::ofstream(path) << def_text(sections);
            return write("read_def").read_def(path.string(), "lib").has_value();
        }
        static std::string net_entry(const std::string &body) { return "NETS 1 ;\n- clk " + body + " ;\nEND NETS\n"; }

        // The net of the Route "clk", made and linked.
        NetId linked_net()
        {
            const DesignId top = design_named("top");
            WriteView view = write("link");
            const SchematicId schematic = view.create_schematic({.design = top}).value();
            const NetId net = view.create_net({.schematic = schematic, .name = "clk"}).value();
            EXPECT_TRUE(view.link_unresolved_instances());
            return net;
        }
        Widths widths() { return widths_of(read().root(), "clk"); }
        LayoutId layout() { const DesignId id = design_named("top"); return read().root().get_design_layout(id); }
        std::string written_def()
        {
            const fs::path path = dir / "out.def";
            const LayoutId id = layout();
            EXPECT_TRUE(write().write_def(path.string(), id));
            std::ifstream in(path);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }
    };

    // Untapered M1 and M2, a TAPER, two TAPERRULEs, and a diagonal of each kind.
    const char *const kTapered = "+ ROUTED M1 ( 0 0 ) ( 900 0 ) NEW M2 ( 1000 0 ) ( 1900 0 ) NEW M1 TAPER ( 2000 0 ) ( 2900 0 )"
                                 " NEW M1 TAPERRULE WIDER ( 3000 0 ) ( 3900 0 ) NEW M2 TAPERRULE WIDER ( 4000 0 ) ( 4900 0 )"
                                 " NEW M1 ( 5000 0 ) ( 5900 900 ) NEW M1 TAPER ( 6000 0 ) ( 6900 900 )"
                                 " NEW M1 TAPERRULE WIDER ( 7000 0 ) ( 7900 900 ) NEW M1 ( 8000 0 ) ( 8900 0 ) + NONDEFAULTRULE WIDE";
    const Widths kTaperedWidths{{"M1@0", 250}, {"M2@1000", 120}, {"M1@2000", 100}, {"M1@3000", 400}, {"M2@4000", 120},
                                {"M1@5000", 250}, {"M1@6000", 100}, {"M1@7000", 400}, {"M1@8000", 250}};
}

TEST_F(WireRuleWidth, ReadDefUsesTheRuleTheTaperAndTheTaperRule)
{
    ASSERT_TRUE(read_text(net_entry(kTapered)));
    EXPECT_EQ(widths(), kTaperedWidths);
}

TEST_F(WireRuleWidth, ANetWithNoRuleHasTheLayersWidth)
{
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) NEW M1 TAPER ( 2000 0 ) ( 2900 0 )")));
    EXPECT_EQ(widths(), (Widths{{"M1@0", 100}, {"M1@2000", 100}}));
}

TEST_F(WireRuleWidth, SpecialWiringKeepsItsOwnWidth)
{
    ASSERT_TRUE(read_text("SPECIALNETS 1 ;\n- clk + ROUTED M1 100 ( 0 0 ) ( 900 0 ) NEW M1 250 ( 1000 0 ) ( 1900 0 ) ;\nEND SPECIALNETS\n" +
                          net_entry("+ ROUTED M1 ( 2000 0 ) ( 2900 0 ) + NONDEFAULTRULE WIDE")));
    const Widths as_read{{"M1@0", 100}, {"M1@1000", 250}, {"M1@2000", 250}};
    EXPECT_EQ(widths(), as_read);
    const NetId net = linked_net();
    ASSERT_TRUE(write("update_net").update_net(net, {.non_default_rule = wider}));
    EXPECT_EQ(widths(), (Widths{{"M1@0", 100}, {"M1@1000", 250}, {"M1@2000", 400}}));
}

TEST_F(WireRuleWidth, ViasHaveTheirPathsWidth)
{
    const ViaId via = write().create_via({.technology = technology, .name = "V"}).value();
    ASSERT_TRUE(via.valid());
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) V NEW M1 TAPER ( 2000 0 ) ( 2900 0 ) V + NONDEFAULTRULE WIDE")));
    const ReadView view = read();
    const Root &root = view.root();
    std::map<int64_t, int64_t> by_x;
    for (const WireId id : root.get_wire_ids())
        for (const ShapeVia &placed : wire_to_shape(root, *root.get_wire(id)).vias)
            by_x[placed.origin.x] = placed.width.value();
    EXPECT_EQ(by_x, (std::map<int64_t, int64_t>{{900, 250}, {2900, 100}}));
}

TEST_F(WireRuleWidth, WiresFollowTheNetsRuleAndTheRulesWidthAndUndo)
{
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) NEW M1 TAPER ( 2000 0 ) ( 2900 0 ) NEW M1 TAPERRULE WIDER ( 3000 0 ) ( 3900 0 )")));
    const auto expect = [&](int64_t plain, int64_t taper, int64_t taper_rule)
    { EXPECT_EQ(widths(), (Widths{{"M1@0", plain}, {"M1@2000", taper}, {"M1@3000", taper_rule}})); };
    const NetId net = linked_net();
    expect(100, 100, 400);

    ASSERT_TRUE(write("rule").update_net(net, {.non_default_rule = wide}));
    expect(250, 100, 400);
    ASSERT_TRUE(write().undo());
    expect(100, 100, 400);
    ASSERT_TRUE(write().redo());
    expect(250, 100, 400);

    const NonDefaultRuleLayerId wide_m1 = read().root().get_non_default_rule_layers(wide).at(0);
    ASSERT_TRUE(write("width").update_non_default_rule_layer(wide_m1, {.width = 300}));
    expect(300, 100, 400);
    const NonDefaultRuleLayerId wider_m1 = read().root().get_non_default_rule_layers(wider).at(0);
    ASSERT_TRUE(write("taper width").update_non_default_rule_layer(wider_m1, {.width = 500}));
    expect(300, 100, 500);

    // A deleted rule gives no width, for the net and for the taper.
    ASSERT_TRUE(write("delete").delete_non_default_rule(wide));
    expect(100, 100, 500);
    ASSERT_TRUE(write("delete").delete_non_default_rule(wider));
    expect(100, 100, 100);
    ASSERT_TRUE(write().undo());
    ASSERT_TRUE(write().undo());
    expect(300, 100, 500);

    ASSERT_TRUE(write("no rule").update_net(net, {.non_default_rule = NonDefaultRuleId{}}));
    expect(100, 100, 500);
}

TEST_F(WireRuleWidth, DeletingTheNetLeavesTheLayersWidthUntilUndone)
{
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) + NONDEFAULTRULE WIDE")));
    const NetId net = linked_net();
    ASSERT_TRUE(write("delete").delete_net(net));
    EXPECT_EQ(widths().at("M1@0"), 100);
    ASSERT_TRUE(write().undo());
    EXPECT_EQ(widths().at("M1@0"), 250);
}

TEST_F(WireRuleWidth, AnUnknownTaperRuleFailsTheRead)
{
    const fs::path path = dir / "bad.def";
    std::ofstream(path) << def_text(net_entry("+ ROUTED M1 TAPERRULE NONE ( 0 0 ) ( 900 0 ) NEW M1 TAPERRULE NONE ( 0 0 ) ( 0 900 )"));
    const auto failed = write().read_def(path.string(), "lib");
    ASSERT_FALSE(failed);
    EXPECT_NE(failed.error().find("NONDEFAULTRULE NONE of NET clk isn't defined"), std::string::npos) << failed.error();
    EXPECT_TRUE(read().root().get_wire_ids().empty());
}

TEST_F(WireRuleWidth, WriteDefKeepsTapersAndTheirWidths)
{
    ASSERT_TRUE(read_text(net_entry(kTapered)));
    const std::string def = written_def();
    EXPECT_NE(def.find("M1 TAPER ("), std::string::npos) << def;
    EXPECT_NE(def.find("M2 TAPERRULE WIDER ("), std::string::npos) << def;

    test::SessionHelpers fresh;
    {
        WriteView view = fresh.write();
        const TechnologyId tech = view.create_technology({.database_units_microns = 1000}).value();
        view.create_layer({.technology = tech, .name = "M1", .type = "ROUTING", .width = 100}).value();
        view.create_layer({.technology = tech, .name = "M2", .type = "ROUTING", .width = 120}).value();
    }
    ASSERT_TRUE(fresh.read_def((dir / "out.def").string(), "lib"));
    EXPECT_EQ(widths_of(fresh.read().root(), "clk"), kTaperedWidths);

    // A deleted taper rule leaves a TAPER, not the net's rule.
    ASSERT_TRUE(write("delete").delete_non_default_rule(wider));
    const std::string without = written_def();
    EXPECT_EQ(without.find("TAPERRULE"), std::string::npos) << without;
    EXPECT_NE(without.find("M2 TAPER ("), std::string::npos) << without;
}

TEST_F(WireRuleWidth, SurvivesSaveAndReload)
{
    ASSERT_TRUE(read_text(net_entry(kTapered)));
    linked_net();
    ASSERT_TRUE(write().write_db((dir / "saved.led").string()));
    test::SessionHelpers fresh;
    ASSERT_TRUE(fresh.write().read_db((dir / "saved.led").string()));
    EXPECT_EQ(widths_of(fresh.read().root(), "clk"), kTaperedWidths);
}

TEST_F(WireRuleWidth, EditingAWireKeepsItsTaperAndThatItFollowsTheRule)
{
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) NEW M1 TAPERRULE WIDER ( 3000 0 ) ( 3900 0 ) + NONDEFAULTRULE WIDE")));
    const ReadView view = read();
    const Root &root = view.root();
    for (const WireId id : root.get_wire_ids())
    {
        const WireData &wire = *root.get_wire(id);
        const std::optional<WireData> again = shape_to_wire(root, wire_to_shape(root, wire), wire.route);
        ASSERT_TRUE(again);
        EXPECT_EQ(again->is_taper, wire.is_taper);
        EXPECT_EQ(again->taper_rule, wire.taper_rule);
        EXPECT_TRUE(again->widths.empty());
        EXPECT_EQ(again->segments[0].width_index, 0);
    }
}

TEST_F(WireRuleWidth, UpdateWireSetsAndClearsATaper)
{
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 0 0 ) ( 900 0 ) + NONDEFAULTRULE WIDE")));
    const WireId wire = read().root().get_wire_ids().at(0);
    ASSERT_TRUE(write("taper").update_wire(wire, {.taper_rule = wider})); // is_taper left off
    EXPECT_EQ(widths().at("M1@0"), 400);
    EXPECT_NE(written_def().find("M1 TAPERRULE WIDER ("), std::string::npos);
    ASSERT_TRUE(write("taper").update_wire(wire, {.taper_rule = NonDefaultRuleId{}, .is_taper = true}));
    EXPECT_EQ(widths().at("M1@0"), 100);
    ASSERT_TRUE(write("taper").update_wire(wire, {.is_taper = false}));
    EXPECT_EQ(widths().at("M1@0"), 250);
    ASSERT_TRUE(write().undo());
    EXPECT_EQ(widths().at("M1@0"), 100);
}

TEST_F(WireRuleWidth, ARuleSetSinceTheLastRenderWidensWhatAClickHits)
{
    // 0.2 um per pixel, (0,0) um at pixel (0,100).
    ASSERT_TRUE(read_text(net_entry("+ ROUTED M1 ( 1000 5000 ) ( 11000 5000 )")));
    const NetId net = linked_net();
    const NonDefaultRuleId huge = [&] { WriteView view = write("rule"); return rule(view, "HUGE", 6000); }();
    ASSERT_TRUE(open_layout(design_named("top")));
    write().set_hierarchy_depth(1);
    write().set_viewport_size(100, 100);
    write().zoom(0.005 - 1.0, 0, 100);
    render();
    const auto click = [&]
    {
        write().clear_selection();
        write().mouse_down(20, 65); // (4,7) um, 2 um off the wire
        write().mouse_up(20, 65);
        return selection_count();
    };
    EXPECT_EQ(click(), 0);
    ASSERT_TRUE(write("update_net").update_net(net, {.non_default_rule = huge}));
    EXPECT_EQ(click(), 1);
    render();
    EXPECT_EQ(click(), 1);
    ASSERT_TRUE(write().undo());
    EXPECT_EQ(click(), 0);
}
