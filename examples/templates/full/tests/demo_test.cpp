// demo_ext's C++ tests (TESTS in le_extension.cmake), run by `le test` as
// demo_ext.<Suite>.<Test>. They link every extension in the build, and make
// their own sessions with le::Session: no Tcl or GUI.

#include "demo_ext/demo.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace
{
    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "demo_ext"); }

    // A Technology (1000 dbu per micron, so microns convert) and an empty
    // layout that's current, as reading a LEF and a DEF would leave them.
    le::LayoutId open_new_layout(le::Session &session)
    {
        le::WriteView view = session.write();
        view.create_technology({.database_units_microns = 1000}).value();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        const le::LayoutId layout = view.create_layout({.design = design}).value();
        view.set_current_layout(layout).value();
        return layout;
    }

    // Golden files: a .led file written by each schema version, which every
    // later build must still load (through your migrations), so a change
    // that breaks old files fails here.
    const std::filesystem::path kGoldenDir = std::filesystem::path(__FILE__).parent_path() / "golden";

    // A file's worth of markers: one, in a layout of its own.
    void add_golden_content(le::Session &session)
    {
        le::ext::ExtensionContext ctx = context(session);
        open_new_layout(session);
        demo::add_marker(ctx, "clock_root", 1, 1, 2);
    }

    // A scratch file unique to this test process: tests run in parallel,
    // one process each.
    std::filesystem::path scratch_path(const std::string &name)
    {
        return std::filesystem::temp_directory_path() / ("demo_ext_" + std::to_string(::getpid()) + "_" + name);
    }
}

TEST(DemoExt, IsRegistered)
{
    le::ext::register_all();
    const auto &extensions = le::ext::registry().extensions();
    EXPECT_NE(std::ranges::find(extensions, std::string("demo_ext"), &le::ext::ExtensionInfo::name), extensions.end());
}

TEST(DemoExt, AddsAMarkerWithItsShapeAsOneUndoStep)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    const le::LayoutId layout = open_new_layout(session);

    ASSERT_TRUE(demo::add_marker(ctx, "clock_root", 0, 0, 2));
    EXPECT_EQ(demo::marker_count(ctx), 1);
    {
        const le::ReadView view = session.read();
        const le::DemoMarkerId marker = view.root().get_layout_demo_markers(layout).front();
        ASSERT_EQ(view.root().get_demo_marker_shapes(marker).size(), 1u);
        EXPECT_EQ(view.shape_bbox({view.root().get_demo_marker_shapes(marker).front()}), (le::Rect{{0, 0}, {2000, 2000}}));
    }

    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(demo::marker_count(ctx), 0);
}

TEST(DemoExt, AFailedAddChangesNothing)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    open_new_layout(session);
    ASSERT_TRUE(demo::add_marker(ctx, "clock_root", 0, 0, 1));
    const auto duplicate = demo::add_marker(ctx, "clock_root", 5, 5, 1);
    ASSERT_FALSE(duplicate) << "the name is taken";
    EXPECT_FALSE(duplicate.error().empty()) << "and it says why";
    EXPECT_EQ(demo::marker_count(ctx), 1);
    EXPECT_EQ(ctx.with_data<demo::State>([](const demo::State &state) { return state.markers_added; }), 1);
}

TEST(DemoExt, ClearsEveryMarkerAsOneUndoStep)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    open_new_layout(session);
    ASSERT_TRUE(demo::add_marker(ctx, "a", 0, 0, 1));
    ASSERT_TRUE(demo::add_marker(ctx, "b", 2, 0, 1));

    EXPECT_EQ(demo::clear_markers(ctx), 2);
    EXPECT_EQ(demo::marker_count(ctx), 0);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(demo::marker_count(ctx), 2);
}

TEST(DemoExt, TheListenerCountsMarkerChanges)
{
    le::ext::register_all(); // registers the listener
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    open_new_layout(session);
    const auto changes = [&] { return ctx.with_data<demo::State>([](const demo::State &state) { return state.marker_changes; }); };
    ASSERT_TRUE(demo::add_marker(ctx, "a", 0, 0, 1));
    EXPECT_EQ(changes(), 1);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(changes(), 2);
    // The computed property reads the same state.
    const le::ext::ReadView view = session.read();
    const auto property = view.property(view.current_layout(), ".demo_marker_changes");
    ASSERT_TRUE(property.has_value()) << property.error();
    ASSERT_TRUE(property->has_value());
    EXPECT_EQ((*property)->int_value, 2);
}

TEST(DemoExt, ItsSettingsRoundTrip)
{
    le::ext::register_all(); // registers the settings section
    const std::filesystem::path path = scratch_path("settings.json");
    {
        le::Session session;
        context(session).with_data<demo::State>([](demo::State &state) { state.marker_size_um = 2.5; });
        ASSERT_TRUE(session.write().save_settings(path));
    }
    le::Session session;
    ASSERT_TRUE(session.write().load_settings(path));
    EXPECT_EQ(context(session).with_data<demo::State>([](const demo::State &state) { return state.marker_size_um; }), 2.5);
    std::filesystem::remove(path);
}

TEST(DemoExt, EverySchemaVersionsGoldenFileStillLoads)
{
    if (!std::filesystem::exists(kGoldenDir))
        GTEST_SKIP() << "no golden files yet - write the first with --gtest_also_run_disabled_tests --gtest_filter='*WriteGolden*'";
    for (const auto &version : std::filesystem::directory_iterator(kGoldenDir))
    {
        le::Session session;
        const std::filesystem::path file = version.path() / "markers.led";
        ASSERT_TRUE(session.write().read_db(file, true)) << file;
        const le::ReadView view = session.read();
        ASSERT_EQ(view.root().get_demo_marker_ids().size(), 1u) << file;
        EXPECT_EQ(view.root().get_demo_marker(view.root().get_demo_marker_ids().front())->name, "clock_root") << file;
    }
}

// Run once per new schema version (schema_ext.py's VERSION), then commit
// the file: --gtest_also_run_disabled_tests --gtest_filter='*WriteGolden*'.
TEST(DemoExt, DISABLED_WriteGoldenFileForThisSchemaVersion)
{
    constexpr const char *kSchemaVersion = "0.1.0"; // schema_ext.py's VERSION
    le::Session session;
    add_golden_content(session);
    std::filesystem::create_directories(kGoldenDir / kSchemaVersion);
    ASSERT_TRUE(session.write().write_db(kGoldenDir / kSchemaVersion / "markers.led", true));
}

// demo_ext's computed property: read like a stored one, and filtered on.
TEST(DemoExt, ComputesEachInstancesPinCount)
{
    le::ext::register_all(); // registers the property
    le::Session session;
    le::InstanceId big;
    le::InstanceId small;
    le::SchematicId schematic;
    {
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        schematic = view.create_schematic({.design = design}).value();
        big = view.create_instance({.schematic = schematic, .name = "big"}).value();
        small = view.create_instance({.schematic = schematic, .name = "small"}).value();
        for (const char *pin : {"A", "B", "C"})
            ASSERT_TRUE(view.create_pin({.instance = big, .name = pin}));
        ASSERT_TRUE(view.create_pin({.instance = small, .name = "A"}));
    }
    const le::ext::ReadView view = session.read();
    const auto count = view.property(big, ".demo_pin_count");
    ASSERT_TRUE(count.has_value()) << count.error();
    ASSERT_TRUE(count->has_value());
    EXPECT_EQ((*count)->int_value, 3);
    const std::vector<le::PropertyValue> properties = view.properties(small);
    const auto row = std::ranges::find(properties, "demo_pin_count", &le::PropertyValue::name);
    ASSERT_NE(row, properties.end());
    EXPECT_EQ(row->int_value, 1);
    const auto found = view.get_instances({.of_schematic = schematic, .filter = ".demo_pin_count > 2"});
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(*found, std::vector<le::InstanceId>{big});
}
