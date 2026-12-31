#include "session_test.hpp"
#include "../le_handle.hpp"
#include "../../io/native_format.hpp"
#include <filesystem>
#include <gtest/gtest.h>
#include "../../test_support/scratch_dir.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include <unistd.h>

// write_db / read_db / db_info - the native database file through the
// views: session state after a load, the empty-session rule, and the
// unsaved-changes flag.

namespace
{
    namespace fs = std::filesystem;

    using le::test::fixture_path;

    // db_info's description, or "error: " and why.
    std::string db_info_text(const std::string &path)
    {
        const auto info = le::db_info(path);
        return info ? *info : "error: " + info.error();
    }

    // migrate_db's summary, or "error: " and why.
    std::string migrate_db_text(const std::string &in, const std::string &out)
    {
        const auto summary = le::migrate_db(in, out);
        return summary ? *summary : "error: " + summary.error();
    }

    struct NativeDbApi : public ::testing::Test
    {
        void SetUp() override
        {
            dir = le::test::scratch_path("le_native_db_api");
            fs::create_directories(dir);
            path = (dir / "testcell.led").string();
            ASSERT_TRUE(source.read_lef(fixture_path("testcell.lef").c_str(), "testcell"));
            ASSERT_TRUE(source.read_def(fixture_path("testcell.def").c_str(), "testcell"));
        }
        void TearDown() override
        {
            fs::remove_all(dir);
        }

        fs::path dir;
        std::string path;
        le::test::SessionHelpers source;
    };
}

TEST_F(NativeDbApi, WriteThenReadIntoAFreshSessionRestoresTheDesign)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());

    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
    EXPECT_EQ(static_cast<int>(loaded.design_count()), static_cast<int>(source.design_count()));
    EXPECT_EQ(loaded.read().layer_rows().size(), source.read().layer_rows().size());
    ASSERT_EQ(loaded.library_design_count(0), 1);
    const le::test::SessionHelpers::DesignInfo design = loaded.library_design_at(0, 0);
    EXPECT_NE(design.abstract_id.index, UINT32_MAX);
    EXPECT_NE(design.layout_id.index, UINT32_MAX);

    // A freshly loaded file is saved, with nothing to undo.
    EXPECT_EQ(loaded.read().has_unsaved_database(), 0);
    EXPECT_EQ(loaded.read().can_undo(), 0);
}

TEST_F(NativeDbApi, ReadingForgetsWhatTheSchematicViewShowed)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    // Ids start over in what is read, so one kept would name another object.
    le::test::SessionHelpers loaded;
    le::schematic::Contents contents(le::SchematicId{0, 0});
    contents.add(le::OccurrenceOf<le::InstanceId>{{0, 0}, {}});
    loaded.write().set_schematic_contents(contents);
    EXPECT_EQ(loaded.read().schematic_contents(), contents);
    ASSERT_TRUE(loaded.write().read_db(path).has_value());
    EXPECT_EQ(loaded.read().schematic_contents(), le::schematic::Contents());
}

TEST_F(NativeDbApi, WriteSavesPendingEdits)
{
    source.write().create_library({.name = "EDITLIB"}).value_or(le::LibraryId{});
    EXPECT_EQ(source.read().has_unsaved_database(), 1);
    EXPECT_FALSE(source.write().write_db((dir / "no_such_dir" / "x.led").string(), true).has_value());
    EXPECT_EQ(source.read().has_unsaved_database(), 1); // a failed write saves nothing
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    EXPECT_EQ(source.read().has_unsaved_database(), 0);
}

TEST_F(NativeDbApi, ReadIntoANonEmptySessionFailsAndChangesNothing)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    const int32_t designs = static_cast<int>(source.design_count());
    EXPECT_FALSE(source.write().read_db(path, true).has_value());
    EXPECT_EQ(static_cast<int>(source.design_count()), designs);
}

// Deleting an object deletes everything it owns, single children (a Design's
// Schematic, Layout and Abstract, a Layout's die area, a Via's FOREIGN) as
// well as lists of them: with the Libraries and Technologies gone, nothing is
// left for write_db to save or to keep read_db from loading.
TEST(DeleteCascade, DeletingTheLibrariesAndTechnologiesLeavesAnEmptyDatabase)
{
    le::test::SessionHelpers session;
    ASSERT_TRUE(session.read_lef(std::string(LEFDEF_TEST_DIR) + "/complete.5.8.lef", "cells"));
    ASSERT_TRUE(session.read_lef(fixture_path("testcell.lef"), "cells"));
    ASSERT_TRUE(session.read_def(fixture_path("testcell.def"), "cells"));
    ASSERT_TRUE(session.read_def(fixture_path("via_route.def"), "cells"));
    const std::string netlist[] = {std::string(IO_TEST_FIXTURES_DIR) + "/hier_netlist.v"};
    ASSERT_TRUE(session.write().read_verilog(netlist, true, "netlist"));

    const auto counts = [&]
    {
        const le::ReadView view = session.read();
        const le::Root &root = view.root();
        return std::vector<std::size_t>{root.get_design_size(), root.get_schematic_size(), root.get_layout_size(), root.get_abstract_size(), root.get_net_size(),
                                        root.get_instance_size(), root.get_terminal_size(), root.get_shape_size(), root.get_foreign_size(),
                                        root.get_via_rule_reference_size(), root.get_array_spacing_size(), root.get_route_size()};
    };
    const std::vector<std::size_t> before = counts();
    EXPECT_EQ(std::ranges::count(before, 0u), 0) << "the files hold none of one of these";
    const auto delete_all = [&]
    {
        le::WriteView view = session.write("delete everything");
        for (const le::LibraryId id : view.root().get_library_ids())
            ASSERT_TRUE(view.delete_library(id));
        for (const le::TechnologyId id : view.root().get_technology_ids())
            ASSERT_TRUE(view.delete_technology(id));
    };
    delete_all();
    EXPECT_TRUE(session.read().database_is_empty());

    ASSERT_TRUE(session.write().undo().value());
    EXPECT_EQ(counts(), before);
    ASSERT_TRUE(session.write().redo().value());
    EXPECT_TRUE(session.read().database_is_empty());
}

TEST_F(NativeDbApi, ADeletedDesignLeavesNothingInTheFile)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    le::test::SessionHelpers edited;
    ASSERT_TRUE(edited.write().read_db(path, true).has_value()); // opens its Layout
    const le::DesignId design = edited.library_design_at(0, 0).id;
    // One, then a list of them: two code paths.
    ASSERT_TRUE(edited.write("delete").delete_design(design));
    EXPECT_EQ(edited.read().root().get_layout_size(), 0u);
    ASSERT_TRUE(edited.write().undo().value());
    EXPECT_EQ(edited.read().root().get_layout_size(), 1u);
    const le::DesignId designs[] = {design};
    ASSERT_TRUE(edited.write("delete").delete_design_batch(designs));
    EXPECT_EQ(edited.read().root().get_layout_size(), 0u);
    EXPECT_EQ(edited.read().root().get_abstract_size(), 0u);
    EXPECT_EQ(edited.read().root().get_shape_size(), 0u);

    ASSERT_TRUE(edited.write().write_db(path, true).has_value());
    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
    EXPECT_EQ(loaded.read().root().get_shape_size(), 0u);
    EXPECT_EQ(loaded.library_design_count(0), 0);
}

TEST_F(NativeDbApi, MissingOrCorruptFilesFail)
{
    le::test::SessionHelpers loaded;
    EXPECT_FALSE(loaded.write().read_db((dir / "absent.led").string(), true).has_value());
    EXPECT_FALSE(loaded.write().read_db(fixture_path("testcell.def"), true).has_value());
    EXPECT_EQ(static_cast<int>(loaded.design_count()), 0);
}

TEST_F(NativeDbApi, WriteFailureIsReported)
{
    EXPECT_FALSE(source.write().write_db((dir / "no_such_dir" / "x.led").string(), true).has_value());
    EXPECT_FALSE(source.write().write_db("", true).has_value());
}

TEST_F(NativeDbApi, DbInfoDescribesTheFile)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    const std::string info = db_info_text(path);
    EXPECT_NE(info.find("same schema"), std::string::npos) << info;
    EXPECT_NE(info.find("Technology"), std::string::npos) << info;
    EXPECT_NE(info.find("Layout"), std::string::npos) << info;
    EXPECT_NE(info.find("migrations to run: none"), std::string::npos) << info;

    const std::string missing = db_info_text((dir / "absent.led").string());
    EXPECT_EQ(missing.rfind("error: ", 0), 0u) << missing;
}

// migrate_db rewrites a file without touching any session's database.
TEST_F(NativeDbApi, MigrateDbRewritesAFile)
{
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    const std::string out = (dir / "migrated.led").string();
    const std::string summary = migrate_db_text(path, out);
    EXPECT_EQ(summary.rfind("migrated " + path, 0), 0u) << summary;
    EXPECT_NE(std::string(db_info_text(out)).find("session: yes"), std::string::npos);

    le::test::SessionHelpers loaded;
    EXPECT_TRUE(loaded.write().read_db(out, true).has_value());
    EXPECT_EQ(static_cast<int>(loaded.design_count()), static_cast<int>(source.design_count()));

    EXPECT_EQ(std::string(migrate_db_text((dir / "absent.led").string(), out)).rfind("error: ", 0), 0u);
    EXPECT_EQ(std::string(migrate_db_text(path, "")).rfind("error: ", 0), 0u);
}

// The session saved beside the database: the open view, viewport, current
// objects and layer/purpose/filter visibility come back with the file.
TEST_F(NativeDbApi, TheSessionComesBackWithTheFile)
{
    ASSERT_TRUE(source.open_layout(source.design_at(source.design_count() - 1)));
    source.handle->set_pan(le::Point{1234, -567});
    source.handle->set_scale(0.125);
    source.write().set_view_flip(le::ViewFlip::VERTICAL);
    source.write().set_layer_visible("M1", false);
    source.write().set_layer_selectable("M1", 0);
    const auto routes = le::purpose_from_label("route");
    ASSERT_TRUE(routes.has_value());
    source.write().set_purpose_visible(*routes, 0);
    source.write().set_object_filter_visible(le::ObjectFilter::ROUTE_USE, "CLOCK", 0);
    source.write().set_object_filter_visible(le::ObjectFilter::ROUTE_SHAPE, "FOLLOWPIN", 0);
    source.write().set_object_filter_selectable(le::ObjectFilter::ROUTING_STATUS, "FIXED", 0);
    source.write().set_object_filter_visible(le::ObjectFilter::PLACEMENT_STATUS, "COVER", 0);
    const le::LayoutId layout = source.handle->current_layout();
    ASSERT_TRUE(source.handle->root.get_layout(layout));
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    EXPECT_EQ(source.read().db_path(), path);

    le::test::SessionHelpers loaded;
    EXPECT_TRUE(loaded.read().database_is_empty());
    ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
    EXPECT_FALSE(loaded.read().database_is_empty());
    EXPECT_EQ(loaded.read().db_path(), path);
    ASSERT_TRUE(loaded.handle->root.get_layout(loaded.handle->current_layout()));
    EXPECT_EQ(loaded.handle->root.get_layout(loaded.handle->current_layout())->design, source.handle->root.get_layout(layout)->design);
    EXPECT_EQ(loaded.handle->current_layout_id, loaded.handle->current_layout());
    EXPECT_EQ(loaded.handle->pan().x, 1234);
    EXPECT_EQ(loaded.handle->pan().y, -567);
    EXPECT_DOUBLE_EQ(loaded.handle->scale(), 0.125);
    EXPECT_EQ(loaded.read().view().flip, le::ViewFlip::VERTICAL);
    EXPECT_FALSE(loaded.read().layer_visible("M1"));
    EXPECT_EQ(loaded.read().layer_selectable("M1"), 0);
    EXPECT_EQ(loaded.read().purpose_visible(*routes), 0);
    EXPECT_EQ(loaded.read().object_filter_visible(le::ObjectFilter::ROUTE_USE, "CLOCK"), 0);
    EXPECT_EQ(loaded.read().object_filter_visible(le::ObjectFilter::ROUTE_SHAPE, "FOLLOWPIN"), 0);
    EXPECT_EQ(loaded.read().object_filter_selectable(le::ObjectFilter::ROUTING_STATUS, "FIXED"), 0);
    EXPECT_EQ(loaded.read().object_filter_visible(le::ObjectFilter::PLACEMENT_STATUS, "COVER"), 0);
    EXPECT_EQ(loaded.read().has_unsaved_database(), 0) << "restoring the session isn't an edit";

    // Read without the session: the defaults.
    le::test::SessionHelpers without_session;
    ASSERT_TRUE(without_session.write().read_db(path, false).has_value());
    EXPECT_FALSE(without_session.handle->root.get_layout(without_session.handle->current_layout()));
    EXPECT_TRUE(without_session.read().purpose_visible(*routes));
    EXPECT_EQ(without_session.read().view().flip, le::ViewFlip::NONE);
}

// A script opens a design and saves it with no window: whoever loads the file
// sees the design framed.
TEST_F(NativeDbApi, AFitWaitingForAViewportComesBackWithTheFile)
{
    ASSERT_TRUE(source.open_layout(source.design_at(source.design_count() - 1)));
    const auto framed = [&](le::test::SessionHelpers &session) {
        session.write().set_viewport_size(400, 300);
        const le::ViewState view = session.read().view();
        return std::tuple(view.scale, view.visible_area.ll.x, view.visible_area.ll.y);
    };
    const le::Rect area{.ll = {100, 200}, .ur = {1100, 700}};
    for (const bool boundary : {true, false})
    {
        source.write().set_viewport_size(0, 0);
        if (boundary)
            source.write().fit_view(10);
        else
            source.write().fit_rect(area, 10);
        ASSERT_TRUE(source.write().write_db(path, true).has_value());

        le::test::SessionHelpers loaded;
        ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
        // A window already open has a size when the file is read.
        le::test::SessionHelpers windowed;
        windowed.write().set_viewport_size(400, 300);
        ASSERT_TRUE(windowed.write().read_db(path, true).has_value());

        const auto expected = framed(source);
        EXPECT_NE(std::get<0>(expected), 1.0);
        EXPECT_EQ(framed(loaded), expected);
        EXPECT_EQ(framed(windowed), expected);
    }

    // Once shown, the view is saved as it is.
    ASSERT_TRUE(source.write().write_db(path, true).has_value());
    le::test::SessionHelpers shown;
    ASSERT_TRUE(shown.write().read_db(path, true).has_value());
    EXPECT_FALSE(shown.handle->pending_fit().has_value());
}

TEST_F(NativeDbApi, AMistypedSessionLoadsTheDesignAndSkipsWhatItCantRead)
{
    // Not object references, so the save stores them as they are.
    const std::string session = R"({"format": "one",
        "current": {"layout": {"index": 0, "generation": "g"}},
        "view": {"layout": {"index": "zero"}, "abstract": {"index": 99999999999}},
        "viewport": {"pan": ["x", 1], "scale": "big", "flip": 3, "fit": {"padding": "p", "area": [1, 2, "x", 4]}},
        "layers": {"visible": {"M1": "no"}}})";
    ASSERT_TRUE(le::persistence::save_native(source.handle->root, path, le::persistence::SaveOptions{.session_json = session}).ok());

    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
    EXPECT_EQ(static_cast<int>(loaded.design_count()), static_cast<int>(source.design_count()));
    EXPECT_FALSE(loaded.handle->root.get_layout(loaded.handle->current_layout()));
    EXPECT_TRUE(loaded.read().layer_visible("M1"));
    EXPECT_EQ(loaded.read().view().flip, le::ViewFlip::NONE);
}

TEST_F(NativeDbApi, NoSessionSavesTheDatabaseOnly)
{
    ASSERT_TRUE(source.open_layout(source.design_at(source.design_count() - 1)));
    source.write().set_layer_visible("M1", false);
    ASSERT_TRUE(source.write().write_db(path, false).has_value());
    EXPECT_NE(std::string(db_info_text(path)).find("session: no"), std::string::npos);

    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(path, true).has_value());
    EXPECT_FALSE(loaded.handle->root.get_layout(loaded.handle->current_layout()));
    EXPECT_TRUE(loaded.read().layer_visible("M1"));
}

// The vendored LEF/DEF parsers and writers keep process-wide state: two
// handles reading and writing at once must give what one at a time does.
TEST(LefDefAcrossHandles, ConcurrentReadsAndWritesMatchSequentialOnes)
{
    const fs::path dir = le::test::scratch_path("le_lefdef_threads");
    fs::create_directories(dir);
    const auto read_text = [](const fs::path &path) {
        std::ifstream in(path);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    // Reads the testcell fixtures into a fresh handle and writes them back.
    const auto round_trip = [&](const std::string &tag) {
        le::test::SessionHelpers session;
        bool ok = session.read_lef(fixture_path("testcell.lef"), "testcell") && session.read_def(fixture_path("testcell.def"), "testcell");
        const le::test::SessionHelpers::DesignInfo design = session.library_design_at(0, 0);
        const le::LibraryId library = session.library_at(0).id;
        ok = ok && session.write().write_lef((dir / (tag + ".lef")).string(), {}, library, le::LefLayerWriteMode::INCLUDE_WITH_ABSTRACT).has_value();
        ok = ok && session.write().write_def((dir / (tag + ".def")).string(), design.layout_id).has_value();
        return ok;
    };
    ASSERT_TRUE(round_trip("expected"));

    constexpr int kThreads = 4, kRounds = 10;
    std::vector<std::thread> threads;
    std::atomic<int> failures = 0;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            for (int r = 0; r < kRounds; ++r)
                if (!round_trip("t" + std::to_string(t) + "_" + std::to_string(r)))
                    ++failures;
        });
    for (std::thread &thread : threads)
        thread.join();
    EXPECT_EQ(failures.load(), 0);
    const std::string lef = read_text(dir / "expected.lef"), def = read_text(dir / "expected.def");
    for (int t = 0; t < kThreads; ++t)
        for (int r = 0; r < kRounds; ++r)
        {
            const std::string tag = "t" + std::to_string(t) + "_" + std::to_string(r);
            EXPECT_EQ(read_text(dir / (tag + ".lef")), lef) << tag;
            EXPECT_EQ(read_text(dir / (tag + ".def")), def) << tag;
        }
    fs::remove_all(dir);
}

// A netlist's bus pins wired to concatenations and part-selects, on a macro
// read from LEF only, are the same after a save and reload.
TEST_F(NativeDbApi, BusPinsWiredToConcatenationsSurviveASaveAndReload)
{
    const std::string lef = (dir / "ram.lef").string(), verilog = (dir / "ram_top.v").string(), bad = (dir / "ram_bad.v").string();
    std::string pins;
    for (const char *pin : {"A[0]", "A[1]", "A[2]", "Y[0]", "Y[1]", "E[0]"})
        pins += std::string("  PIN ") + pin + "\n    DIRECTION " + (pin[0] == 'Y' ? "OUTPUT" : "INPUT") + " ;\n  END " + pin + "\n";
    std::ofstream(lef) << "VERSION 5.8 ;\nBUSBITCHARS \"[]\" ;\nUNITS\n  DATABASE MICRONS 1000 ;\nEND UNITS\nMACRO RAM\n  CLASS BLOCK ;\n  SIZE 10 BY 10 ;\n" << pins << "END RAM\nEND LIBRARY\n";
    std::ofstream(verilog) << "module top (input a, b, input [3:0] d, output x, y);\n"
                              "  RAM u (.A({a, d[2], 1'b0}), .Y({x, y}), .E(b));\n"
                              "  RAM v (.A(d[3:1]), .E(1'b1));\nendmodule\n";
    std::ofstream(bad) << "module bad (input a, b);\n  RAM u (.A({a, a & b}));\nendmodule\n";

    const auto connections = [](const le::Root &root)
    {
        std::string text;
        root.for_each_instance_id([&](le::InstanceId instance)
                                  {
            for (const le::PinId id : root.get_instance_pins(instance))
            {
                const le::PinData *pin = root.get_pin(id);
                const le::NetData *net = root.get_net(pin->net);
                text += root.get_instance(instance)->name + "." + pin->name + "=" + pin->raw_expression.value_or(net ? net->name : "-") + " ";
            } });
        return text;
    };
    const std::string expected = "u.A[2]=a u.A[1]=d[2] u.A[0]=1'b0 u.Y[1]=x u.Y[0]=y u.E[0]=b "
                                 "v.A[2]=d[3] v.A[1]=d[2] v.A[0]=d[1] v.Y[1]=- v.Y[0]=- v.E[0]=1'b1 ";

    le::test::SessionHelpers session;
    const std::string bad_files[] = {bad}, files[] = {verilog};
    // Before its LEF is read nothing says how the macro's pins are numbered.
    const auto too_early = session.write().read_verilog(files, true, "chip");
    ASSERT_FALSE(too_early);
    EXPECT_NE(too_early.error().find("Read its LEF first"), std::string::npos) << too_early.error();
    ASSERT_TRUE(session.read_lef(lef.c_str(), "cells"));

    const auto refused = session.write().read_verilog(bad_files, true, "chip");
    ASSERT_FALSE(refused);
    EXPECT_NE(refused.error().find("instance u: port A can't be connected: 'a & b'"), std::string::npos) << refused.error();
    EXPECT_EQ(connections(session.handle->root), ""); // rolled back

    session.write().begin_command("read_verilog"); // one undo step, as typed
    const bool read = session.write().read_verilog(files, true, "chip").has_value();
    session.write().end_command(read);
    ASSERT_TRUE(read);
    EXPECT_EQ(connections(session.handle->root), expected);
    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(connections(session.handle->root), "");
    ASSERT_TRUE(session.write().redo());
    EXPECT_EQ(connections(session.handle->root), expected);

    const std::string saved = (dir / "ram.led").string();
    ASSERT_TRUE(session.write().write_db(saved));
    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(saved));
    EXPECT_EQ(connections(loaded.handle->root), expected);
}

// Both names of a net an assign joins find it, before and after a reload.
TEST_F(NativeDbApi, NetsAnAssignJoinsSurviveASaveAndReload)
{
    const std::string verilog = (dir / "assign_top.v").string(), saved = (dir / "assign.led").string();
    std::ofstream(verilog) << "module assign_leaf (input A, output Y);\nendmodule\n"
                              "module assign_top (input a, output x, y);\n  wire n;\n  assign_leaf u (.A(a), .Y(n));\n  assign x = n;\n  assign y = n;\nendmodule\n";
    const auto names = [](le::test::SessionHelpers &session)
    {
        const le::Root &root = session.handle->root;
        const le::DesignId top = root.get_design_by_name(root.get_library_by_name("chip"), "assign_top");
        const auto flat = session.read().connectivity(top);
        std::string text;
        if (!flat)
            return flat.error();
        for (const char *name : {"n", "x", "y"})
        {
            const auto net = (*flat)->net({.id = root.get_net_by_name(root.get_design_schematic(top), name)});
            text += net == le::FlatConnectivity::none ? "-" : root.get_net((*flat)->nets()[net].canonical.net)->name;
        }
        return text;
    };
    le::test::SessionHelpers session;
    const std::string files[] = {verilog};
    session.write().begin_command("read_verilog"); // one undo step, as typed
    const bool read = session.write().read_verilog(files, true, "chip").has_value();
    session.write().end_command(read);
    ASSERT_TRUE(read);
    EXPECT_EQ(names(session), "xxx");
    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(session.handle->root.get_net_size(), 0u);
    ASSERT_TRUE(session.write().redo());
    EXPECT_EQ(names(session), "xxx");
    ASSERT_TRUE(session.write().write_db(saved));
    le::test::SessionHelpers loaded;
    ASSERT_TRUE(loaded.write().read_db(saved));
    EXPECT_EQ(names(loaded), "xxx");
}
