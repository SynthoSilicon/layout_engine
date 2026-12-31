#include "hello_ext/hello.hpp"

#include <le/liberty.hpp>
#include <le/parasitics.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <variant>

namespace
{
    // A scratch file in the temp directory, unique to this test process:
    // ctest runs each test in its own process, in parallel, and other build
    // trees may run the same tests at the same time.
    std::filesystem::path scratch_path(const std::string &name)
    {
        return std::filesystem::temp_directory_path() / ("hello_ext_" + std::to_string(::getpid()) + "_" + name);
    }

    // Golden files: .led files written by each schema version of this
    // extension, loaded by every later build.
    const std::filesystem::path kGoldenDir = std::filesystem::path(__FILE__).parent_path() / "golden";

    // schema_ext.py's VERSION: the golden directory a new file goes in.
    constexpr const char *kSchemaVersion = "0.8.0";

    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "hello_ext"); }

    // A HelloMarker owning one Shape (a 2x1 um DEBUG rect), in a new layout.
    le::HelloMarkerId add_marker(le::Session &session)
    {
        le::WriteView view = session.write();
        view.create_technology({.database_units_microns = 1000}).value(); // 1000 dbu per micron
        const le::LibraryId library = view.create_library({.name = "markers"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        const le::LayoutId layout = view.create_layout({.design = design}).value();
        const le::HelloMarkerId marker = view.create_hello_marker({.layout = layout, .name = "clock_root"}).value();
        view.build_shape(le::ShapeOwner::hello_marker(marker)).purpose(le::ShapePurpose::DEBUG).rect(0, 0, 2, 1).create().value();
        return marker;
    }

    // How many markers the session has, and how many shapes they own.
    std::pair<size_t, size_t> markers_and_shapes(le::Session &session)
    {
        const le::ReadView view = session.read();
        size_t shapes = 0;
        for (const le::HelloMarkerId marker : view.root().get_hello_marker_ids())
            shapes += view.root().get_hello_marker_shapes(marker).size();
        return {view.root().get_hello_marker_ids().size(), shapes};
    }

    le::LibraryId add_two_notes(le::Session &session)
    {
        le::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib1"}).value();
        view.create_hello_note({.library = library, .body = "route the clock first"}).value();
        view.create_hello_note({.library = library, .body = "then the resets"}).value();
        return library;
    }

    // A design "top" with a Layout, under a 1000 dbu/um Technology that's
    // current (as reading a LEF makes it), and that Layout open.
    struct OpenLayout
    {
        le::DesignId design;
        le::LayoutId layout;
    };

    OpenLayout open_new_layout(le::WriteView &view)
    {
        const le::TechnologyId technology = view.create_technology({.database_units_microns = 1000}).value();
        view.set_current_technology(technology).value();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "top"}).value();
        const le::LayoutId layout = view.create_layout({.design = design}).value();
        return {design, layout};
    }

    // A 100 x 100 um die area, which the view fits.
    void add_die_area(le::WriteView &view, le::LayoutId layout)
    {
        view.build_shape(le::ShapeOwner::layout(layout)).purpose(le::ShapePurpose::BOUNDARY).polygon({{0, 0}, {100, 0}, {100, 100}, {0, 100}}).create().value();
    }

    // Whether pixel (x, y) of a fresh render is drawn on.
    bool lit(le::Session &session, int x, int y)
    {
        const le::RenderedFrame frame = session.renderer().render();
        if (frame.empty() || x >= frame.width || y >= frame.height)
            return false;
        const uint8_t *px = frame.data + y * frame.row_bytes + x * 4;
        return px[0] + px[1] + px[2] > 30;
    }

    void click(le::Session &session, int x, int y)
    {
        session.write().mouse_down(x, y);
        session.write().mouse_up(x, y);
    }

    // The selection, as the ids of the objects in it (a piece's Shape or
    // Wire, a rendered object's own id).
    std::vector<le::ObjectId> selected_objects(le::Session &session)
    {
        std::vector<le::ObjectId> ids;
        for (const le::SelectedObject &entry : session.read().selection())
        {
            if (const le::ShapePiece *piece = std::get_if<le::ShapePiece>(&entry))
                ids.push_back(piece->wire_id.valid() ? le::ObjectId(piece->wire_id) : le::ObjectId(piece->shape_id));
            else if (const le::RenderedObject *object = std::get_if<le::RenderedObject>(&entry))
                ids.push_back(le::object_id(*object));
        }
        return ids;
    }

    void drag(le::Session &session, int x0, int y0, int x1, int y1)
    {
        le::WriteView view = session.write();
        view.mouse_down(x0, y0);
        view.mouse_up(x1, y1);
    }

    // A purpose by its label: an extension's purposes are named after it.
    std::optional<le::ViewLayerPurpose> purpose_named(std::string_view label)
    {
        for (const le::ViewLayerPurposeInfo &info : le::kViewLayerPurposes)
            if (info.label == label)
                return info.purpose;
        return std::nullopt;
    }
}

TEST(HelloExt, IsRegistered)
{
    le::ext::register_all();
    le::ext::register_all(); // idempotent
    const auto &extensions = le::ext::registry().extensions();
    const auto hello = std::ranges::find(extensions, std::string("hello_ext"), &le::ext::ExtensionInfo::name);
    ASSERT_NE(hello, extensions.end());
    EXPECT_EQ(hello->version, "0.1.0");
    EXPECT_EQ(std::ranges::count(extensions, std::string("hello_ext"), &le::ext::ExtensionInfo::name), 1);
}

TEST(HelloExt, ReadsTheDatabase)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_EQ(hello::library_count(ctx), 0);
    session.write().create_library({.name = "lib1"}).value();
    EXPECT_EQ(hello::library_count(ctx), 1);
}

TEST(HelloExt, AnEditIsOneUndoStep)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    ASSERT_TRUE(hello::add_library(ctx, "world"));
    EXPECT_EQ(hello::library_count(ctx), 1);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(hello::library_count(ctx), 0);
}

TEST(HelloExt, StateIsPerSessionAndPerExtension)
{
    le::Session a, b;
    le::ext::ExtensionContext in_a = context(a);
    le::ext::ExtensionContext in_b = context(b);
    le::ext::ExtensionContext other_extension(a.handle(), "other_ext");
    ASSERT_TRUE(hello::add_library(in_a, "one"));
    ASSERT_TRUE(hello::add_library(in_a, "two"));
    EXPECT_EQ(in_a.data<hello::State>().libraries_added, 2);
    EXPECT_EQ(in_b.data<hello::State>().libraries_added, 0);
    EXPECT_EQ(other_extension.data<hello::State>().libraries_added, 0);
}

TEST(HelloExt, AnEditIsRecalledByItsLabel)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    ASSERT_TRUE(hello::add_library(ctx, "world"));
    const le::ReadView view = session.read();
    ASSERT_EQ(view.command_history_size(), 1u);
    EXPECT_EQ(view.command_history_at(0), "hello_add_library world");
}

TEST(HelloExt, AFailedEditLeavesNothingToUndo)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_FALSE(hello::add_library(ctx, ""));
    EXPECT_EQ(ctx.data<hello::State>().libraries_added, 0);
    EXPECT_EQ(session.write().undo(), false);
}

TEST(HelloExt, AddsAMarkerToTheCurrentLayoutAsOneUndoStep)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    le::LayoutId layout;
    {
        le::WriteView view = session.write();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "top"}).value();
        layout = view.create_layout({.design = design}).value();
        ASSERT_TRUE(view.set_current_layout(layout));
    }

    ASSERT_TRUE(hello::add_marker(ctx, "clock_root"));
    EXPECT_EQ(ctx.read().root().get_layout_hello_markers(layout).size(), 1u);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(ctx.read().root().get_layout_hello_markers(layout).size(), 0u);
}

// HelloMarker.name is unique_per_parent: one name per layout.
TEST(HelloExt, MarkerNamesAreUniqueWithinALayout)
{
    le::Session session;
    le::WriteView view = session.write();
    const le::LibraryId library = view.create_library({.name = "lib"}).value();
    const le::LayoutId first = view.create_layout({.design = view.create_design({.library = library, .name = "a"}).value()}).value();
    const le::LayoutId second = view.create_layout({.design = view.create_design({.library = library, .name = "b"}).value()}).value();

    const le::HelloMarkerId marker = view.create_hello_marker({.layout = first, .name = "clock_root"}).value();
    EXPECT_FALSE(view.create_hello_marker({.layout = first, .name = "clock_root"})) << "a duplicate in one layout";
    EXPECT_TRUE(view.create_hello_marker({.layout = second, .name = "clock_root"})) << "the same name in another layout";
    EXPECT_EQ(view.root().get_hello_marker_by_name(first, "clock_root"), marker);
}

TEST(HelloExt, AddingAMarkerWithNoCurrentLayoutFails)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    {
        le::WriteView view = session.write();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "top"}).value();
        view.create_layout({.design = design}).value();
    }
    EXPECT_FALSE(hello::add_marker(ctx, "clock_root"));
    EXPECT_EQ(markers_and_shapes(session).first, 0u);
    EXPECT_EQ(session.write().undo(), false);
}

TEST(HelloExt, AWriteViewEditIsSeenByReaders)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    {
        le::ext::WriteView view = ctx.write();
        view.unrecorded_root().create_library(le::LibraryData{.name = "bulk"});
    }
    EXPECT_EQ(hello::library_count(ctx), 1);
}

TEST(HelloExt, NotesBelongToTheirLibraryAndGoWithIt)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    const le::LibraryId library = add_two_notes(session);
    EXPECT_EQ(hello::notes_on(ctx, "lib1"), (std::vector<std::string>{"route the clock first", "then the resets"}));
    EXPECT_TRUE(hello::notes_on(ctx, "nope").empty());

    ASSERT_TRUE(session.write("delete_library lib1").delete_library(library));
    EXPECT_EQ(ctx.read().root().get_hello_note_ids().size(), 0u);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(hello::notes_on(ctx, "lib1").size(), 2u);
}

// A time field: stored in seconds, read and filtered in the session's
// user units, whose change changes only the display.
TEST(HelloExt, DelaysReadInUserUnits)
{
    le::Session session;
    le::HelloDelayId delay;
    {
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        delay = view.create_hello_delay({.library = library, .name = "d1", .delay = 1.5e-9}).value();
    }
    const auto read = [&](const std::string &filter)
    {
        const le::ext::ReadView view = session.read();
        const auto value = view.property(delay, ".delay");
        const auto found = view.get_hello_delays({.filter = filter});
        EXPECT_TRUE(found.has_value()) << found.error();
        return std::pair{value.value()->double_value, found.value_or(std::vector<le::HelloDelayId>{}).size()};
    };
    EXPECT_DOUBLE_EQ(read(".delay < 2").first, 1.5);
    EXPECT_EQ(read(".delay < 2").second, 1u);

    le::UserUnits ps;
    ps.time = 1e-12;
    ASSERT_TRUE(session.write().set_user_units(ps));
    EXPECT_DOUBLE_EQ(read(".delay < 2").first, 1500.0);
    EXPECT_EQ(read(".delay < 2").second, 0u);
    EXPECT_EQ(read(".delay > 1499").second, 1u);
    EXPECT_DOUBLE_EQ(session.read().root().get_hello_delay(delay)->delay, 1.5e-9);

    le::UserUnits bad;
    bad.capacitance = 0.0;
    EXPECT_FALSE(session.write().set_user_units(bad));
    EXPECT_EQ(session.read().user_units().time, 1e-12);
}

// The Schematic of library "lib"'s design "top".
static le::SchematicId top_schematic(le::Session &session)
{
    const le::ext::ReadView view = session.read();
    const le::LibraryId library = view.get_libraries({.name = "lib"}).value().at(0);
    const le::DesignId design = view.get_designs({.of_library = library, .name = "top"}).value().at(0);
    return view.get_schematics({.of_design = design}).value().at(0);
}

// An occurrence reference and a reference list from C++: tokens resolved
// with their occurrence, read back as the same tokens, searched by what they
// reference in that occurrence, and saved and reloaded in that occurrence.
TEST(HelloExt, ProbesKeepTheirOccurrence)
{
    const std::filesystem::path sv = scratch_path("probe.v");
    std::ofstream(sv) << "module leaf(input a, output y); assign y = a; endmodule\n"
                         "module mid(input a, output y); wire n_mid; leaf u_leaf(.a(a), .y(n_mid)); leaf u_out(.a(n_mid), .y(y)); endmodule\n"
                         "module top(input a, output y); wire n1; mid u_mid(.a(a), .y(n1)); mid u_mid2(.a(n1), .y(y)); endmodule\n";
    le::Session session;
    le::HelloProbeId probe;
    ASSERT_TRUE(session.write().read_verilog(std::vector<std::string>{sv.string()}, true, "lib"));
    le::LibraryId library;
    le::SchematicId top;
    {
        const le::ext::ReadView view = session.read();
        library = view.get_libraries({.name = "lib"}).value().at(0);
        const le::DesignId design = view.get_designs({.of_library = library, .name = "top"}).value().at(0);
        top = view.get_schematics({.of_design = design}).value().at(0);
    }
    {
        le::ext::WriteView view = session.write();
        ASSERT_TRUE(view.set_current_schematic(top));
        const auto net = view.resolve_occurrence_token("net:u_mid2/n_mid");
        const auto pin = view.resolve_occurrence_token("pin:u_mid/u_leaf/a");
        ASSERT_TRUE(net && pin);
        const le::HelloNoteId note = view.create_hello_note({.library = library, .body = "b"}).value();
        probe = view.create_hello_probe({.library = library,
                                         .name = "p",
                                         .net = {std::get<le::NetId>(net->id), net->occurrence},
                                         .pins = {{std::get<le::PinId>(pin->id), pin->occurrence}},
                                         .notes = {note}})
                    .value();
    }
    std::filesystem::remove(sv);
    {
        const le::ext::ReadView view = session.read();
        EXPECT_EQ(view.property(probe, ".net").value()->string_value, "net:u_mid2/n_mid");
        EXPECT_EQ(view.property(probe, ".pins").value()->string_value, "pin:u_mid/u_leaf/a");
        const le::HelloProbeData *data = view.root().get_hello_probe(probe);
        ASSERT_EQ(data->net.occurrence.path.size(), 1u);

        le::HelloProbeQuery query{.of_net = data->net.id, .occurrence = data->net.occurrence};
        EXPECT_EQ(view.get_hello_probes(query).value(), std::vector<le::HelloProbeId>{probe});
        query.occurrence = {};
        EXPECT_TRUE(view.get_hello_probes(query).value().empty()) << "the net's other placement";
    }

    const std::filesystem::path path = scratch_path("probes.led");
    ASSERT_TRUE(session.write().write_db(path, true));
    le::Session reloaded;
    ASSERT_TRUE(reloaded.write().read_db(path, true));
    std::filesystem::remove(path);
    const le::SchematicId reloaded_top = top_schematic(reloaded);
    ASSERT_TRUE(reloaded.write().set_current_schematic(reloaded_top));
    const le::ext::ReadView view = reloaded.read();
    const le::HelloProbeId saved = view.get_hello_probes({.name = "p"}).value().at(0);
    EXPECT_EQ(view.property(saved, ".net").value()->string_value, "net:u_mid2/n_mid");
    EXPECT_EQ(view.property(saved, ".pins").value()->string_value, "pin:u_mid/u_leaf/a");
    EXPECT_EQ(view.root().get_hello_probe(saved)->notes.size(), 1u);
}

// An occurrence reference through an Instance that's gone is saved as unset;
// the probe's other references are kept.
TEST(HelloExt, AProbeThroughADeletedInstanceIsSavedUnset)
{
    const std::filesystem::path sv = scratch_path("stale_probe.v");
    std::ofstream(sv) << "module leaf(input a, output y); assign y = a; endmodule\n"
                         "module mid(input a, output y); leaf u_leaf(.a(a), .y(y)); endmodule\n"
                         "module top(input a, output y); wire n1; mid u_mid(.a(a), .y(n1)); mid u_mid2(.a(n1), .y(y)); endmodule\n";
    le::Session session;
    ASSERT_TRUE(session.write().read_verilog(std::vector<std::string>{sv.string()}, true, "lib"));
    std::filesystem::remove(sv);
    const le::SchematicId top = top_schematic(session);
    le::LibraryId library;
    le::InstanceId u_mid;
    {
        const le::ext::ReadView view = session.read();
        library = view.get_libraries({.name = "lib"}).value().at(0);
        u_mid = view.get_instances({.of_schematic = top, .name = "u_mid"}).value().at(0);
    }
    {
        le::ext::WriteView view = session.write();
        ASSERT_TRUE(view.set_current_schematic(top));
        const auto via_u_mid = view.resolve_occurrence_token("pin:u_mid/u_leaf/a");
        const auto via_u_mid2 = view.resolve_occurrence_token("pin:u_mid2/u_leaf/a");
        const auto net = view.resolve_occurrence_token("net:n1");
        ASSERT_TRUE(via_u_mid && via_u_mid2 && net);
        ASSERT_EQ(via_u_mid->occurrence.path.size(), 1u);
        view.create_hello_probe({.library = library,
                                 .name = "p",
                                 .net = {std::get<le::NetId>(net->id), net->occurrence},
                                 .pins = {{std::get<le::PinId>(via_u_mid->id), via_u_mid->occurrence},
                                          {std::get<le::PinId>(via_u_mid2->id), via_u_mid2->occurrence}}})
            .value();
        ASSERT_TRUE(view.delete_instance(u_mid)); // the pin itself is mid's, and stays
    }
    const std::filesystem::path path = scratch_path("stale_probe.led");
    ASSERT_TRUE(session.write().write_db(path, true));
    le::Session reloaded;
    ASSERT_TRUE(reloaded.write().read_db(path, true));
    std::filesystem::remove(path);
    const le::SchematicId reloaded_top = top_schematic(reloaded);
    ASSERT_TRUE(reloaded.write().set_current_schematic(reloaded_top));
    const le::ext::ReadView view = reloaded.read();
    const le::HelloProbeId probe = view.get_hello_probes({.name = "p"}).value().at(0);
    const le::HelloProbeData *data = view.root().get_hello_probe(probe);
    ASSERT_EQ(data->pins.size(), 2u);
    EXPECT_FALSE(data->pins[0].id.valid());
    EXPECT_TRUE(data->pins[0].occurrence.empty());
    EXPECT_EQ(view.property(probe, ".net").value()->string_value, "net:n1");
    EXPECT_EQ(view.property(probe, ".pins").value()->string_value, "pin:u_mid2/u_leaf/a");
}

// A three-node RC network with a coupling capacitance to another net, built
// through the SDK's ParasiticsBuilder and read back by token.
TEST(HelloExt, ParasiticsBuiltThroughTheSdk)
{
    const std::filesystem::path sv = scratch_path("rc.v");
    std::ofstream(sv) << "module buf1(input a, output y); assign y = a; endmodule\n"
                         "module top(input a, output y, output z); wire n1; buf1 u1(.a(a), .y(n1)); buf1 u2(.a(n1), .y(y)); buf1 u3(.a(a), .y(z)); endmodule\n";
    le::Session session;
    ASSERT_TRUE(session.write().read_verilog(std::vector<std::string>{sv.string()}, true, "lib"));
    std::filesystem::remove(sv);
    le::SchematicId schematic;
    {
        const le::ext::ReadView view = session.read();
        const le::LibraryId library = view.get_libraries({.name = "lib"}).value().at(0);
        const le::DesignId top = view.get_designs({.of_library = library, .name = "top"}).value().at(0);
        schematic = view.get_schematics({.of_design = top}).value().at(0);
    }
    ASSERT_TRUE(session.write().set_current_schematic(schematic));
    le::NetParasiticsId victim, aggressor;
    {
        le::ext::WriteView view = session.write();
        const auto occurrence = [&](std::string_view token) { return view.resolve_occurrence_token(token).value(); };
        const auto net = [&](std::string_view token)
        {
            const auto ref = occurrence(token);
            return le::OccurrenceOf<le::NetId>{std::get<le::NetId>(ref.id), ref.occurrence};
        };
        const auto pin = [&](std::string_view token)
        {
            const auto ref = occurrence(token);
            return le::OccurrenceOf<le::PinId>{std::get<le::PinId>(ref.id), ref.occurrence};
        };
        const le::RcCornerId corner = view.create_rc_corner({.name = "cworst", .temperature = 125.0}).value();

        le::ext::ParasiticsBuilder other;
        other.add_pin(other.add_node(), pin("pin:u3/y"));
        aggressor = other.create(view, corner, net("net:z"), "test").value();

        le::ext::ParasiticsBuilder rc;
        const uint32_t driver = rc.add_node(), mid = rc.add_node(), load = rc.add_node();
        rc.add_pin(driver, pin("pin:u1/y"));
        rc.add_pin(load, pin("pin:u2/a"));
        rc.add_resistor(driver, mid, 10.0);
        rc.add_resistor(mid, load, 15.0);
        rc.add_capacitor(mid, 1e-15);
        rc.add_capacitor(load, 2e-15);
        rc.add_coupling(load, aggressor, 0, 0.5e-15);
        rc.add_coupling(mid, 0.25e-15); // to neighbours that aren't known
        victim = rc.create(view, corner, net("net:n1"), "test").value();

        le::ext::ParasiticsBuilder bad;
        bad.add_resistor(0, 1, 1.0);
        EXPECT_FALSE(bad.data(view.root(), corner, net("net:n1"), "test").has_value()) << "a resistor between nodes that don't exist";
    }
    const le::ext::ReadView view = session.read();
    const auto property = [&](const std::string &path) { return view.property(victim, path).value()->string_value; };
    EXPECT_EQ(view.format_token(victim), "net_parasitics:" + std::to_string(victim.index));
    EXPECT_EQ(property(".net"), "net:n1");
    EXPECT_EQ(property(".node_pins"), "pin:u1/y pin:u2/a");
    EXPECT_EQ(property(".node_pin_index"), "0 2");
    EXPECT_EQ(property(".res_ohms"), "0.01 0.015") << "kohm, the default unit";
    EXPECT_EQ(property(".cap_farads"), "0.001 0.002") << "pF";
    EXPECT_EQ(property(".cc_other"), view.format_token(aggressor) + " {}");
    EXPECT_EQ(property(".cc_node"), "2 1");
    EXPECT_EQ(property(".cc_other.net"), "net:z");
    EXPECT_EQ(view.property(victim, ".node_count").value()->int_value, 3);
    EXPECT_EQ(view.get_net_parasitics({.of_net = view.root().get_net_parasitics(victim)->net.id}).value(), std::vector<le::NetParasiticsId>{victim});
    EXPECT_EQ(view.get_net_parasitics({.of_cc_other = aggressor}).value(), std::vector<le::NetParasiticsId>{victim});
    const le::NetParasiticsData *data = view.root().get_net_parasitics(victim);
    EXPECT_EQ(data->res_ohms[1], 15.0) << "stored in ohms";
    EXPECT_EQ(data->cc_farads[0], 0.5e-15);
    EXPECT_FALSE(data->cc_other[1].valid());
    EXPECT_EQ(data->cc_farads[1], 0.25e-15);
}

// A list of a physical quantity: stored in SI, its property a list in the
// session's user units. A SharedArray held from the object keeps its SI
// values whatever the user units become.
TEST(HelloExt, UnitListsReadInUserUnits)
{
    le::Session session;
    le::HelloDelayId delay;
    {
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        delay = view.create_hello_delay({.library = library, .name = "d1", .delay = 1e-9, .slews = std::vector<double>{1e-11, 2e-10}, .loads = {3e-15}})
                    .value();
    }
    const le::SharedArray<double> held = session.read().root().get_hello_delay(delay)->slews;
    const auto shown = [&](const std::string &path) { return session.read().property(delay, path).value()->string_value; };
    EXPECT_EQ(shown(".slews"), "0.01 0.2");
    EXPECT_EQ(shown(".loads"), "0.003");

    le::UserUnits ps;
    ps.time = 1e-12;
    ps.capacitance = 1e-15;
    ASSERT_TRUE(session.write().set_user_units(ps));
    EXPECT_EQ(shown(".slews"), "10 200");
    EXPECT_EQ(shown(".loads"), "3");
    ASSERT_EQ(held.size(), 2u);
    EXPECT_EQ(held[0], 1e-11);
    EXPECT_EQ(held[1], 2e-10);
    EXPECT_EQ(session.read().root().get_hello_delay(delay)->loads, std::vector<double>{3e-15});
}

// Results are session-managed: never recorded, so undo after making one
// undoes the step before it instead; never saved, so a file holding only
// results doesn't name hello_ext.
TEST(HelloExt, ResultsAreNotUndoneOrSaved)
{
    le::Session session;
    ASSERT_TRUE(session.write("add lib1").create_library({.name = "lib1"}));
    le::HelloResultId result;
    {
        le::ext::WriteView view = session.write("add a result");
        const le::HelloRunId run = view.create_hello_run({.name = "run1"}).value();
        result = view.create_hello_result({.run = run, .slack = -0.5, .note = "late"}).value();
    }
    ASSERT_TRUE(session.write().undo());
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_NE(ctx.read().root().get_hello_result(result), nullptr);
    EXPECT_EQ(ctx.read().root().get_library_ids().size(), 0u) << "undo took the library back instead";

    const std::filesystem::path path = scratch_path("results_test.led");
    ASSERT_TRUE(session.write().write_db(path, true));
    const std::string info = le::db_info(path).value();
    EXPECT_EQ(info.find("extension hello_ext"), std::string::npos) << info;
    std::filesystem::remove(path);
}

// hello_ext's registered checks refuse a create, update or delete of a
// result, from C++ as from Tcl.
TEST(HelloExt, ResultChecksRefuseEdits)
{
    le::ext::register_all();
    le::Session session;
    le::ext::WriteView view = session.write();
    const le::HelloRunId run = view.create_hello_run({.name = "run1"}).value();
    const auto bad = view.create_hello_result({.run = run, .note = "bad"});
    ASSERT_FALSE(bad.has_value());
    EXPECT_NE(bad.error().find("bad"), std::string::npos);
    const le::HelloResultId kept = view.create_hello_result({.run = run, .note = "keep"}).value();
    EXPECT_FALSE(view.update_hello_result(kept, {.note = "bad"}).has_value());
    EXPECT_FALSE(view.delete_hello_result(kept).has_value());
    EXPECT_TRUE(view.update_hello_result(kept, {.note = "done"}).has_value());
    EXPECT_TRUE(view.delete_hello_result(kept).has_value());
}

// A clock's token names it under its scenario (itself under its library);
// its numeric token still resolves too.
TEST(HelloExt, ClockTokensNameTheirScenario)
{
    le::Session session;
    le::ext::WriteView view = session.write("timing");
    const le::LibraryId library = view.create_library({.name = "lib1"}).value();
    const le::HelloScenarioId scenario = view.create_hello_scenario({.library = library, .name = "func"}).value();
    const le::HelloClockId clock = view.create_hello_clock({.scenario = scenario, .name = "CLK"}).value();
    EXPECT_EQ(view.resolve_token<le::HelloClockId>("hello_clock:lib1/func/CLK"), clock);
    const std::string numeric = "hello_clock:" + std::to_string((static_cast<int64_t>(clock.generation) << 32) | clock.index);
    EXPECT_EQ(view.resolve_token<le::HelloClockId>(numeric), clock);
    EXPECT_FALSE(view.resolve_token<le::HelloClockId>("hello_clock:CLK").has_value()) << "no current scenario";
    ASSERT_TRUE(view.set_current_hello_scenario(scenario));
    EXPECT_EQ(view.resolve_token<le::HelloClockId>("hello_clock:CLK"), clock);
}

// A list of structs that has no Tcl flag is set when the object is created,
// and an update of another field, or an undo, leaves it alone.
TEST(HelloExt, SketchTracesAreSetAtCreation)
{
    le::Session session;
    const std::vector<le::HelloTrace> traces{{.polygon = {.points = {{0, 0}, {1000, 0}, {1000, 1000}}}, .label = "core"}};
    le::HelloSketchId sketch;
    {
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        sketch = view.create_hello_sketch({.library = library, .margin = 1500, .visible = {true, false}, .traces = traces}).value();
    }
    ASSERT_TRUE(session.write("change the margin").update_hello_sketch(sketch, {.margin = 2000, .visible = std::vector<bool>{false}}));
    EXPECT_EQ(session.read().root().get_hello_sketch(sketch)->margin, 2000);
    EXPECT_EQ(session.read().root().get_hello_sketch(sketch)->traces, traces);
    ASSERT_TRUE(session.write().undo());
    const le::ext::ReadView view = session.read();
    EXPECT_EQ(view.root().get_hello_sketch(sketch)->margin, 1500);
    EXPECT_EQ(view.root().get_hello_sketch(sketch)->visible, (std::vector<bool>{true, false}));
    EXPECT_EQ(view.root().get_hello_sketch(sketch)->traces, traces);
}

// A shared array an extension keeps after its view closes stays as it was
// when the field is updated; copying the object shares it.
TEST(HelloExt, ATableHeldAfterAnUpdateIsUnchanged)
{
    le::Session session;
    le::HelloTableId table;
    {
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        table = view.create_hello_table({.library = library, .name = "t1", .values = std::vector<double>{0.5, 1.5, 2.5}}).value();
    }
    le::SharedArray<double> held;
    {
        const le::ext::ReadView view = session.read();
        held = view.root().get_hello_table(table)->values;
        const le::HelloTableData copy = *view.root().get_hello_table(table);
        EXPECT_TRUE(copy.values.shares(held));
    }
    ASSERT_TRUE(session.write("update the table").update_hello_table(table, {.values = std::vector<double>{9.0}}));
    EXPECT_EQ(held, (std::vector<double>{0.5, 1.5, 2.5}));
    EXPECT_EQ(session.read().root().get_hello_table(table)->values, std::vector<double>{9.0});
    ASSERT_TRUE(session.write().undo());
    EXPECT_EQ(session.read().root().get_hello_table(table)->values, (std::vector<double>{0.5, 1.5, 2.5}));
}

// One SharedArray passed to several creates is stored once; equal values
// from separate vectors are not shared.
TEST(HelloExt, TablesCreatedFromOneArrayShareIt)
{
    le::Session session;
    le::ext::WriteView view = session.write();
    const le::LibraryId library = view.create_library({.name = "lib"}).value();
    const le::SharedArray<double> values{0.01, 0.05, 0.2};
    const le::HelloTableId a = view.create_hello_table({.library = library, .name = "a", .values = values}).value();
    const le::HelloTableId b = view.create_hello_table({.library = library, .name = "b", .values = values}).value();
    const le::HelloTableId c = view.create_hello_table({.library = library, .name = "c", .values = std::vector<double>{0.01, 0.05, 0.2}}).value();
    EXPECT_TRUE(view.root().get_hello_table(a)->values.shares(values));
    EXPECT_TRUE(view.root().get_hello_table(b)->values.shares(values));
    EXPECT_FALSE(view.root().get_hello_table(c)->values.shares(values));
    EXPECT_EQ(view.root().get_hello_table(c)->values, values);
}

TEST(HelloExt, NotesRoundTripThroughANativeFile)
{
    const std::filesystem::path path = scratch_path("notes_test.led");
    {
        le::Session session;
        add_two_notes(session);
        ASSERT_TRUE(session.write().write_db(path, true));
    }
    const std::string info = le::db_info(path).value();
    const std::string schema = kSchemaVersion;
    EXPECT_NE(info.find("extension hello_ext 0.1.0 (schema " + schema + "): this build has schema " + schema), std::string::npos) << info;

    le::Session session;
    ASSERT_TRUE(session.write().read_db(path, true));
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_EQ(hello::notes_on(ctx, "lib1"), (std::vector<std::string>{"route the clock first", "then the resets"}));
    std::filesystem::remove(path);
}

// Physical quantities are saved as the SI doubles they hold: a single value,
// an optional one, a shared array and a list.
TEST(HelloExt, DelaysRoundTripThroughANativeFile)
{
    const std::filesystem::path path = scratch_path("delays.led");
    {
        le::Session session;
        le::ext::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        view.create_hello_delay({.library = library, .name = "d1", .delay = 1.5e-9, .load = 2e-15, .slews = std::vector<double>{5e-11, 1e-10}, .loads = {1e-15, 4e-15}})
            .value();
        view.create_hello_delay({.library = library, .name = "d2", .delay = -3e-12}).value();
        ASSERT_TRUE(view.write_db(path, true));
    }
    le::Session session;
    ASSERT_TRUE(session.write().read_db(path, true));
    std::filesystem::remove(path);
    const le::ext::ReadView view = session.read();
    const le::HelloDelayData *d1 = view.root().get_hello_delay(view.get_hello_delays({.name = "d1"}).value().at(0));
    EXPECT_EQ(d1->delay, 1.5e-9);
    EXPECT_EQ(d1->load, 2e-15);
    EXPECT_EQ(d1->slews, (std::vector<double>{5e-11, 1e-10}));
    EXPECT_EQ(d1->loads, (std::vector<double>{1e-15, 4e-15}));
    const le::HelloDelayData *d2 = view.root().get_hello_delay(view.get_hello_delays({.name = "d2"}).value().at(0));
    EXPECT_EQ(d2->delay, -3e-12);
    EXPECT_EQ(d2->load, std::nullopt);
    EXPECT_TRUE(d2->slews.empty());
    EXPECT_DOUBLE_EQ(view.property(view.get_hello_delays({.name = "d1"}).value().at(0), ".delay").value()->double_value, 1.5); // ns
}

// Deleting a net (Tcl's delete_net) deletes a HelloNetNote on it, and one on
// a route of that net with the route; one undo brings both back.
TEST(HelloExt, DeletingANetDeletesItsNotesAndItsRoutesNotes)
{
    le::Session session;
    le::NetId net;
    le::RouteId route;
    le::HelloNetNoteId on_net;
    le::HelloNetNoteId on_route;
    {
        le::WriteView view = session.write();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "top"}).value();
        const le::SchematicId schematic = view.create_schematic({.design = design}).value();
        const le::LayoutId layout = view.create_layout({.design = design}).value();
        net = view.create_net({.schematic = schematic, .name = "clk"}).value();
        route = view.create_route({.layout = layout, .name = "clk", .net = net}).value();
        on_net = view.create_hello_net_note({.net = net, .body = "keep it short"}).value();
        on_route = view.create_hello_net_note({.route = route, .body = "on M2"}).value();
    }

    ASSERT_TRUE(session.write("delete_net clk").delete_net_cascade(net));
    {
        le::WriteView view = session.write();
        EXPECT_EQ(view.root().get_route(route), nullptr);
        EXPECT_TRUE(view.root().get_hello_net_note_ids().empty());
        EXPECT_FALSE(view.update_hello_net_note(on_net, {.body = "gone"}));
        EXPECT_FALSE(view.delete_hello_net_note(on_route));
    }

    // Nothing of them is saved.
    const std::filesystem::path path = scratch_path("deleted_net_notes.led");
    ASSERT_TRUE(session.write().write_db(path));
    {
        le::Session reloaded;
        ASSERT_TRUE(reloaded.write().read_db(path));
        EXPECT_TRUE(reloaded.read().root().get_hello_net_note_ids().empty());
    }
    std::filesystem::remove(path);

    ASSERT_EQ(session.write().undo(), true);
    {
        const le::ReadView view = session.read();
        ASSERT_NE(view.root().get_hello_net_note(on_net), nullptr);
        ASSERT_NE(view.root().get_hello_net_note(on_route), nullptr);
        EXPECT_EQ(view.root().get_net_hello_net_notes(net), std::vector<le::HelloNetNoteId>{on_net});
        EXPECT_EQ(view.root().get_route_hello_net_notes(route), std::vector<le::HelloNetNoteId>{on_route});
    }
    ASSERT_EQ(session.write().redo(), true);
    EXPECT_TRUE(session.read().root().get_hello_net_note_ids().empty());
    EXPECT_EQ(session.read().root().get_net(net), nullptr);
}

TEST(HelloExt, EverySchemaVersionsGoldenFileStillLoads)
{
    if (!std::filesystem::exists(kGoldenDir))
        GTEST_SKIP() << "no golden files yet - write the first with --gtest_also_run_disabled_tests --gtest_filter='*WriteGolden*'";
    int loaded = 0;
    for (const auto &version : std::filesystem::directory_iterator(kGoldenDir))
    {
        le::Session session;
        const std::filesystem::path file = version.path() / "notes.led";
        ASSERT_TRUE(session.write().read_db(file, true)) << file;
        le::ext::ExtensionContext ctx = context(session);
        EXPECT_EQ(hello::notes_on(ctx, "lib1"), (std::vector<std::string>{"route the clock first", "then the resets"})) << file;
        // From 0.7.0, a probe whose references keep their placement.
        const le::ext::ReadView view = session.read();
        for (const le::HelloProbeId probe : view.root().get_hello_probe_ids())
        {
            const le::HelloProbeData *data = view.root().get_hello_probe(probe);
            EXPECT_EQ(data->net.occurrence.path.size(), 1u) << file;
            ASSERT_EQ(data->pins.size(), 1u) << file;
            EXPECT_EQ(data->pins[0].occurrence.path, data->net.occurrence.path) << file;
        }
        // From 0.8.0, a delay with each kind of physical quantity field.
        for (const le::HelloDelayId delay : view.root().get_hello_delay_ids())
        {
            const le::HelloDelayData *data = view.root().get_hello_delay(delay);
            EXPECT_EQ(data->delay, 1.5e-9) << file;
            EXPECT_EQ(data->load, 2e-15) << file;
            EXPECT_EQ(data->slews, (std::vector<double>{5e-11, 1e-10})) << file;
            EXPECT_EQ(data->loads, std::vector<double>{1e-15}) << file;
        }
        ++loaded;
    }
    EXPECT_GE(loaded, 1);
}

// db_info lists the extension migrations an older file needs; migrate_db
// runs them and leaves none.
TEST(HelloExt, AnOlderFileListsItsMigrationsAndMigrateDbRunsThem)
{
    const std::filesystem::path oldest = kGoldenDir / "0.1.0" / "notes.led";
    if (!std::filesystem::exists(oldest) || kSchemaVersion == std::string("0.1.0"))
        GTEST_SKIP() << "no older schema version's golden file to migrate yet";
    const std::string info = le::db_info(oldest).value();
    EXPECT_NE(info.find("hello_ext 0.2.0: HelloNote.text renamed to body"), std::string::npos) << info;
    EXPECT_NE(info.find("hello_ext 0.4.0: HelloPin added, owning Shapes"), std::string::npos) << info;
    EXPECT_NE(info.find("hello_ext 0.5.0: marker names unique per layout"), std::string::npos) << info;
    EXPECT_NE(info.find("hello_ext 0.6.0: HelloNetNote added, on a Net or a Route"), std::string::npos) << info;
    EXPECT_NE(info.find("hello_ext 0.7.0: HelloProbe saved, with its occurrence references"), std::string::npos) << info;
    EXPECT_NE(info.find("hello_ext 0.8.0: HelloDelay saved, with its physical quantities"), std::string::npos) << info;

    const std::string path = scratch_path("migrated.led").string();
    const std::expected<std::string, std::string> summary = le::migrate_db(oldest, path);
    ASSERT_TRUE(summary) << summary.error();
    EXPECT_NE(summary->find("applied hello_ext migration to 0.2.0"), std::string::npos) << *summary;
    EXPECT_NE(le::db_info(path).value().find("migrations to run: none"), std::string::npos);
    le::Session session;
    ASSERT_TRUE(session.write().read_db(path, true));
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_EQ(hello::notes_on(ctx, "lib1"), (std::vector<std::string>{"route the clock first", "then the resets"}));
    std::filesystem::remove(path);
}

// Run once per new schema version (--gtest_also_run_disabled_tests
// --gtest_filter='*WriteGolden*'), then commit the file.
TEST(HelloExt, DISABLED_WriteGoldenFileForThisSchemaVersion)
{
    le::Session session;
    add_two_notes(session);
    add_marker(session);
    {
        // And a HelloPin owning a shape, in a layout of its own.
        le::WriteView view = session.write();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "pins"}).value(), .name = "top"}).value();
        const le::LayoutId pins = view.create_layout({.design = design}).value();
        const le::HelloPinId pin = view.create_hello_pin({.layout = pins}).value();
        view.build_shape(le::ShapeOwner::hello_pin(pin)).rect(1.0, 1.0, 2.0, 2.0).create().value();
    }
    {
        // And a HelloNetNote on a net.
        le::WriteView view = session.write();
        const le::DesignId design = view.create_design({.library = view.create_library({.name = "nets"}).value(), .name = "top"}).value();
        const le::SchematicId schematic = view.create_schematic({.design = design}).value();
        const le::NetId net = view.create_net({.schematic = schematic, .name = "clk"}).value();
        view.create_hello_net_note({.net = net, .body = "keep it short"}).value();
    }
    {
        // And a HelloProbe on a pin two levels down, and on a net.
        le::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "probes"}).value();
        const le::DesignId leaf = view.create_design({.library = library, .name = "leaf"}).value();
        view.create_schematic({.design = leaf}).value();
        const le::DesignId mid = view.create_design({.library = library, .name = "mid"}).value();
        const le::SchematicId mid_schematic = view.create_schematic({.design = mid}).value();
        const le::InstanceId u_leaf = view.create_instance({.schematic = mid_schematic, .name = "u_leaf", .reference_design = leaf}).value();
        const le::DesignId top = view.create_design({.library = library, .name = "top"}).value();
        const le::SchematicId top_schematic = view.create_schematic({.design = top}).value();
        const le::InstanceId u_mid = view.create_instance({.schematic = top_schematic, .name = "u_mid", .reference_design = mid}).value();
        const le::PinId pin = view.create_pin({.instance = u_leaf, .name = "a"}).value();
        const le::NetId net = view.create_net({.schematic = mid_schematic, .name = "n"}).value();
        view.create_hello_probe({.library = library, .name = "p", .net = {net, {{u_mid}}}, .pins = {{pin, {{u_mid}}}}}).value();
    }
    {
        // And a HelloDelay with each kind of physical quantity field.
        le::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "delays"}).value();
        view.create_hello_delay({.library = library, .name = "d", .delay = 1.5e-9, .load = 2e-15, .slews = std::vector<double>{5e-11, 1e-10}, .loads = {1e-15}})
            .value();
    }
    std::filesystem::create_directories(kGoldenDir / kSchemaVersion);
    ASSERT_TRUE(session.write().write_db(kGoldenDir / kSchemaVersion / "notes.led", true));
}

// hello_ext's section of settings.json: saved with the core settings, its
// own version beside it; another extension's section survives a build
// without that extension.
TEST(HelloExt, ItsSettingsSectionRoundTripsAndOthersAreKept)
{
    le::ext::register_all();
    const std::filesystem::path path = scratch_path("settings_test.json");
    {
        le::Session session;
        context(session).data<hello::State>().library_name = "mine";
        ASSERT_TRUE(session.write().save_settings(path));
    }
    std::ifstream in(path);
    nlohmann::json saved = nlohmann::json::parse(in);
    EXPECT_EQ(saved["extensions"]["hello_ext"], (nlohmann::json{{"library_name", "mine"}, {"version", 1}}));

    saved["extensions"]["other_ext"] = {{"version", 3}, {"colour", "red"}};
    std::ofstream(path) << saved.dump();
    le::Session session;
    ASSERT_TRUE(session.write().load_settings(path));
    EXPECT_EQ(context(session).data<hello::State>().library_name, "mine");
    ASSERT_TRUE(session.write().save_settings(path));
    std::ifstream again(path);
    EXPECT_EQ(nlohmann::json::parse(again)["extensions"]["other_ext"], (nlohmann::json{{"version", 3}, {"colour", "red"}}));
    std::filesystem::remove(path);
}

TEST(HelloExt, RegistersItsOverlaysAndMode)
{
    le::ext::register_all();
    int overlays = 0;
    for (const auto &[extension, draw] : le::ext::registry().overlays())
        overlays += extension == "hello_ext" && draw != nullptr;
    EXPECT_EQ(overlays, 2); // the origin marker and the hello_mark mode's preview
    const le::ext::ModeInfo *mode = le::ext::registry().find_mode("hello_mark");
    ASSERT_NE(mode, nullptr);
    EXPECT_FALSE(mode->description.empty());
}

// HelloMarker owns Shapes (an owner option codegen adds to Shape for it):
// created with a hello_marker owner, deleted with the marker, undone
// together and saved.
TEST(HelloExt, MarkersOwnShapes)
{
    le::Session session;
    le::HelloMarkerId marker;
    {
        le::Transaction transaction = session.transaction("markers");
        marker = add_marker(session);
    }
    EXPECT_EQ(markers_and_shapes(session), (std::pair<size_t, size_t>{1, 1}));

    ASSERT_TRUE(session.write("delete marker").delete_hello_marker(marker));
    EXPECT_EQ(markers_and_shapes(session), (std::pair<size_t, size_t>{0, 0}));
    EXPECT_EQ(session.read().root().get_shape_ids().size(), 0u) << "the shape goes with its marker";
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(markers_and_shapes(session), (std::pair<size_t, size_t>{1, 1}));

    const std::filesystem::path path = scratch_path("markers_test.led");
    ASSERT_TRUE(session.write().write_db(path, true));
    le::Session loaded;
    ASSERT_TRUE(loaded.write().read_db(path, true));
    EXPECT_EQ(markers_and_shapes(loaded), (std::pair<size_t, size_t>{1, 1}));
    std::filesystem::remove(path);
}

// HelloMarker has render=: its shapes draw on the HELLO_MARKER row of the
// Layout view, a click selects the marker, and an edit redraws them.
TEST(HelloExt, MarkersDrawAndSelectInTheLayoutView)
{
    le::ext::register_all();
    le::Session session;
    le::ShapeId shape;
    le::HelloMarkerId marker;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        marker = view.create_hello_marker({.layout = top.layout, .name = "clock_root"}).value();
        shape = view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(0.0, 0.0, 2.0, 1.0).create().value();
        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(200, 100);
        view.fit_view(10);
    }
    EXPECT_TRUE(lit(session, 60, 30)) << "the marker's rect fills the view";

    click(session, 100, 50);
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{marker});

    // Moving the marker's shape out of the way redraws its chunk.
    {
        le::WriteView view = session.write();
        const le::Units units = view.units().value();
        ASSERT_TRUE(view.update_shape(shape, {.rects = le::CompactVector<le::Rect>{units.to_dbu(le::RectUm{{10.0, 10.0}, {11.0, 11.0}})}}));
    }
    EXPECT_FALSE(lit(session, 60, 30)) << "away from the cursor box the click left at (100, 50)";
}

// HelloPin has render=Render(..., tiled=True): a layout's pins are split into
// spatial tiles. Enough pins for several tiles draw and select, and moving
// one into another tile redraws both tiles.
TEST(HelloExt, TiledPinsDrawSelectAndMoveBetweenTiles)
{
    le::ext::register_all();
    le::Session session;
    le::ShapeId lone;
    le::HelloPinId lone_pin;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        add_die_area(view, top.layout);
        const auto add_pin = [&](double x, double y, double size)
        {
            const le::HelloPinId pin = view.create_hello_pin({.layout = top.layout}).value();
            return std::pair{pin, view.build_shape(le::ShapeOwner::hello_pin(pin)).rect(x, y, x + size, y + size).create().value()};
        };
        // 6000 small pins in the left half (three tiles' worth), and one big
        // one alone at (73..77, 73..77) um.
        for (int i = 0; i < 6000; ++i)
            add_pin(0.8 * (i % 60), (i / 60) * 1.0, 0.4);
        std::tie(lone_pin, lone) = add_pin(73, 73, 4);

        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(400, 400);
        view.fit_view(0); // 4 px per um: (x, y) um is pixel (4x, 400 - 4y)
    }
    EXPECT_TRUE(lit(session, 300, 100)) << "the lone pin at (75, 75) um";
    EXPECT_FALSE(lit(session, 300, 300)) << "nothing at (75, 25) um yet";

    click(session, 300, 100);
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{lone_pin});
    click(session, 10, 10); // empty space: deselect, and move the cursor box away

    // Into another tile: drawn there, gone from where it was.
    {
        le::WriteView view = session.write();
        const le::Units units = view.units().value();
        ASSERT_TRUE(view.update_shape(lone, {.rects = le::CompactVector<le::Rect>{units.to_dbu(le::RectUm{{73.0, 23.0}, {77.0, 27.0}})}}));
    }
    EXPECT_TRUE(lit(session, 300, 300));
    EXPECT_FALSE(lit(session, 300, 100));
}

// HelloPin is also per_layer: a pin's shapes draw in the helloPin column of
// their layer's row, so hiding the layer or the purpose hides them and the
// layer's selectable toggle applies; a pin with no layer stays on the
// HELLO_PIN row.
TEST(HelloExt, PinsOnALayerDrawAndSelectInThatLayersRow)
{
    le::ext::register_all();
    const std::optional<le::ViewLayerPurpose> hello_pin = purpose_named("helloPin");
    ASSERT_TRUE(hello_pin.has_value());

    le::Session session;
    le::HelloPinId on_m1;
    le::HelloPinId no_layer;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        const le::LayerId m1 = view.create_layer({.technology = view.current_technology(), .name = "M1", .type = "ROUTING"}).value();
        add_die_area(view, top.layout);
        const auto add_pin = [&](le::LayerId layer, double x, double y)
        {
            const le::HelloPinId pin = view.create_hello_pin({.layout = top.layout}).value();
            le::ShapeBuilder shape = view.build_shape(le::ShapeOwner::hello_pin(pin));
            if (layer.valid())
                shape.layer(layer);
            EXPECT_TRUE(shape.rect(x, y, x + 10, y + 10).create());
            return pin;
        };
        on_m1 = add_pin(m1, 20, 70);                // pixels (80..120, 80..120)
        no_layer = add_pin(le::LayerId{}, 70, 70);  // pixels (280..320, 80..120)

        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(400, 400);
        view.fit_view(0); // 4 px per um: (x, y) um is pixel (4x, 400 - 4y)
    }
    EXPECT_TRUE(lit(session, 100, 100)) << "the M1 pin";
    EXPECT_TRUE(lit(session, 300, 100)) << "the pin with no layer";

    session.write().set_layer_visible("M1", false);
    EXPECT_FALSE(lit(session, 100, 100)) << "hidden with M1";
    EXPECT_TRUE(lit(session, 300, 100)) << "on the HELLO_PIN row, not M1";
    session.write().set_layer_visible("M1", true);
    session.write().set_purpose_visible(*hello_pin, false);
    EXPECT_FALSE(lit(session, 100, 100)) << "hidden with the purpose";
    EXPECT_FALSE(lit(session, 300, 100));
    session.write().set_purpose_visible(*hello_pin, true);

    click(session, 100, 100);
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{on_m1});
    click(session, 380, 380); // empty space: deselect
    ASSERT_TRUE(session.read().selection().empty());

    session.write().set_layer_selectable("M1", false);
    click(session, 100, 100);
    EXPECT_TRUE(session.read().selection().empty()) << "M1 isn't selectable";
    click(session, 300, 100);
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{no_layer});
}

// A rendered object is selected whole: a click or a rubber band over any of
// its shapes selects it once, select() and the selection round-trip its id,
// its outline covers every shape, and it isn't picked while its purpose
// isn't selectable.
TEST(HelloExt, MarkersAreSelectedWhole)
{
    le::ext::register_all();
    const std::optional<le::ViewLayerPurpose> hello_marker = purpose_named("helloMarker");
    ASSERT_TRUE(hello_marker.has_value());

    le::Session session;
    le::HelloMarkerId marker;
    le::ShapeId first;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        add_die_area(view, top.layout);
        marker = view.create_hello_marker({.layout = top.layout, .name = "clock_root"}).value();
        // Two overlapping shapes and one apart: pixels (80..160, 240..320)
        // and (280..320, 80..120).
        first = view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(20, 20, 40, 40).create().value();
        ASSERT_TRUE(view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(25, 25, 35, 35).create());
        ASSERT_TRUE(view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(70, 70, 80, 80).create());
        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(400, 400);
        view.fit_view(0); // 4 px per um: (x, y) um is pixel (4x, 400 - 4y)
    }
    const le::SelectedObject whole = *le::rendered_object(marker);

    click(session, 120, 280); // over both overlapping shapes
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{marker});
    click(session, 120, 280); // clicking again cycles to nothing new: still the marker
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{marker});

    // select() round-trips it, and fitting the view to the selection covers
    // every one of its shapes.
    {
        le::WriteView view = session.write();
        view.clear_selection();
        ASSERT_TRUE(view.select(std::get<le::RenderedObject>(whole)));
        EXPECT_EQ(std::vector<le::SelectedObject>(view.selection().begin(), view.selection().end()), std::vector<le::SelectedObject>{whole});
        view.key_down(le::Key::CTRL);
        view.key_down(le::Key::FIT);
        view.key_up(le::Key::FIT);
        view.key_up(le::Key::CTRL);
        const le::Rect area = view.view().visible_area;
        const le::Units units = view.units().value();
        EXPECT_LE(area.ll.x, units.to_dbu(20.0));
        EXPECT_GE(area.ur.x, units.to_dbu(80.0));
        EXPECT_GT(area.ll.x, units.to_dbu(10.0)) << "fitted to the marker, not the 100 um die";
        view.fit_view(0);
    }

    // A rubber band enclosing only the far shape still selects the marker,
    // once.
    click(session, 380, 380);
    ASSERT_TRUE(session.read().selection().empty());
    drag(session, 270, 130, 330, 70);
    EXPECT_EQ(selected_objects(session), std::vector<le::ObjectId>{marker});

    // Its properties are the marker's (the Property Viewer's).
    EXPECT_FALSE(session.read().properties(le::object_id(std::get<le::RenderedObject>(whole))).empty());

    // Not picked while its purpose isn't selectable.
    click(session, 380, 380);
    session.write().set_purpose_selectable(*hello_marker, false);
    click(session, 120, 280);
    EXPECT_TRUE(session.read().selection().empty());
    drag(session, 270, 130, 330, 70);
    EXPECT_TRUE(session.read().selection().empty());
    session.write().set_purpose_selectable(*hello_marker, true);

    // Gone with the marker.
    {
        le::WriteView view = session.write();
        ASSERT_TRUE(view.select(std::get<le::RenderedObject>(whole)));
        ASSERT_TRUE(view.delete_hello_marker(marker));
        EXPECT_FALSE(view.select(std::get<le::RenderedObject>(whole))) << "no such object";
    }
    EXPECT_FALSE(session.read().shape_bbox({le::GeometryId(first)})) << "its shapes went with it";
}

// In Edit mode, Move moves every shape of a selected marker by the same
// offset and Delete deletes the marker, shapes and all, each one undo step.
TEST(HelloExt, EditModeMovesAndDeletesMarkersWhole)
{
    le::ext::register_all();
    le::Session session;
    le::HelloMarkerId marker;
    le::ShapeId near;
    le::ShapeId far;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        add_die_area(view, top.layout);
        marker = view.create_hello_marker({.layout = top.layout, .name = "clock_root"}).value();
        near = view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(20, 20, 40, 40).create().value();
        far = view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(70, 70, 80, 80).create().value();
        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(400, 400);
        view.fit_view(0); // 4 px per um: (x, y) um is pixel (4x, 400 - 4y)
        view.set_mode(le::InteractionMode::EDIT);
        ASSERT_TRUE(view.select(*le::rendered_object(marker)));
    }
    const auto rect_of = [&](le::ShapeId shape) { return session.read().root().get_shape(shape)->rects[0]; };
    const le::Rect near_before = rect_of(near);
    const le::Rect far_before = rect_of(far);

    session.write().arm_move();
    ASSERT_TRUE(session.read().move_armed());
    session.write().set_mouse_position(120, 280);
    click(session, 120, 280); // the start point
    session.write().set_mouse_position(160, 280); // 10 um right
    click(session, 160, 280);

    const le::Rect near_after = rect_of(near);
    const le::Rect far_after = rect_of(far);
    const int64_t dx = near_after.ll.x - near_before.ll.x;
    EXPECT_GT(dx, 0);
    EXPECT_EQ(near_after.ll.y, near_before.ll.y);
    EXPECT_EQ(far_after.ll.x - far_before.ll.x, dx) << "every shape moves by the same offset";
    EXPECT_EQ(far_after.ur.x - far_before.ur.x, dx);
    EXPECT_EQ(far_after.ll.y, far_before.ll.y);

    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(rect_of(near), near_before) << "one undo step restores every shape";
    EXPECT_EQ(rect_of(far), far_before);
    ASSERT_EQ(session.write().redo(), true);
    EXPECT_EQ(rect_of(far), far_after);
    session.write().cancel_move();

    EXPECT_EQ(session.write().delete_selected_pieces(), 1u);
    EXPECT_EQ(session.read().root().get_hello_marker(marker), nullptr);
    EXPECT_EQ(session.read().root().get_shape(near), nullptr) << "its shapes go with it";
    EXPECT_TRUE(session.read().selection().empty());

    ASSERT_EQ(session.write().undo(), true);
    ASSERT_NE(session.read().root().get_hello_marker(marker), nullptr);
    EXPECT_EQ(session.read().root().get_hello_marker_shapes(marker).size(), 2u);
    EXPECT_EQ(rect_of(far), far_after);
    ASSERT_EQ(session.write().redo(), true);
    EXPECT_EQ(session.read().root().get_hello_marker(marker), nullptr);
}

// HelloMarker is labelled with its name (render=Render(..., label_field="name")):
// a named marker draws text over its fill that an unnamed one doesn't, and
// the label hides with the marker's row.
TEST(HelloExt, MarkersAreLabelledWithTheirNames)
{
    le::ext::register_all();
    const std::optional<le::ViewLayerPurpose> hello_marker = purpose_named("helloMarker");
    ASSERT_TRUE(hello_marker.has_value());

    le::Session session;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        add_die_area(view, top.layout);
        // Two identical 40 x 10 um markers, one named, one not.
        for (const auto &[name, y] : {std::pair{"WWWWWWWW", 60.0}, std::pair{"", 20.0}})
        {
            const le::HelloMarkerId marker = view.create_hello_marker({.layout = top.layout, .name = name}).value();
            view.build_shape(le::ShapeOwner::hello_marker(marker)).rect(5.0, y, 45.0, y + 10.0).create().value();
        }
        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(400, 400);
        view.fit_view(0); // 4 px per um: (x, y) um is pixel (4x, 400 - 4y)
    }
    // How many interior pixels differ between the named marker (pixels
    // y 120..160) and the unnamed one (y 280..320), at the same offsets.
    const auto differing_pixels = [&]
    {
        const le::RenderedFrame frame = session.renderer().render();
        if (frame.empty())
            return -1;
        int differing = 0;
        for (int dy = 4; dy < 36; ++dy)
            for (int x = 24; x < 176; ++x)
            {
                const uint8_t *named = frame.data + (120 + dy) * frame.row_bytes + x * 4;
                const uint8_t *unnamed = frame.data + (280 + dy) * frame.row_bytes + x * 4;
                differing += std::memcmp(named, unnamed, 4) != 0;
            }
        return differing;
    };
    EXPECT_GT(differing_pixels(), 50) << "the name is drawn";

    session.write().set_purpose_visible(*hello_marker, false);
    EXPECT_EQ(differing_pixels(), 0) << "hidden with the markers";
}

// The overlay reads show_origin on the render thread while the GUI's menu
// item toggles it: both go through with_data<State>().
TEST(HelloExt, TheOverlayReadsItsStateWhileAnotherThreadWritesIt)
{
    le::ext::register_all();
    le::Session session;
    {
        le::WriteView view = session.write();
        const OpenLayout top = open_new_layout(view);
        ASSERT_TRUE(view.open_layout(top.design));
        view.set_viewport_size(200, 100);
        view.fit_view(10);
    }

    std::atomic<bool> done = false;
    std::thread toggler([&]
                        {
                            le::ext::ExtensionContext ctx = context(session);
                            while (!done)
                                ctx.with_data<hello::State>([](hello::State &state) { state.show_origin = !state.show_origin; }); });
    for (int i = 0; i < 200; ++i)
    {
        session.write().set_mouse_position(i % 200, 50); // recomposes, so the overlay runs
        ASSERT_FALSE(session.renderer().render().empty());
    }
    done = true;
    toggler.join();
}

TEST(HelloExt, ResolvesItsOwnTokensFromCpp)
{
    le::Session session;
    const le::HelloMarkerId marker = add_marker(session);
    add_two_notes(session);
    {
        le::WriteView view = session.write();
        ASSERT_TRUE(view.set_current_layout(view.root().get_hello_marker(marker)->layout));
    }
    const le::ReadView view = session.read();
    // A marker's name is looked up in the current layout.
    EXPECT_EQ(view.resolve_token<le::HelloMarkerId>("hello_marker:clock_root"), marker);
    EXPECT_EQ(view.resolve_token("hello_marker:nope").error(),
              "unknown hello_marker \"hello_marker:nope\" - expected a hello_marker:<name> token");
    // A note has no name: its token is its id packed into one integer.
    const le::HelloNoteId note = view.root().get_hello_note_ids().front();
    const std::string token = "hello_note:" + std::to_string((static_cast<int64_t>(note.generation) << 32) | note.index);
    EXPECT_EQ(view.resolve_token(token), le::ObjectId(note));
    EXPECT_EQ(view.resolve_token<le::HelloNoteId>("hello_marker:clock_root").error(),
              "expected a hello_note token, got a hello_marker token \"hello_marker:clock_root\"");
}

TEST(HelloExt, ReadsLibertyFunctions)
{
    struct Functions : le::liberty::NullVisitor
    {
        std::vector<std::string> found;
        void simple(std::string_view name, const le::liberty::Value &value, const le::liberty::Location &) override
        {
            if (name == "function")
                if (const auto function = le::liberty::Function::parse(value.text))
                    found.push_back(function->to_string());
        }
    } functions;
    const auto read = le::liberty::parse_text("library (l) { cell (NAND) { pin (Z) { function : \"(A B)'\"; } } }", "l.lib", functions);
    EXPECT_TRUE(read.ok());
    EXPECT_EQ(functions.found, std::vector<std::string>{"!(A & B)"});
}
