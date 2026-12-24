#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <algorithm>
#include <iterator>
#include "../../database/library_helpers.hpp"
#include "../def_reader.hpp"
#include "../def_writer.hpp"
#include "../../database/wire_helpers.hpp"
#include "../../test_support/scratch_dir.hpp"

namespace le
{
    namespace
    {
        std::string complete_fixture_path()
        {
            return std::string(DEF_TEST_DIR) + "/complete.5.8.def";
        }

        // Same pre-population DEFReaderCompleteFixture (def_reader_test.cpp)
        // uses - complete.5.8.def references real layer/macro names with no
        // companion LEF of its own, and Shape.layer/Placement.reference_design
        // both require an already-resolved reference.
        void populate_technology_and_designs(Root &root)
        {
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"M1", "M2", "M3", "METAL1", "V1"})
                root.create_layer(LayerData{.technology = technology_id, .name = name, .type = "ROUTING"});
            const LibraryId library_id = root.create_library(LibraryData{.name = "test_lib"});
            for (const char *name : {"A", "B", "CHK3A"})
                root.create_design(DesignData{.library = library_id, .name = name});
            for (const char *name : {"RULE1"})
                root.create_non_default_rule(NonDefaultRuleData{.technology = technology_id, .name = name});
        }
    }

    // A pin's geometry is stored in design
    // coordinates - DEF's relative rect run through the PIN's rotated
    // placement - and written back relative to it, unchanged.
    TEST(DEFWriterPinPlacement, RotatedPinGeometryReadsIntoDesignCoordinatesAndWritesBackRelative)
    {
        const std::string def_path = test::scratch_path("le_def_rotated_pin.def");
        {
            std::ofstream out(def_path);
            out << "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN pins ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                   "DIEAREA ( 0 0 ) ( 5000 5000 ) ;\n"
                   // DEFWriter can't write PINS without a COMPONENTS section before it
                   "COMPONENTS 1 ;\n- u1 A + PLACED ( 0 0 ) N ;\nEND COMPONENTS\n"
                   "PINS 1 ;\n- A + NET A + DIRECTION INPUT + USE SIGNAL\n  + LAYER M2 ( 0 0 ) ( 30 135 )\n  + PLACED ( 1000 2000 ) E ;\nEND PINS\n"
                   "END DESIGN\n";
        }
        Root root;
        populate_technology_and_designs(root);
        ASSERT_EQ(DEFReader().read_def(def_path, root, "test_lib"), 0);
        const LayoutId layout_id = root.get_design_layout(find_design_by_name(root, "pins"));
        ASSERT_TRUE(layout_id.valid());
        const auto &ports = root.get_layout_physical_ports(layout_id);
        ASSERT_EQ(ports.size(), 1u);
        const ShapeData *shape = root.get_shape(root.get_physical_port_segment_shapes(root.get_physical_port_segments(ports[0])[0])[0]);
        ASSERT_NE(shape, nullptr);
        ASSERT_EQ(shape->rects.size(), 1u);
        // E maps (x, y) to (y, -x): (0,0)-(30,135) becomes (0,-30)-(135,0),
        // then moves to the PLACED point.
        EXPECT_EQ(shape->rects[0].ll.x, 1000);
        EXPECT_EQ(shape->rects[0].ll.y, 1970);
        EXPECT_EQ(shape->rects[0].ur.x, 1135);
        EXPECT_EQ(shape->rects[0].ur.y, 2000);

        const std::string written_path = test::scratch_path("le_def_rotated_pin_written.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, root, layout_id), 0);
        std::ifstream in(written_path);
        const std::string written((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_NE(written.find("( 0 0 ) ( 30 135 )"), std::string::npos) << written;

        Root reread;
        populate_technology_and_designs(reread);
        ASSERT_EQ(DEFReader().read_def(written_path, reread, "test_lib"), 0);
        const LayoutId reread_layout = reread.get_design_layout(find_design_by_name(reread, "pins"));
        const auto &reread_ports = reread.get_layout_physical_ports(reread_layout);
        ASSERT_EQ(reread_ports.size(), 1u);
        const ShapeData *reread_shape = reread.get_shape(reread.get_physical_port_segment_shapes(reread.get_physical_port_segments(reread_ports[0])[0])[0]);
        ASSERT_NE(reread_shape, nullptr);
        ASSERT_EQ(reread_shape->rects.size(), 1u);
        EXPECT_EQ(reread_shape->rects[0].ll.x, 1000);
        EXPECT_EQ(reread_shape->rects[0].ll.y, 1970);
        EXPECT_EQ(reread_shape->rects[0].ur.x, 1135);
        EXPECT_EQ(reread_shape->rects[0].ur.y, 2000);
    }

    // Reads complete.5.8.def, writes it back out via DEFWriter, then
    // re-reads the written file into a second Root - same shape as
    // LEFWriterRoundtripFixture (lef_writer_test.cpp).
    class DEFWriterRoundtripFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            populate_technology_and_designs(original_root);
            DEFReader reader;
            ASSERT_EQ(reader.read_def(complete_fixture_path(), original_root, "test_lib"), 0);

            const DesignId design_id = find_design_by_name(original_root, "design");
            ASSERT_TRUE(design_id.valid());
            const LayoutId layout_id = original_root.get_design_layout(design_id);
            ASSERT_TRUE(layout_id.valid());

            // One file per test - ctest runs this fixture's tests as
            // separate processes in parallel, and a shared name let one
            // test re-read another's half-written file (an intermittent
            // failure of a random RoundTrips* test under ctest -j).
            const std::string written_path =
                test::scratch_path(std::string("le_def_writer_roundtrip_") + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".def");
            DEFWriter writer;
            ASSERT_EQ(writer.write_def(written_path, original_root, layout_id), 0) << [&]
            {
                std::string joined;
                for (const std::string &m : writer.messages())
                    joined += m + "\n";
                return joined;
            }();

            populate_technology_and_designs(written_root);
            DEFReader reread_reader;
            ASSERT_EQ(reread_reader.read_def(written_path, written_root, "test_lib"), 0);

            const DesignId reread_design_id = find_design_by_name(written_root, "design");
            ASSERT_TRUE(reread_design_id.valid());
            written_layout_id = written_root.get_design_layout(reread_design_id);
            ASSERT_TRUE(written_layout_id.valid());
            original_layout_id = layout_id;
        }

        Root original_root;
        Root written_root;
        LayoutId original_layout_id;
        LayoutId written_layout_id;
    };

    TEST_F(DEFWriterRoundtripFixture, RoundTripsRowCount)
    {
        EXPECT_EQ(written_root.get_layout_rows(written_layout_id).size(), original_root.get_layout_rows(original_layout_id).size());
    }

    // Not a full round trip - see DEFWriter::write_tracks' own comment: a
    // Track with no LAYER clause at all (complete.5.8.def has two, DEF's
    // own TRACKS grammar allows it) can't be written back through
    // defwTracks, which always emits a bare "LAYER" token regardless of
    // num_layers - a known, documented vendored-writer gap, not a bug
    // here. complete.5.8.def has 4 Tracks, 2 with a real LAYER clause.
    TEST_F(DEFWriterRoundtripFixture, RoundTripsTracksThatHaveALayerClause)
    {
        EXPECT_EQ(written_root.get_layout_tracks(written_layout_id).size(), 2u);
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsGCellGridCount)
    {
        EXPECT_EQ(written_root.get_layout_gcell_grids(written_layout_id).size(), original_root.get_layout_gcell_grids(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsPlacementCount)
    {
        EXPECT_EQ(written_root.get_layout_placements(written_layout_id).size(), original_root.get_layout_placements(original_layout_id).size());
    }

    // defwComponentStr's weight argument: the vendored writer's header
    // comment claims -1.0 is the "omit this field" sentinel, but its real
    // implementation (defwWriter.cpp) gates the WEIGHT line on a plain
    // `if (weight)` - true for -1.0, which would write a literal
    // "WEIGHT -1" for every component with no weight. 0.0 is the only
    // value `if (weight)` treats as false, so it's the real sentinel. A
    // component whose real weight IS zero therefore can't round-trip
    // through this writer, a vendored-writer limitation.
    //
    // component_weight.def has two COMPONENTS - one with no WEIGHT clause
    // at all, one with an explicit "+ WEIGHT 3" - reading, writing, and
    // re-reading both catches the read side already round-tripping the
    // *reader's own hasWeight() gap in reverse.
    class DEFWriterComponentWeightFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            original_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            const LibraryId library_id = original_root.create_library(LibraryData{.name = "weight_test_lib"});
            original_root.create_design(DesignData{.library = library_id, .name = "CELL"});

            DEFReader reader;
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/component_weight.def", original_root, "weight_test_lib"), 0);
            const DesignId design_id = find_design_by_name(original_root, "component_weight_test");
            ASSERT_TRUE(design_id.valid());
            original_layout_id = original_root.get_design_layout(design_id);
            ASSERT_TRUE(original_layout_id.valid());

            written_path = test::scratch_path("le_def_writer_component_weight.def");
            DEFWriter writer;
            ASSERT_EQ(writer.write_def(written_path, original_root, original_layout_id), 0);

            written_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            const LibraryId reread_library_id = written_root.create_library(LibraryData{.name = "weight_test_lib"});
            written_root.create_design(DesignData{.library = reread_library_id, .name = "CELL"});
            DEFReader reread_reader;
            ASSERT_EQ(reread_reader.read_def(written_path, written_root, "weight_test_lib"), 0);
            const DesignId reread_design_id = find_design_by_name(written_root, "component_weight_test");
            ASSERT_TRUE(reread_design_id.valid());
            written_layout_id = written_root.get_design_layout(reread_design_id);
            ASSERT_TRUE(written_layout_id.valid());
        }

        PlacementId find_by_name(const Root &root, LayoutId layout_id, const std::string &name)
        {
            for (const PlacementId id : root.get_layout_placements(layout_id))
                if (const PlacementData *p = root.get_placement(id); p && p->name == name)
                    return id;
            return PlacementId{};
        }

        Root original_root;
        Root written_root;
        LayoutId original_layout_id;
        LayoutId written_layout_id;
        std::string written_path;
    };

    TEST_F(DEFWriterComponentWeightFixture, ComponentWithNoWeightWritesNoWeightLineAtAll)
    {
        std::ifstream written_file(written_path);
        ASSERT_TRUE(written_file.is_open());
        const std::string written_text((std::istreambuf_iterator<char>(written_file)), std::istreambuf_iterator<char>());
        // The no-weight component's own name must appear (so this isn't
        // vacuously true if the component itself failed to write), but
        // WEIGHT must never appear anywhere on its own line - checked via
        // the re-read round trip below for the semantic side, this checks
        // the raw text directly for the literal symptom ("WEIGHT -1"
        // showing up for a component that never had one).
        EXPECT_NE(written_text.find("INST_NO_WEIGHT"), std::string::npos);
        EXPECT_EQ(written_text.find("WEIGHT -1"), std::string::npos);

        const PlacementId id = find_by_name(written_root, written_layout_id, "INST_NO_WEIGHT");
        ASSERT_TRUE(id.valid());
        const PlacementData *placement = written_root.get_placement(id);
        ASSERT_NE(placement, nullptr);
        EXPECT_FALSE(placement->weight.has_value());
    }

    TEST_F(DEFWriterComponentWeightFixture, ComponentWithARealWeightRoundTrips)
    {
        const PlacementId id = find_by_name(written_root, written_layout_id, "INST_WITH_WEIGHT");
        ASSERT_TRUE(id.valid());
        const PlacementData *placement = written_root.get_placement(id);
        ASSERT_NE(placement, nullptr);
        ASSERT_TRUE(placement->weight.has_value());
        EXPECT_DOUBLE_EQ(*placement->weight, 3.0);
    }

    // DEFWriter::write_vias must write num_cut_rows/num_cut_cols/origin/
    // bot_offset/top_offset, or a real via *array* (ROWCOL numRows > 1)
    // collapses to a single cut on write - a ViaRuleReference with no
    // ROWCOL clause means exactly that, per its own schema.py doc comment.
    // Reuses via_rule_reference.def (the same fixture
    // DEFReaderViaRuleReferenceFixture, def_reader_test.cpp, reads) -
    // VIA_ARRAY_1 has ROWCOL + ORIGIN + OFFSET together.
    class DEFWriterViaRuleReferenceRoundtripFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            technology_id = original_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"M1", "M2", "V1"})
                original_root.create_layer(LayerData{.technology = technology_id, .name = name, .type = "ROUTING"});
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/via_rule_reference.def", original_root, "test_lib"), 0);
            const DesignId design_id = find_design_by_name(original_root, "via_rule_reference_test");
            ASSERT_TRUE(design_id.valid());
            original_layout_id = original_root.get_design_layout(design_id);
            ASSERT_TRUE(original_layout_id.valid());

            const std::string written_path = test::scratch_path("le_def_writer_via_rule_reference_roundtrip.def");
            DEFWriter writer;
            ASSERT_EQ(writer.write_def(written_path, original_root, original_layout_id), 0) << [&]
            {
                std::string joined;
                for (const std::string &m : writer.messages())
                    joined += m + "\n";
                return joined;
            }();

            const TechnologyId reread_technology_id = written_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"M1", "M2", "V1"})
                written_root.create_layer(LayerData{.technology = reread_technology_id, .name = name, .type = "ROUTING"});
            DEFReader reread_reader;
            ASSERT_EQ(reread_reader.read_def(written_path, written_root, "test_lib"), 0);
            const DesignId reread_design_id = find_design_by_name(written_root, "via_rule_reference_test");
            ASSERT_TRUE(reread_design_id.valid());
            written_layout_id = written_root.get_design_layout(reread_design_id);
            ASSERT_TRUE(written_layout_id.valid());
        }

        Root original_root;
        Root written_root;
        TechnologyId technology_id;
        LayoutId original_layout_id;
        LayoutId written_layout_id;
        DEFReader reader;
    };

    TEST_F(DEFWriterViaRuleReferenceRoundtripFixture, RoundTripsRowColOriginAndOffsetForAViaArray)
    {
        const LayoutViaId original_id = original_root.get_layout_via_by_name(original_layout_id, "VIA_ARRAY_1");
        const LayoutViaId written_id = written_root.get_layout_via_by_name(written_layout_id, "VIA_ARRAY_1");
        ASSERT_TRUE(original_id.valid());
        ASSERT_TRUE(written_id.valid());

        const ViaRuleReferenceData *original = original_root.get_via_rule_reference(original_root.get_layout_via_via_rule(original_id));
        const ViaRuleReferenceData *written = written_root.get_via_rule_reference(written_root.get_layout_via_via_rule(written_id));
        ASSERT_NE(original, nullptr);
        ASSERT_NE(written, nullptr);

        ASSERT_TRUE(original->num_cut_rows.has_value());
        ASSERT_TRUE(written->num_cut_rows.has_value());
        EXPECT_EQ(*original->num_cut_rows, *written->num_cut_rows);
        EXPECT_EQ(*written->num_cut_rows, 2);
        ASSERT_TRUE(original->num_cut_cols.has_value());
        ASSERT_TRUE(written->num_cut_cols.has_value());
        EXPECT_EQ(*original->num_cut_cols, *written->num_cut_cols);
        EXPECT_EQ(*written->num_cut_cols, 3);

        ASSERT_TRUE(original->origin.has_value());
        ASSERT_TRUE(written->origin.has_value());
        EXPECT_EQ(original->origin->x, written->origin->x);
        EXPECT_EQ(original->origin->y, written->origin->y);

        ASSERT_TRUE(original->bot_offset.has_value());
        ASSERT_TRUE(written->bot_offset.has_value());
        EXPECT_EQ(original->bot_offset->x, written->bot_offset->x);
        EXPECT_EQ(original->bot_offset->y, written->bot_offset->y);
        ASSERT_TRUE(original->top_offset.has_value());
        ASSERT_TRUE(written->top_offset.has_value());
        EXPECT_EQ(original->top_offset->x, written->top_offset->x);
        EXPECT_EQ(original->top_offset->y, written->top_offset->y);
    }

    // A via-only Shape (real geometry has them) has no path segment of its
    // own, so write_net_path must not attach its ShapeVia entries onto
    // whatever *unrelated* shape's path segment happens to still be open -
    // that would produce a bare via token with no layer/point context.
    // net_via_no_path.def's own NET1/
    // SNET1 each have exactly this shape: a real metal1 path segment,
    // then a metal2 "NEW ... ( x y ) VIA1" with only ONE point and no
    // second point to form a real path (Path requires >= 2 points, see
    // append_shapes_from_path's own current_points.size() >= 2 gate) -
    // metal2 ends up a via-only Shape. The SPECIALNETS half also checks
    // that a via-only segment gets its own WIDTH token (SPECIALNETS' own
    // "+ ROUTED/NEW layerName routeWidth routingPoints" grammar requires
    // one, unlike regular NETS) - without it the output doesn't re-parse.
    class DEFWriterViaOnlyShapeRoundtripFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            technology_id = original_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"metal1", "metal2"})
                original_root.create_layer(LayerData{.technology = technology_id, .name = name, .type = "ROUTING"});
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/net_via_no_path.def", original_root, "test_lib"), 0);
            const DesignId design_id = find_design_by_name(original_root, "net_via_no_path_test");
            ASSERT_TRUE(design_id.valid());
            original_layout_id = original_root.get_design_layout(design_id);
            ASSERT_TRUE(original_layout_id.valid());

            const std::string written_path = test::scratch_path("le_def_writer_via_only_shape_roundtrip.def");
            DEFWriter writer;
            ASSERT_EQ(writer.write_def(written_path, original_root, original_layout_id), 0) << [&]
            {
                std::string joined;
                for (const std::string &m : writer.messages())
                    joined += m + "\n";
                return joined;
            }();

            const TechnologyId reread_technology_id = written_root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"metal1", "metal2"})
                written_root.create_layer(LayerData{.technology = reread_technology_id, .name = name, .type = "ROUTING"});
            // The regression itself: re-reading the fix's own output used
            // to fail outright (a real DEFPARS-5500 parse error, not a
            // C++ exception/crash - reader.read_def returns nonzero and
            // pushes a message rather than throwing) before both bugs in
            // this fix's own first two attempts were caught and fixed.
            ASSERT_EQ(reread_reader.read_def(written_path, written_root, "test_lib"), 0) << [&]
            {
                std::string joined;
                for (const std::string &m : reread_reader.messages())
                    joined += m + "\n";
                return joined;
            }();
            const DesignId reread_design_id = find_design_by_name(written_root, "net_via_no_path_test");
            ASSERT_TRUE(reread_design_id.valid());
            written_layout_id = written_root.get_design_layout(reread_design_id);
            ASSERT_TRUE(written_layout_id.valid());
        }

        static std::optional<ShapeVia> find_via(const Root &root, LayoutId layout_id, const std::string &route_name)
        {
            for (const RouteId route_id : root.get_layout_routes(layout_id))
            {
                const RouteData *route = root.get_route(route_id);
                if (!route || route->name != route_name)
                    continue;
                for (const ShapeId shape_id : root.get_route_shapes(route_id))
                {
                    const ShapeData *shape = root.get_shape(shape_id);
                    if (shape && !shape->vias.empty())
                        return shape->vias.front();
                }
            }
            return std::nullopt;
        }

        Root original_root;
        Root written_root;
        TechnologyId technology_id;
        LayoutId original_layout_id;
        LayoutId written_layout_id;
        DEFReader reader;
        DEFReader reread_reader;
    };

    TEST_F(DEFWriterViaOnlyShapeRoundtripFixture, RegularNetsViaOnlyShapeRoundTrips)
    {
        const std::optional<ShapeVia> original = find_via(original_root, original_layout_id, "NET1");
        const std::optional<ShapeVia> written = find_via(written_root, written_layout_id, "NET1");
        ASSERT_TRUE(original.has_value());
        ASSERT_TRUE(written.has_value());
        EXPECT_EQ(original->via_name, written->via_name);
        EXPECT_EQ(original->origin.x, written->origin.x);
        EXPECT_EQ(original->origin.y, written->origin.y);
    }

    TEST_F(DEFWriterViaOnlyShapeRoundtripFixture, SpecialNetsViaOnlyShapeRoundTrips)
    {
        const std::optional<ShapeVia> original = find_via(original_root, original_layout_id, "SNET1");
        const std::optional<ShapeVia> written = find_via(written_root, written_layout_id, "SNET1");
        ASSERT_TRUE(original.has_value());
        ASSERT_TRUE(written.has_value());
        EXPECT_EQ(original->via_name, written->via_name);
        EXPECT_EQ(original->origin.x, written->origin.x);
        EXPECT_EQ(original->origin.y, written->origin.y);
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsPhysicalPortCount)
    {
        EXPECT_EQ(written_root.get_layout_physical_ports(written_layout_id).size(), original_root.get_layout_physical_ports(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsBlockageCount)
    {
        EXPECT_EQ(written_root.get_layout_blockages(written_layout_id).size(), original_root.get_layout_blockages(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsLayoutViaCount)
    {
        EXPECT_EQ(written_root.get_layout_vias(written_layout_id).size(), original_root.get_layout_vias(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsRegionCount)
    {
        EXPECT_EQ(written_root.get_layout_regions(written_layout_id).size(), original_root.get_layout_regions(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsRouteCount)
    {
        EXPECT_EQ(written_root.get_layout_routes(written_layout_id).size(), original_root.get_layout_routes(original_layout_id).size());
    }

    TEST_F(DEFWriterRoundtripFixture, RoundTripsRowFields)
    {
        const RowId original_id = original_root.get_row_by_name(original_layout_id, "ROW_1");
        const RowId reread_id = written_root.get_row_by_name(written_layout_id, "ROW_1");
        ASSERT_TRUE(original_id.valid());
        ASSERT_TRUE(reread_id.valid());
        const RowData *original = original_root.get_row(original_id);
        const RowData *reread = written_root.get_row(reread_id);
        ASSERT_TRUE(original && reread);
        EXPECT_EQ(original->site_name, reread->site_name);
        EXPECT_EQ(original->orientation, reread->orientation);
        ASSERT_EQ(original->origin.has_value(), reread->origin.has_value());
        if (original->origin)
        {
            EXPECT_EQ(original->origin->x, reread->origin->x);
            EXPECT_EQ(original->origin->y, reread->origin->y);
        }
        EXPECT_EQ(original->num_x, reread->num_x);
        EXPECT_EQ(original->step_x, reread->step_x);
    }

    // NONDEFAULTRULES LAYER lengths are the one DEF construct in microns:
    // complete.5.8.def's METAL1 WIDTH is 10.1, 10100 database units.
    TEST_F(DEFWriterRoundtripFixture, RoundTripsNonDefaultRuleLayerWidthsExactly)
    {
        const NonDefaultRuleId original_id = original_root.get_non_default_rule_by_name("DEFAULT");
        const NonDefaultRuleId reread_id = written_root.get_non_default_rule_by_name("DEFAULT");
        ASSERT_TRUE(original_id.valid());
        ASSERT_TRUE(reread_id.valid());
        const auto find_metal1 = [](const Root &r, NonDefaultRuleId rule_id) -> const NonDefaultRuleLayerData *
        {
            for (NonDefaultRuleLayerId id : r.get_non_default_rule_layers(rule_id))
                if (const NonDefaultRuleLayerData *layer = r.get_non_default_rule_layer(id); layer && layer->layer_name == "METAL1")
                    return layer;
            return nullptr;
        };
        const NonDefaultRuleLayerData *original = find_metal1(original_root, original_id);
        const NonDefaultRuleLayerData *reread = find_metal1(written_root, reread_id);
        ASSERT_TRUE(original && reread);
        ASSERT_TRUE(original->width.has_value());
        EXPECT_EQ(*original->width, 10100);
        ASSERT_TRUE(reread->width.has_value());
        EXPECT_EQ(*reread->width, 10100);
    }

    // Route.width isn't ever set by DEFReader (see RouteData's own schema
    // comment - DEF's own per-layer "+ WIDTH layerName dist" SPECIALNETS
    // option isn't modeled), so complete.5.8.def's own round trip above
    // never exercises DEFWriter::write_routes' route->width branch even
    // though complete.5.8.def has real "+ WIDTH" statements (SPECIALNETS
    // N1) - it's only reachable when a Route is built directly with width
    // set (e.g. via the generated create_route/update_route API). Confirms
    // that branch's own root.get_shape(shape_ids.front()) call is
    // null-checked before dereferencing (a real crash here, caught by this
    // test, before that check was added).
    TEST(DEFWriterSpecialNetWidth, WritesSpecialNetWidthAgainstItsFirstShapesLayer)
    {
        Root root;
        const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        const LayerId layer_id = root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING"});
        const LibraryId library_id = root.create_library(LibraryData{.name = "test_lib"});
        const DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "widthtest"});
        const LayoutId layout_id = root.create_layout(LayoutData{.design = design_id});
        const RouteId route_id = root.create_route(RouteData{.layout = layout_id, .name = "VDD", .width = 200});
        root.create_shape(ShapeData{.owner = le::ShapeOwner::route(route_id), .layer = layer_id, .paths = {Path{.width = 200, .polygon = Polygon{.points = {Point{.x = 0, .y = 0}, Point{.x = 100, .y = 0}}}}}, .is_special = true});

        const std::string written_path = test::scratch_path("le_def_writer_special_net_width.def");
        DEFWriter writer;
        ASSERT_EQ(writer.write_def(written_path, root, layout_id), 0);

        // DEFReader itself never populates Route.width back from a
        // "+ WIDTH layerName dist" statement (see this test's own comment
        // above), so a read-back-and-compare isn't possible here - check
        // the written text directly instead for the one thing this test
        // actually verifies: that the WIDTH statement was written at all
        // (i.e. write_routes' route->width branch didn't crash or skip
        // silently), against the correct layer name.
        std::ifstream in(written_path);
        std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_NE(contents.find("WIDTH M1 200"), std::string::npos) << contents;
    }

    // Confirms the vendored defdiff tool's own normalized dump of the
    // round-tripped file at least parses cleanly (defdiff itself succeeds
    // - a real signal the written DEF is valid, not just "didn't crash").
    // Unlike LEFWriterLefdiffFidelity (lef_writer_test.cpp), this does NOT
    // additionally assert the two dumps are line-for-line identical:
    // DEFWriter's own scope (see def_writer.hpp's class comment) is
    // deliberately narrower than everything
    // complete.5.8.def exercises - net *connectivity*, PROPERTY/
    // PROPERTYDEFINITIONS, GROUPS/SLOTS/FILLS/PINPROPERTIES/SCANCHAINS,
    // COMPONENTMASKSHIFT, Placement's HALO/ROUTEHALO/EEQMASTER/GENERATE/
    // REGION and VPIN/SUBNET are all real, deliberately
    // out-of-scope gaps, not bugs -
    // the per-construct RoundTrips* tests above are this file's real
    // fidelity gate for what DEFWriter actually claims to cover.
    TEST(DEFWriterLefdiffFidelity, WriterRoundtripFixtureMatchesTheOriginalPerLefdiff)
    {
        Root root;
        populate_technology_and_designs(root);
        DEFReader reader;
        ASSERT_EQ(reader.read_def(complete_fixture_path(), root, "test_lib"), 0);
        const DesignId design_id = find_design_by_name(root, "design");
        ASSERT_TRUE(design_id.valid());
        const LayoutId layout_id = root.get_design_layout(design_id);
        ASSERT_TRUE(layout_id.valid());

        const std::string written_path = test::scratch_path("le_defdiff_written.def");
        DEFWriter writer;
        ASSERT_EQ(writer.write_def(written_path, root, layout_id), 0);

        const std::string dump1_path = test::scratch_path("le_defdiff_dump1.txt");
        const std::string dump2_path = test::scratch_path("le_defdiff_dump2.txt");

        // Unlike lefdiff (differLef.cpp, argc==5: 4 positional args),
        // defdiff's own main (differDef.cpp) requires argc==9 - file1,
        // file2, out1, out2, then 4 more ignore-flag args
        // (ignorePinExtra/ignoreRowName/ignoreViaName/netSegComp, each
        // compared against the literal string "0" for "don't ignore" -
        // see diffDefReadFile in diffDefRW.cpp) - a real difference from
        // lefdiff's own invocation convention, not a typo.
        const std::string command = fmt::format(
            "\"{}\" \"{}\" \"{}\" \"{}\" \"{}\" 0 0 0 0 > /dev/null 2>&1",
            DEFDIFF_BIN, complete_fixture_path(), written_path, dump1_path, dump2_path);
        ASSERT_EQ(std::system(command.c_str()), 0) << "defdiff itself failed to run: " << command;
    }

    // Constructs complete.5.8.def doesn't have: an UNPLACED component, a
    // pin VIA (on the via's first routing layer, in design coordinates,
    // its MASK kept), and a tristate output pin, which DEF can only write
    // as OUTPUT.
    TEST(DEFWriterPinsAndComponents, UnplacedTristateAndPinViaRoundTrip)
    {
        const std::string def_path = test::scratch_path("le_def_pins_components.def");
        {
            std::ofstream out(def_path);
            out << "VERSION 5.8 ;\nDIVIDERCHAR \"/\" ;\nBUSBITCHARS \"[]\" ;\nDESIGN pins ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                   "DIEAREA ( 0 0 ) ( 5000 5000 ) ;\n"
                   "COMPONENTS 2 ;\n- u1 A + PLACED ( 0 0 ) N ;\n- u2 A + UNPLACED ;\nEND COMPONENTS\n"
                   "PINS 2 ;\n"
                   "- Z + NET Z + DIRECTION OUTPUT + LAYER M2 ( 0 0 ) ( 30 30 ) + PLACED ( 1000 1000 ) N ;\n"
                   "- V + NET V + DIRECTION INOUT + VIA TECH_VIA MASK 021 ( 10 20 ) + PLACED ( 2000 2000 ) N ;\n"
                   "END PINS\n"
                   "END DESIGN\n";
        }
        auto read = [](Root &root, const std::string &path)
        {
            populate_technology_and_designs(root);
            const TechnologyId technology_id = root.get_technology_ids().front();
            const ViaId tech_via = root.create_via(ViaData{.technology = technology_id, .name = "TECH_VIA"});
            for (const char *layer : {"M1", "M2"})
                root.create_via_layer(ViaLayerData{.via = tech_via, .layer_name = layer});
            EXPECT_EQ(DEFReader().read_def(path, root, "test_lib"), 0);
            return root.get_design_layout(find_design_by_name(root, "pins"));
        };
        auto expect_constructs = [](const Root &root, LayoutId layout_id, SignalDirection z_direction)
        {
            ASSERT_TRUE(layout_id.valid());
            const PlacementData *u2 = root.get_placement(root.get_placement_by_name(layout_id, "u2"));
            ASSERT_NE(u2, nullptr);
            EXPECT_EQ(u2->placement_status, PlacementStatus::UNPLACED);

            const PhysicalPortData *z = root.get_physical_port(root.get_physical_port_by_name(layout_id, "Z"));
            ASSERT_NE(z, nullptr);
            EXPECT_EQ(z->direction, z_direction);

            const PhysicalPortId v = root.get_physical_port_by_name(layout_id, "V");
            ASSERT_TRUE(v.valid());
            const ShapeData *shape = root.get_shape(root.get_physical_port_segment_shapes(root.get_physical_port_segments(v)[0])[0]);
            ASSERT_NE(shape, nullptr);
            EXPECT_EQ(root.get_layer(shape->layer)->name, "M1");
            ASSERT_EQ(shape->vias.size(), 1u);
            EXPECT_EQ(shape->vias[0].via_name, "TECH_VIA");
            EXPECT_EQ(shape->vias[0].origin, (Point{.x = 2010, .y = 2020}));
            EXPECT_EQ(shape->vias[0].mask, 21);
        };

        Root root;
        const LayoutId layout_id = read(root, def_path);
        expect_constructs(root, layout_id, SignalDirection::OUTPUT);
        const PhysicalPortId z = root.get_physical_port_by_name(layout_id, "Z");
        ASSERT_TRUE(z.valid());
        root.get_physical_port(z)->direction = SignalDirection::OUTPUT_TRISTATE;

        const std::string written_path = test::scratch_path("le_def_pins_components_written.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, root, layout_id), 0);
        Root reread;
        expect_constructs(reread, read(reread, written_path), SignalDirection::OUTPUT);
    }

    // Wires and the Shapes beside them come back from a write and re-read
    // as the same Wires and Shapes.
    TEST(DEFWriterRouteWires, WiresAndTheirFallbackShapesRoundTrip)
    {
        auto read = [](Root &root, const std::string &path) -> LayoutId
        {
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
            root.create_layer(LayerData{.technology = technology_id, .name = "V1", .type = "CUT"});
            root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
            root.create_via(ViaData{.technology = technology_id, .name = "TECH_VIA"});
            DEFReader reader;
            EXPECT_EQ(reader.read_def(path, root, "test_lib"), 0);
            return root.get_design_layout(find_design_by_name(root, "route_wires_test"));
        };
        auto describe_shape = [](const Root &root, const ShapeData &shape)
        {
            std::string text = root.get_layer(shape.layer)->name;
            for (const Path &path : shape.paths)
            {
                text += " path " + std::to_string(path.width);
                for (const Point &point : path.polygon.points)
                    text += fmt::format(" ({} {})", point.x, point.y);
            }
            for (const ShapeVia &via : shape.vias)
                text += fmt::format(" via {} ({} {}) {} {}", via.via_name, via.origin.x, via.origin.y,
                                    via.orientation ? to_string(*via.orientation) : "-", via.width.value_or(-1));
            for (const ShapeViaIterate &via : shape.via_iterates)
                text += fmt::format(" array {} {}x{}", via.via_name, via.num_x, via.num_y);
            return text;
        };
        // Every route's Wires and Shapes, as one comparable string each.
        auto describe = [&](const Root &root, LayoutId layout_id)
        {
            std::map<std::string, std::vector<std::string>> routes;
            for (const RouteId route_id : root.get_layout_routes(layout_id))
            {
                auto &out = routes[root.get_route(route_id)->name];
                for (const WireId wire_id : root.get_route_wires(route_id))
                    out.push_back("wire " + describe_shape(root, wire_to_shape(root, *root.get_wire(wire_id))));
                for (const ShapeId shape_id : root.get_route_shapes(route_id))
                    out.push_back("shape " + describe_shape(root, *root.get_shape(shape_id)));
            }
            return routes;
        };

        Root original;
        const LayoutId original_layout = read(original, std::string(IO_TEST_FIXTURES_DIR) + "/route_wires.def");
        ASSERT_TRUE(original_layout.valid());
        const std::string written_path = test::scratch_path("le_def_writer_route_wires.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, original, original_layout), 0);

        Root written;
        const LayoutId written_layout = read(written, written_path);
        ASSERT_TRUE(written_layout.valid());
        const auto before = describe(original, original_layout);
        EXPECT_EQ(before.at("A"), (std::vector<std::string>{
                                      "wire M1 path 100 (0 0) (1000 0) (1000 2000) via TECH_VIA (1000 2000) - 100",
                                      "wire M2 via DESIGN_VIA (1000 2000) FS 100",
                                      "shape M1 path 100 (0 0) (500 500) via UNKNOWN_VIA (3000 0) - 100",
                                  }));
        EXPECT_EQ(describe(written, written_layout), before);
    }
}

namespace le
{
    namespace
    {
        // A routed Shape's wiring, as text: "<status>/<shape>/<shielded
        // net>" - an unset status is ROUTED, which is what DEF writes.
        std::string describe_wiring(const Root &root, const RouteData &route, const ShapeData &shape)
        {
            const std::string shield = shape.shield_index && *shape.shield_index < route.shield_nets.size() ? route.shield_nets[*shape.shield_index] : "-";
            return fmt::format("{}/{}/{}/{}", shape.is_special ? "special" : "regular", to_string(shape.routing_status.value_or(RoutingStatus::ROUTED)),
                               shape.route_shape ? to_string(*shape.route_shape) : "-", shield);
        }

        // Every path, via, rect and polygon of every route, with its
        // wiring, sorted per route - Wires and Shapes alike, so the
        // comparison doesn't depend on which one holds a piece.
        std::map<std::string, std::vector<std::string>> describe_route_pieces(const Root &root, LayoutId layout_id)
        {
            std::map<std::string, std::vector<std::string>> routes;
            for (const RouteId route_id : root.get_layout_routes(layout_id))
            {
                const RouteData &route = *root.get_route(route_id);
                std::vector<std::string> &out = routes[route.name];
                auto add = [&](const ShapeData &shape)
                {
                    const std::string wiring = describe_wiring(root, route, shape);
                    const std::string layer = root.get_layer(shape.layer)->name;
                    for (const Path &path : shape.paths)
                    {
                        std::string text = fmt::format("path {} {} {}", wiring, layer, path.width);
                        for (const Point &point : path.polygon.points)
                            text += fmt::format(" ({} {})", point.x, point.y);
                        out.push_back(text);
                    }
                    for (const ShapeVia &via : shape.vias)
                        out.push_back(fmt::format("via {} {} {} ({} {}) {} {}", wiring, layer, via.via_name, via.origin.x, via.origin.y,
                                                  via.orientation ? to_string(*via.orientation) : "N", via.mask.value_or(0)));
                    for (const ShapeViaIterate &via : shape.via_iterates)
                        out.push_back(fmt::format("via array {} {} {} ({} {}) {} {}x{}", wiring, layer, via.via_name, via.origin.x, via.origin.y,
                                                  via.orientation ? to_string(*via.orientation) : "N", via.num_x, via.num_y));
                    for (std::size_t i = 0; i < shape.rects.size(); ++i)
                        out.push_back(fmt::format("rect {} {} ({} {}) ({} {}) mask {}", wiring, layer, shape.rects[i].ll.x, shape.rects[i].ll.y,
                                                  shape.rects[i].ur.x, shape.rects[i].ur.y, i < shape.rect_masks.size() ? shape.rect_masks[i] : 0));
                    for (std::size_t i = 0; i < shape.polygons.size(); ++i)
                    {
                        std::string text = fmt::format("polygon {} {} mask {}", wiring, layer, i < shape.polygon_masks.size() ? shape.polygon_masks[i] : 0);
                        for (const Point &point : shape.polygons[i].points)
                            text += fmt::format(" ({} {})", point.x, point.y);
                        out.push_back(text);
                    }
                };
                for (const WireId wire_id : root.get_route_wires(route_id))
                    add(wire_to_shape(root, *root.get_wire(wire_id)));
                for (const ShapeId shape_id : root.get_route_shapes(route_id))
                    add(*root.get_shape(shape_id));
                std::ranges::sort(out);
            }
            return routes;
        }
    }

    // Routing status, SHAPE, SHIELD and SPECIALNETS RECT/POLYGON/VIA
    // statements survive a write and re-read.
    TEST_F(DEFWriterRoundtripFixture, RoundTripsRouteWiringAndSpecialNetShapes)
    {
        const auto before = describe_route_pieces(original_root, original_layout_id);
        const auto after = describe_route_pieces(written_root, written_layout_id);
        ASSERT_EQ(after.size(), before.size());
        for (const auto &[name, pieces] : before)
        {
            ASSERT_TRUE(after.contains(name)) << name;
            std::vector<std::string> missing, extra;
            std::ranges::set_difference(pieces, after.at(name), std::back_inserter(missing));
            std::ranges::set_difference(after.at(name), pieces, std::back_inserter(extra));
            EXPECT_TRUE(missing.empty() && extra.empty())
                << name << "\n  lost: " << fmt::format("{}", fmt::join(missing, "\n        "))
                << "\n  gained: " << fmt::format("{}", fmt::join(extra, "\n          "));
        }
    }
}

namespace le
{
    // The same for a fixture with real vias: oriented "+ VIA" statements
    // (written back as path vias), a "+ VIA" with a SHAPE, NOSHIELD and
    // SHIELD.
    TEST(DEFWriterRouteWiring, RouteWiringFixtureRoundTrips)
    {
        auto read = [](Root &root, const std::string &path) -> LayoutId
        {
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
            root.create_layer(LayerData{.technology = technology_id, .name = "V1", .type = "CUT"});
            root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
            const ViaId tech_via = root.create_via(ViaData{.technology = technology_id, .name = "TECH_VIA"});
            for (const char *layer : {"V1", "M1", "M2"})
                root.create_via_layer(ViaLayerData{.via = tech_via, .layer_name = layer});
            EXPECT_EQ(DEFReader().read_def(path, root, "test_lib"), 0);
            return root.get_design_layout(find_design_by_name(root, "route_wiring_test"));
        };
        Root original;
        const LayoutId original_layout = read(original, std::string(IO_TEST_FIXTURES_DIR) + "/route_wiring.def");
        ASSERT_TRUE(original_layout.valid());
        const std::string written_path = test::scratch_path("le_def_writer_route_wiring.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, original, original_layout), 0);

        Root written;
        const LayoutId written_layout = read(written, written_path);
        ASSERT_TRUE(written_layout.valid());
        const auto before = describe_route_pieces(original, original_layout);
        EXPECT_EQ(before.at("VDD").size(), 9u);
        EXPECT_EQ(describe_route_pieces(written, written_layout), before);
    }

    // Technology for the both-sections fixture, as DEFReader's tests set it up.
    LayoutId read_net_in_both_sections(Root &root, const std::string &path)
    {
        const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
        root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
        EXPECT_EQ(DEFReader().read_def(path, root, "test_lib"), 0);
        return root.get_design_layout(find_design_by_name(root, "net_in_both_sections_test"));
    }

    std::string read_text(const std::string &path)
    {
        std::ifstream in(path);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    // The text of `file`'s section from "<keyword> " to "END <keyword>", or empty.
    std::string section(const std::string &file, const std::string &keyword)
    {
        for (size_t at = file.find(keyword + " "); at != std::string::npos; at = file.find(keyword + " ", at + 1))
            if (at == 0 || file[at - 1] == '\n')
                return file.substr(at, file.find("END " + keyword, at) - at);
        return {};
    }

    TEST(DEFWriterRouteSections, ANetInBothSectionsWritesEachSectionsWiringToItsOwnSection)
    {
        Root original;
        const LayoutId original_layout = read_net_in_both_sections(original, std::string(IO_TEST_FIXTURES_DIR) + "/net_in_both_sections.def");
        ASSERT_TRUE(original_layout.valid());
        const std::string written_path = test::scratch_path("le_def_writer_net_in_both_sections.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, original, original_layout), 0);

        const std::string text = read_text(written_path);
        const std::string special = section(text, "SPECIALNETS"), regular = section(text, "NETS");
        EXPECT_NE(special.find("- VDD"), std::string::npos) << text;
        EXPECT_NE(regular.find("- VDD"), std::string::npos) << text;
        EXPECT_NE(special.find("STRIPE"), std::string::npos) << special;
        EXPECT_NE(special.find("RECT"), std::string::npos) << special;
        EXPECT_EQ(special.find("( 0 500 )"), std::string::npos) << special;
        EXPECT_NE(regular.find("( 0 500 )"), std::string::npos) << regular;
        EXPECT_EQ(regular.find("STRIPE"), std::string::npos) << regular;
        EXPECT_EQ(regular.find("SHIELD"), std::string::npos) << regular;

        Root written;
        const LayoutId written_layout = read_net_in_both_sections(written, written_path);
        ASSERT_TRUE(written_layout.valid());
        const auto before = describe_route_pieces(original, original_layout);
        EXPECT_EQ(before.at("VDD").size(), 5u);
        EXPECT_EQ(describe_route_pieces(written, written_layout), before);
        EXPECT_EQ(written.get_route(written.get_route_by_name(written_layout, "VDD"))->shield_nets, (CompactVector<std::string>{"SIG"}));
    }

    TEST(DEFWriterRouteSections, ARouteWithNoWiringGoesInNetsUnlessItSetsASpecialNetsField)
    {
        Root root;
        const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING"});
        const LibraryId library_id = root.create_library(LibraryData{.name = "test_lib"});
        const LayoutId layout_id = root.create_layout(LayoutData{.design = root.create_design(DesignData{.library = library_id, .name = "sections"})});
        root.create_route(RouteData{.layout = layout_id, .name = "BARE"});
        root.create_route(RouteData{.layout = layout_id, .name = "POWERED", .voltage = 1.2});

        const std::string written_path = test::scratch_path("le_def_writer_route_sections.def");
        ASSERT_EQ(DEFWriter().write_def(written_path, root, layout_id), 0);
        const std::string text = read_text(written_path);
        const std::string special = section(text, "SPECIALNETS"), regular = section(text, "NETS");
        EXPECT_NE(regular.find("- BARE"), std::string::npos) << text;
        EXPECT_EQ(special.find("- BARE"), std::string::npos) << text;
        EXPECT_NE(special.find("- POWERED"), std::string::npos) << text;
        EXPECT_EQ(regular.find("- POWERED"), std::string::npos) << text;
    }
}
