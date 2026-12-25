// A net's non-default rule and shield nets: set by update_net or a DEF, moved
// from Route to Net by `link`, and kept by write_def, write_db and undo.

#include "session_test.hpp"
#include "../le_handle.hpp"
#include "../../database/net_routing.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <filesystem>
#include <fstream>
#include <fmt/format.h>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <string>

namespace
{
    namespace fs = std::filesystem;
    using namespace le;

    struct NetRule : test::SessionTest
    {
        fs::path dir;
        TechnologyId technology;
        NonDefaultRuleId wide, wider;

        void SetUp() override
        {
            dir = test::scratch_path("le_net_rule");
            fs::create_directories(dir);
            WriteView view = write();
            technology = view.create_technology({.database_units_microns = 1000}).value();
            view.create_layer({.technology = technology, .name = "M1", .type = "ROUTING", .width = 100}).value();
            wide = rule(view, "WIDE", 250);
            wider = rule(view, "WIDER", 400);
        }
        void TearDown() override { fs::remove_all(dir); }

        NonDefaultRuleId rule(WriteView &view, const std::string &name, int64_t width)
        {
            const NonDefaultRuleId id = view.create_non_default_rule({.technology = technology, .name = name}).value();
            view.create_non_default_rule_layer({.non_default_rule = id, .layer_name = "M1", .width = width, .spacing = 150}).value();
            return id;
        }

        bool typed(const std::string &label, const std::function<bool()> &run)
        {
            write().begin_command(label);
            const bool ok = run();
            write().end_command(ok);
            return ok;
        }

        bool read_netlist(const std::string &text)
        {
            const fs::path path = dir / "in.v";
            std::ofstream(path) << text;
            const std::string paths[] = {path.string()};
            return typed("read_verilog", [&] { return write().read_verilog(paths, true, "lib").has_value(); });
        }

        // `nets` is the body of the NETS section, `count` entries.
        bool read_def_nets(const std::string &design, const std::string &nets, int count)
        {
            const fs::path path = dir / (design + ".def");
            std::ofstream(path) << "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN " << design
                                << " ;\nUNITS DISTANCE MICRONS 1000 ;\nNETS " << count << " ;\n" << nets << "END NETS\nEND DESIGN\n";
            return typed("read_def", [&] { return write().read_def(path.string(), "lib").has_value(); });
        }

        bool link()
        {
            return typed("link", [&] { return write().link_unresolved_instances().has_value(); });
        }
        bool set_rule(NetId net, NonDefaultRuleId to)
        {
            return typed("update_net", [&] { return write().update_net(net, {.non_default_rule = to}).has_value(); });
        }

        LayoutId layout(const std::string &design) { const DesignId id = design_named(design); return read().root().get_design_layout(id); }
        NetId net(const std::string &design, const std::string &name)
        {
            const DesignId id = design_named(design);
            const ReadView view = read();
            return view.root().get_net_by_name(view.root().get_design_schematic(id), name);
        }
        RouteId route(const std::string &design, const std::string &name)
        {
            const LayoutId id = layout(design);
            return read().root().get_route_by_name(id, name);
        }
        NonDefaultRuleId net_rule(NetId id) { return read().root().get_net(id)->non_default_rule; }
        NonDefaultRuleId route_rule(RouteId id) { return read().root().get_route(id)->non_default_rule; }

        using Names = std::vector<std::string>;
        bool set_shields(NetId net, const Names &names)
        {
            const CompactVector<std::string> to(names.begin(), names.end());
            return typed("update_net", [&] { return write().update_net(net, {.shield_nets = to}).has_value(); });
        }
        Names net_shields(NetId id)
        {
            const ReadView view = read();
            const auto &names = view.root().get_net(id)->shield_nets;
            return {names.begin(), names.end()};
        }
        Names route_shields(RouteId id)
        {
            const ReadView view = read();
            const auto &names = view.root().get_route(id)->shielded_by;
            return {names.begin(), names.end()};
        }

        std::string written_def(const std::string &design)
        {
            const fs::path path = dir / "out.def";
            const LayoutId id = layout(design);
            EXPECT_TRUE(write().write_def(path.string(), id));
            std::ifstream in(path);
            return std::string(std::istreambuf_iterator<char>(in), {});
        }
        // The NETS entry of `name` in `def`; empty if there is none.
        static std::string entry(const std::string &def, const std::string &name)
        {
            const size_t nets = def.find("\nNETS ");
            const size_t from = nets == std::string::npos ? nets : def.find("- " + name + "\n", nets);
            return from == std::string::npos ? "" : def.substr(from, def.find(';', from) - from);
        }
    };

    const char *const kNetlist = "module top (input clk, output q); BUF u (.A(clk), .Y(n)); endmodule\n";
}

TEST_F(NetRule, LinkMovesADefsRuleToTheNetAndUndoGivesItBack)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- clk + NONDEFAULTRULE WIDE ;\n- n ;\n", 2));
    const NetId clk = net("top", "clk");
    const RouteId clk_route = route("top", "clk");
    EXPECT_EQ(route_rule(clk_route), wide);
    EXPECT_FALSE(route_rule(route("top", "n")).valid());

    ASSERT_TRUE(typed("update_net", [&] { return write().update_net(clk, {.use = SignalUse::CLOCK}).has_value(); }));
    ASSERT_TRUE(link());
    EXPECT_EQ(net_rule(clk), wide);
    EXPECT_FALSE(route_rule(clk_route).valid());

    // Undoing past the edit made before linking must not lose the rule.
    ASSERT_TRUE(write().undo());
    ASSERT_TRUE(write().undo());
    EXPECT_FALSE(net_rule(clk).valid());
    EXPECT_EQ(route_rule(clk_route), wide);
    ASSERT_TRUE(write().redo());
    ASSERT_TRUE(write().redo());
    EXPECT_EQ(net_rule(clk), wide);
    EXPECT_FALSE(route_rule(clk_route).valid());
}

TEST_F(NetRule, ARuleClearedAfterLinkingStaysCleared)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- clk + NONDEFAULTRULE WIDE ;\n", 1));
    ASSERT_TRUE(link());
    const NetId clk = net("top", "clk");
    EXPECT_NE(entry(written_def("top"), "clk").find("NONDEFAULTRULE WIDE"), std::string::npos);
    ASSERT_TRUE(set_rule(clk, {}));
    ASSERT_TRUE(link());
    EXPECT_FALSE(net_rule(clk).valid());
    EXPECT_EQ(written_def("top").find("+ NONDEFAULTRULE"), std::string::npos);
}

TEST_F(NetRule, ANetsOwnRuleWinsOverTheDefs)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    const NetId clk = net("top", "clk");
    ASSERT_TRUE(set_rule(clk, wider));
    ASSERT_TRUE(read_def_nets("top", "- clk + NONDEFAULTRULE WIDE ;\n", 1));
    // Written before linking too, by the name.
    EXPECT_NE(entry(written_def("top"), "clk").find("NONDEFAULTRULE WIDER"), std::string::npos);
    ASSERT_TRUE(link());
    EXPECT_EQ(net_rule(clk), wider);
    EXPECT_EQ(route_rule(route("top", "clk")), wide);
    EXPECT_NE(entry(written_def("top"), "clk").find("NONDEFAULTRULE WIDER"), std::string::npos);
}

// One module placed twice has one Net per wire but a Route per placement.
TEST_F(NetRule, RoutesOfOneNetWithDifferentRulesKeepThem)
{
    ASSERT_TRUE(read_netlist("module mid; BUF b (.A(w), .Y(v)); endmodule\nmodule top; mid u1 (); mid u2 (); endmodule\n"));
    ASSERT_TRUE(read_def_nets("top",
                              "- u1/w + NONDEFAULTRULE WIDE ;\n- u2/w ;\n- u1/v + NONDEFAULTRULE WIDE ;\n- u2/v + NONDEFAULTRULE WIDE ;\n", 4));
    ASSERT_TRUE(link());
    EXPECT_FALSE(net_rule(net("mid", "w")).valid());
    EXPECT_EQ(net_rule(net("mid", "v")), wide);
    const std::string def = written_def("top");
    EXPECT_NE(entry(def, "u1/w").find("NONDEFAULTRULE WIDE"), std::string::npos) << def;
    EXPECT_EQ(entry(def, "u2/w").find("NONDEFAULTRULE"), std::string::npos) << def;
    EXPECT_NE(entry(def, "u1/v").find("NONDEFAULTRULE WIDE"), std::string::npos) << def;
    EXPECT_NE(entry(def, "u2/v").find("NONDEFAULTRULE WIDE"), std::string::npos) << def;

    // The net's own rule covers both once it is set.
    ASSERT_TRUE(set_rule(net("mid", "w"), wider));
    const std::string after = written_def("top");
    EXPECT_NE(entry(after, "u1/w").find("NONDEFAULTRULE WIDER"), std::string::npos) << after;
    EXPECT_NE(entry(after, "u2/w").find("NONDEFAULTRULE WIDER"), std::string::npos) << after;
}

TEST_F(NetRule, ADefNamingAnUnknownRuleFailsAndLeavesNothing)
{
    const std::string nets = "- a + NONDEFAULTRULE LATER ;\n- b + NONDEFAULTRULE LATER ;\n- c + NONDEFAULTRULE OTHER ;\n";
    const fs::path path = dir / "top.def";
    ASSERT_FALSE(read_def_nets("top", nets, 3));
    EXPECT_FALSE(design_named("top").valid());
    const auto failed = write().read_def(path.string(), "lib");
    ASSERT_FALSE(failed);
    EXPECT_NE(failed.error().find("LATER"), std::string::npos) << failed.error();

    // Defining the rules lets the same file be read.
    {
        WriteView view = write();
        rule(view, "LATER", 300);
        rule(view, "OTHER", 300);
    }
    EXPECT_TRUE(read_def_nets("top", nets, 3));
}

TEST_F(NetRule, WriteDefKeepsRulesOfNetsWithNoRouteOrOnlySpecialWiring)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- q ;\n", 1));
    ASSERT_TRUE(set_rule(net("top", "clk"), wide));
    ASSERT_TRUE(set_rule(net("top", "q"), wider));
    ASSERT_TRUE(link());
    // A voltage puts q in SPECIALNETS, which has no NONDEFAULTRULE.
    const RouteId q_route = route("top", "q");
    ASSERT_TRUE(write().update_route(q_route, {.voltage = 0.8}));
    const std::string def = written_def("top");
    EXPECT_NE(def.find("SPECIALNETS 1"), std::string::npos) << def;
    EXPECT_NE(entry(def, "clk").find("NONDEFAULTRULE WIDE"), std::string::npos) << def;
    EXPECT_NE(entry(def, "q").find("NONDEFAULTRULE WIDER"), std::string::npos) << def;
    EXPECT_EQ(entry(def, "n"), "") << def;

    // A new session, with nothing but the DEF, has the rules and widths.
    test::SessionHelpers fresh;
    ASSERT_TRUE(fresh.read_def((dir / "out.def").string(), "lib"));
    const DesignId top = fresh.design_named("top");
    const ReadView view = fresh.read();
    const Root &root = view.root();
    const RouteData *clk = root.get_route(root.get_route_by_name(root.get_design_layout(top), "clk"));
    ASSERT_NE(clk, nullptr);
    const NonDefaultRuleId read_back = routing_rule(root, *clk);
    ASSERT_TRUE(read_back.valid());
    EXPECT_EQ(root.get_non_default_rule(read_back)->name, "WIDE");
    const NonDefaultRuleLayerData *layer = root.get_non_default_rule_layer(root.get_non_default_rule_layers(read_back).at(0));
    EXPECT_EQ(layer->width, 250);
    EXPECT_EQ(layer->spacing, 150);
}

// NONDEFAULTRULES lengths are DEF database units, like every other DEF length.
TEST_F(NetRule, ReadsAnotherToolsRuleLengthsInDatabaseUnits)
{
    // From the ISPD 2014 placement contest's floorplan.def, whose organizers
    // give metal1's width and spacing as 0.1 um.
    const auto contest = [&](int units)
    {
        const fs::path path = dir / fmt::format("contest_{}.def", units);
        std::ofstream(path) << "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN top" << units << " ;\nUNITS DISTANCE MICRONS " << units
                            << " ;\nNONDEFAULTRULES 1 ;\n   - EM_NDR" << units << "\n      + HARDSPACING\n      + LAYER metal1  WIDTH 100  SPACING 100\n"
                            << "      + LAYER metal2  WIDTH 200  SPACING 150 DIAGWIDTH 250 WIREEXT 50 ;\nEND NONDEFAULTRULES\nEND DESIGN\n";
        return path.string();
    };
    const auto layer = [&](const std::string &rule_name, size_t index)
    {
        const ReadView view = read();
        const Root &root = view.root();
        return *root.get_non_default_rule_layer(root.get_non_default_rule_layers(root.get_non_default_rule_by_name(rule_name)).at(index));
    };
    ASSERT_TRUE(write().read_def(contest(1000), "lib"));
    EXPECT_EQ(layer("EM_NDR1000", 0).width, 100);
    EXPECT_EQ(layer("EM_NDR1000", 0).spacing, 100);
    EXPECT_EQ(layer("EM_NDR1000", 1).width, 200);
    EXPECT_EQ(layer("EM_NDR1000", 1).spacing, 150);

    // At 2000 units per micron, onto a technology with 1000.
    ASSERT_TRUE(write().read_def(contest(2000), "lib"));
    EXPECT_EQ(layer("EM_NDR2000", 0).width, 50);
    EXPECT_EQ(layer("EM_NDR2000", 1).width, 100);
    EXPECT_EQ(layer("EM_NDR2000", 1).spacing, 75);
    EXPECT_EQ(layer("EM_NDR2000", 1).diag_width, 125);
    EXPECT_EQ(layer("EM_NDR2000", 1).wire_extension, 25);

    const std::string def = written_def("top1000");
    EXPECT_NE(def.find("+ LAYER metal2  WIDTH 200  DIAGWIDTH 250  SPACING 150  WIREEXT 50 "), std::string::npos) << def;
}

TEST_F(NetRule, ADefRuleWidthBelowOneDatabaseUnitFails)
{
    const auto read_width = [&](const std::string &width)
    {
        const fs::path path = dir / "width.def";
        std::ofstream(path) << "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN top ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                            << "NONDEFAULTRULES 1 ;\n- NEW + LAYER M1 WIDTH " << width << " ;\nEND NONDEFAULTRULES\nEND DESIGN\n";
        return write().read_def(path.string(), "lib");
    };
    for (const char *width : {"0.21", "0.6", "0"})
    {
        const auto failed = read_width(width);
        ASSERT_FALSE(failed) << width;
        EXPECT_NE(failed.error().find("database units, not microns"), std::string::npos) << failed.error();
        EXPECT_FALSE(read().root().get_non_default_rule_by_name("NEW").valid()) << width;
    }
    EXPECT_TRUE(read_width("210"));
}

TEST_F(NetRule, WriteDefRefusesARuleWidthOfZero)
{
    ASSERT_TRUE(read_def_nets("top", "- a ;\n", 1));
    {
        WriteView view = write();
        rule(view, "NOTHING", 0);
    }
    const LayoutId id = layout("top");
    EXPECT_FALSE(write().write_def((dir / "zero.def").string(), id));
}

TEST_F(NetRule, WriteDefGivesARuleLayerWithNoWidthTheLayersDefault)
{
    ASSERT_TRUE(read_def_nets("top", "- a ;\n", 1));
    const auto spacing_only = [&](const std::string &name, const std::string &layer)
    {
        WriteView view = write();
        const NonDefaultRuleId id = view.create_non_default_rule({.technology = technology, .name = name}).value();
        view.create_non_default_rule_layer({.non_default_rule = id, .layer_name = layer, .spacing = 200}).value();
    };
    spacing_only("APART", "M1");
    const std::string def = written_def("top");
    EXPECT_NE(def.find("LAYER M1  WIDTH 100  SPACING 200"), std::string::npos) << def;
    spacing_only("NOWHERE", "M9");
    const LayoutId id = layout("top");
    EXPECT_FALSE(write().write_def((dir / "bad.def").string(), id));
}

TEST_F(NetRule, SurvivesSaveAndReload)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- n + NONDEFAULTRULE WIDER ;\n", 1));
    ASSERT_TRUE(set_rule(net("top", "clk"), wide));
    ASSERT_TRUE(write().write_db((dir / "saved.led").string()));

    test::SessionHelpers fresh;
    ASSERT_TRUE(fresh.write().read_db((dir / "saved.led").string()));
    const DesignId top = fresh.design_named("top");
    const ReadView view = fresh.read();
    const Root &root = view.root();
    const NetData *clk = root.get_net(root.get_net_by_name(root.get_design_schematic(top), "clk"));
    ASSERT_NE(root.get_non_default_rule(clk->non_default_rule), nullptr);
    EXPECT_EQ(root.get_non_default_rule(clk->non_default_rule)->name, "WIDE");
    const RouteData *n = root.get_route(root.get_route_by_name(root.get_design_layout(top), "n"));
    ASSERT_NE(root.get_non_default_rule(n->non_default_rule), nullptr);
    EXPECT_EQ(root.get_non_default_rule(n->non_default_rule)->name, "WIDER");
}

TEST_F(NetRule, ADeletedRuleIsNoRuleUntilUndone)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- clk ;\n", 1));
    ASSERT_TRUE(link());
    ASSERT_TRUE(set_rule(net("top", "clk"), wide));
    ASSERT_TRUE(typed("delete", [&] { return write().delete_non_default_rule(wide).has_value(); }));
    EXPECT_EQ(written_def("top").find("+ NONDEFAULTRULE"), std::string::npos);
    EXPECT_FALSE(set_rule(net("top", "n"), wide));
    ASSERT_TRUE(write().undo());
    EXPECT_NE(entry(written_def("top"), "clk").find("NONDEFAULTRULE WIDE"), std::string::npos);
}

// Extractors redo only what the change log names.
TEST_F(NetRule, EveryChangeToANetsRuleIsLogged)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    const NetId clk = net("top", "clk");
    const auto logged = [&](ChangeKlass klass, const std::function<void()> &change)
    {
        const uint64_t since = read().root().change_log().end_sequence();
        change();
        bool found = false;
        const ReadView view = read();
        EXPECT_TRUE(view.root().change_log().covers(since));
        view.root().change_log().for_each_since(since, [&](const ChangeLogEntry &entry) { found = found || entry.klass == klass; });
        return found;
    };
    EXPECT_TRUE(logged(ChangeKlass::Net, [&] { ASSERT_TRUE(set_rule(clk, wide)); }));
    EXPECT_TRUE(logged(ChangeKlass::Net, [&] { ASSERT_TRUE(write().undo()); }));
    EXPECT_TRUE(logged(ChangeKlass::Net, [&] { ASSERT_TRUE(set_shields(clk, {"VSS"})); }));
    EXPECT_TRUE(logged(ChangeKlass::NonDefaultRule, [&] { ASSERT_TRUE(write().update_non_default_rule(wide, {.hard_spacing = true})); }));
    const NonDefaultRuleLayerId layer = read().root().get_non_default_rule_layers(wide).at(0);
    EXPECT_TRUE(logged(ChangeKlass::NonDefaultRuleLayer, [&] { ASSERT_TRUE(write().update_non_default_rule_layer(layer, {.width = 300})); }));
}

TEST_F(NetRule, ShieldNetsMoveToTheNetAndUndoGivesThemBack)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- clk + SHIELDNET VSS + SHIELDNET VDD + SHIELDNET VSS ;\n- n ;\n", 2));
    const NetId clk = net("top", "clk");
    const RouteId clk_route = route("top", "clk");
    EXPECT_EQ(route_shields(clk_route), (Names{"VSS", "VDD"}));
    EXPECT_EQ(route_shields(route("top", "n")), Names{});
    ASSERT_TRUE(link());
    EXPECT_EQ(net_shields(clk), (Names{"VDD", "VSS"}));
    EXPECT_EQ(route_shields(clk_route), Names{});
    EXPECT_FALSE(net_rule(clk).valid());
    ASSERT_TRUE(write().undo());
    EXPECT_EQ(net_shields(clk), Names{});
    EXPECT_EQ(route_shields(clk_route), (Names{"VSS", "VDD"}));
    ASSERT_TRUE(write().redo());

    // Cleared after linking, they stay cleared.
    ASSERT_TRUE(set_shields(clk, {}));
    ASSERT_TRUE(link());
    EXPECT_EQ(written_def("top").find("SHIELDNET"), std::string::npos);
}

TEST_F(NetRule, RoutesOfOneNetWithDifferentShieldsKeepThem)
{
    ASSERT_TRUE(read_netlist("module mid; BUF b (.A(w), .Y(v)); endmodule\nmodule top; mid u1 (); mid u2 (); endmodule\n"));
    // The order they are listed in is no difference.
    ASSERT_TRUE(read_def_nets("top",
                              "- u1/w + SHIELDNET VSS ;\n- u2/w ;\n"
                              "- u1/v + SHIELDNET VSS + SHIELDNET VDD ;\n- u2/v + SHIELDNET VDD + SHIELDNET VSS ;\n", 4));
    ASSERT_TRUE(link());
    EXPECT_EQ(net_shields(net("mid", "w")), Names{});
    EXPECT_EQ(route_shields(route("top", "u1/w")), Names{"VSS"});
    EXPECT_EQ(net_shields(net("mid", "v")), (Names{"VDD", "VSS"}));
    ASSERT_TRUE(set_shields(net("mid", "w"), {"VDD"}));
    const std::string def = written_def("top");
    EXPECT_NE(entry(def, "u1/w").find("SHIELDNET VDD"), std::string::npos) << def;
    EXPECT_NE(entry(def, "u2/w").find("SHIELDNET VDD"), std::string::npos) << def;
}

TEST_F(NetRule, ShieldNetsSurviveDefAndSaveAndReload)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    ASSERT_TRUE(read_def_nets("top", "- q + SHIELDNET VDD ;\n- n ;\n", 2));
    ASSERT_TRUE(set_shields(net("top", "clk"), {"VSS"})); // no Route
    ASSERT_TRUE(set_rule(net("top", "clk"), wide));
    ASSERT_TRUE(set_shields(net("top", "n"), {"VSS", "VDD"})); // not linked yet
    const auto shields = [](const std::string &text)
    {
        size_t count = 0;
        for (size_t at = text.find("SHIELDNET"); at != std::string::npos; at = text.find("SHIELDNET", at + 1))
            ++count;
        return count;
    };
    const std::string def = written_def("top");
    EXPECT_NE(entry(def, "clk").find("NONDEFAULTRULE WIDE"), std::string::npos) << def;
    EXPECT_NE(entry(def, "clk").find("SHIELDNET VSS"), std::string::npos) << def;
    EXPECT_EQ(shields(entry(def, "n")), 2u) << def;
    EXPECT_EQ(shields(def), 4u) << def;
    ASSERT_TRUE(write().write_db((dir / "saved.led").string()));

    test::SessionHelpers from_def, from_db;
    ASSERT_TRUE(from_def.read_def((dir / "out.def").string(), "lib"));
    ASSERT_TRUE(from_db.write().read_db((dir / "saved.led").string()));
    {
        const DesignId top = from_def.design_named("top");
        const ReadView view = from_def.read();
        const Root &root = view.root();
        const RouteData *n = root.get_route(root.get_route_by_name(root.get_design_layout(top), "n"));
        ASSERT_NE(n, nullptr);
        EXPECT_EQ(Names(n->shielded_by.begin(), n->shielded_by.end()), (Names{"VSS", "VDD"}));
    }
    const DesignId top = from_db.design_named("top");
    const ReadView view = from_db.read();
    const Root &root = view.root();
    const NetData *n = root.get_net(root.get_net_by_name(root.get_design_schematic(top), "n"));
    ASSERT_NE(n, nullptr);
    EXPECT_EQ(Names(n->shield_nets.begin(), n->shield_nets.end()), (Names{"VSS", "VDD"}));
    const RouteData *q = root.get_route(root.get_route_by_name(root.get_design_layout(top), "q"));
    ASSERT_NE(q, nullptr);
    EXPECT_EQ(Names(q->shielded_by.begin(), q->shielded_by.end()), Names{"VDD"});
}

TEST_F(NetRule, BadShieldNetsAreRefused)
{
    ASSERT_TRUE(read_netlist(kNetlist));
    const NetId clk = net("top", "clk");
    ASSERT_TRUE(set_shields(clk, {"VSS"}));
    EXPECT_FALSE(set_shields(clk, {"clk"}));
    EXPECT_FALSE(set_shields(clk, {""}));
    EXPECT_FALSE(set_shields(clk, {"VDD", "VDD"}));
    EXPECT_EQ(net_shields(clk), Names{"VSS"});
    const SchematicId schematic = read().root().get_net(clk)->schematic;
    EXPECT_FALSE(write().create_net({.schematic = schematic, .name = "x", .shield_nets = {"x"}}));
}

// Shield nets are names, which must follow the net they name.
TEST_F(NetRule, RenamingAShieldNetRenamesItWhereItShields)
{
    ASSERT_TRUE(read_netlist("module top (input clk, inout VSS); BUF u (.A(clk), .Y(n), .G(VSS)); endmodule\n"));
    ASSERT_TRUE(read_def_nets("top", "- n + SHIELDNET VDD + SHIELDNET VSS ;\n- VSS ;\n", 2));
    const NetId clk = net("top", "clk"), vss = net("top", "VSS");
    const RouteId n = route("top", "n"), vss_route = route("top", "VSS");
    ASSERT_TRUE(set_shields(clk, {"VSS", "VDD"}));
    ASSERT_TRUE(write().update_route(vss_route, {.shield_nets = CompactVector<std::string>{"VSS"}}));
    const auto own_shields = [&]
    {
        const ReadView view = read();
        return view.root().get_route(vss_route)->shield_nets[0];
    };

    ASSERT_TRUE(typed("rename", [&] { return write().rename_net(vss, "GND").has_value(); }));
    EXPECT_EQ(net_shields(clk), (Names{"GND", "VDD"}));
    EXPECT_EQ(route_shields(n), (Names{"VDD", "GND"}));
    EXPECT_EQ(own_shields(), "GND");
    ASSERT_TRUE(write().undo());
    EXPECT_EQ(net_shields(clk), (Names{"VSS", "VDD"}));
    EXPECT_EQ(route_shields(n), (Names{"VDD", "VSS"}));
    EXPECT_EQ(own_shields(), "VSS");
    ASSERT_TRUE(write().redo());
    EXPECT_EQ(net_shields(clk), (Names{"GND", "VDD"}));
}
