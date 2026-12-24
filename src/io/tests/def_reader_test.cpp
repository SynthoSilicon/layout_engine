#include <algorithm>
#include <gtest/gtest.h>
#include "../../database/library_helpers.hpp"
#include "../def_reader.hpp"
#include "../def_writer.hpp"
#include "../../database/wire_helpers.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <filesystem>
#include <fstream>

namespace le
{
    namespace
    {
        std::string complete_fixture_path()
        {
            return std::string(DEF_TEST_DIR) + "/complete.5.8.def";
        }

        // A route's geometry as general Shapes: each Wire converted, then
        // its other Shapes.
        std::vector<ShapeData> routed_shapes(const Root &root, RouteId route_id)
        {
            std::vector<ShapeData> shapes;
            for (const WireId wire_id : root.get_route_wires(route_id))
                if (const WireData *wire = root.get_wire(wire_id))
                    shapes.push_back(wire_to_shape(root, *wire));
            for (const ShapeId shape_id : root.get_route_shapes(route_id))
                if (const ShapeData *shape = root.get_shape(shape_id))
                    shapes.push_back(*shape);
            return shapes;
        }
    }

    class DEFReaderCompleteFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            // complete.5.8.def references real layer/macro names
            // (TRACKS/VIAS/PINS/BLOCKAGES/NETS/SPECIALNETS LAYER M1/M2/M3/
            // METAL1/V1; COMPONENTS macro A/B/CHK3A) but - being the
            // vendored parser's own grammar-coverage fixture, not a real
            // design - has no companion LEF of its own. Shape.layer/
            // Placement.reference_design both require an already-resolved
            // reference now (readers error and skip rather than create an
            // unresolved one - see their own schema.py comments), matching
            // the real-world requirement that a tech/cell LEF is always
            // read before the DEF that references it - so this fixture
            // pre-populates exactly what complete.5.8.def needs, the same
            // role a real LEF read would otherwise play.
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            for (const char *name : {"M1", "M2", "M3", "METAL1", "V1"})
                root.create_layer(LayerData{.technology = technology_id, .name = name, .type = "ROUTING"});
            const LibraryId library_id = root.create_library(LibraryData{.name = "test_lib"});
            for (const char *name : {"A", "B", "CHK3A"})
                root.create_design(DesignData{.library = library_id, .name = name});
            for (const char *name : {"RULE1"})
                root.create_non_default_rule(NonDefaultRuleData{.technology = technology_id, .name = name});

            result = reader.read_def(complete_fixture_path(), root, "test_lib");
        }

        Root root;
        DEFReader reader;
        int result = -1;
    };

    TEST_F(DEFReaderCompleteFixture, ParsesSuccessfully)
    {
        EXPECT_EQ(result, 0);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesTheDesignAndItsLayout)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        ASSERT_TRUE(design_id.valid());
        const LayoutId layout_id = root.get_design_layout(design_id);
        EXPECT_TRUE(layout_id.valid());
    }

    TEST_F(DEFReaderCompleteFixture, ReadsANetsRuleAndShieldNets)
    {
        const LayoutId layout_id = root.get_design_layout(find_design_by_name(root, "design"));
        const RouteData *n1 = root.get_route(root.get_route_by_name(layout_id, "N1"));
        ASSERT_NE(n1, nullptr);
        EXPECT_EQ(n1->non_default_rule, root.get_non_default_rule_by_name("RULE1"));
        EXPECT_EQ(std::vector<std::string>(n1->shielded_by.begin(), n1->shielded_by.end()), (std::vector<std::string>{"SN1", "VDD"}));
        const RouteData *scan = root.get_route(root.get_route_by_name(layout_id, "SCAN"));
        ASSERT_NE(scan, nullptr);
        EXPECT_FALSE(scan->non_default_rule.valid());
        EXPECT_TRUE(scan->shielded_by.empty());
    }

    TEST_F(DEFReaderCompleteFixture, DieAreaBecomesABoundaryShapeWithEveryPoint)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const ShapeData *diearea = root.get_shape(root.get_layout_diearea(layout_id));
        ASSERT_NE(diearea, nullptr);
        ASSERT_TRUE(diearea->purpose.has_value());
        EXPECT_EQ(*diearea->purpose, ShapePurpose::BOUNDARY);
        ASSERT_EQ(diearea->polygons.size(), 1u);
        // DIEAREA ( -190000 -120000 ) ( -190000 350000 ) ( 190000 350000 )
        //         ( 190000 190000 ) ( 190360 190000 ) ( 190360 -120000 ) ;
        const Polygon &polygon = diearea->polygons.front();
        ASSERT_EQ(polygon.points.size(), 6u);
        EXPECT_EQ(polygon.points[0].x, -190000);
        EXPECT_EQ(polygon.points[0].y, -120000);
        EXPECT_EQ(polygon.points[5].x, 190360);
        EXPECT_EQ(polygon.points[5].y, -120000);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryRowWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<RowId> row_ids = root.get_layout_rows(layout_id);
        ASSERT_EQ(row_ids.size(), 24u);

        const RowData *row1 = nullptr;
        const RowData *row2 = nullptr;
        for (const RowId id : row_ids)
        {
            const RowData *row = root.get_row(id);
            ASSERT_NE(row, nullptr);
            if (row->name == "ROW_1")
                row1 = row;
            else if (row->name == "ROW_2")
                row2 = row;
        }

        ASSERT_NE(row1, nullptr);
        EXPECT_EQ(row1->site_name, "CORE");
        ASSERT_TRUE(row1->origin.has_value());
        EXPECT_EQ(row1->origin->x, 1000);
        EXPECT_EQ(row1->origin->y, 1000);
        EXPECT_EQ(row1->orientation, Orientation::N);
        ASSERT_TRUE(row1->num_x.has_value());
        ASSERT_TRUE(row1->num_y.has_value());
        EXPECT_EQ(*row1->num_x, 100);
        EXPECT_EQ(*row1->num_y, 1);
        ASSERT_TRUE(row1->step_x.has_value());
        ASSERT_TRUE(row1->step_y.has_value());
        EXPECT_EQ(*row1->step_x, 700);
        EXPECT_EQ(*row1->step_y, 0);

        ASSERT_NE(row2, nullptr);
        EXPECT_EQ(row2->orientation, Orientation::S);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryTrackWithLayersAndMasks)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<TrackId> track_ids = root.get_layout_tracks(layout_id);
        // TRACKS Y 52 DO 857 STEP 104 MASK 1 ;
        // TRACKS Y 52 DO 857 STEP 104 MASK 1 SAMEMASK LAYER M1 M2 ;
        // TRACKS X 52 DO 1720 STEP 104 MASK 2 LAYER M2 ;
        // TRACKS X 52 DO 1720 STEP 104 ;
        ASSERT_EQ(track_ids.size(), 4u);

        const TrackData *first = root.get_track(track_ids[0]);
        ASSERT_NE(first, nullptr);
        EXPECT_FALSE(first->is_x);
        EXPECT_EQ(first->start, 52);
        EXPECT_EQ(first->count, 857);
        EXPECT_EQ(first->step, 104);
        ASSERT_TRUE(first->mask.has_value());
        EXPECT_EQ(*first->mask, 1);
        EXPECT_FALSE(first->same_mask);

        const TrackData *second = root.get_track(track_ids[1]);
        ASSERT_NE(second, nullptr);
        EXPECT_TRUE(second->same_mask);
        ASSERT_EQ(second->layer_names.size(), 2u);
        EXPECT_EQ(second->layer_names[0], "M1");
        EXPECT_EQ(second->layer_names[1], "M2");

        const TrackData *last = root.get_track(track_ids[3]);
        ASSERT_NE(last, nullptr);
        EXPECT_TRUE(last->is_x);
        EXPECT_FALSE(last->mask.has_value());
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryGcellGrid)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<GCellGridId> grid_ids = root.get_layout_gcell_grids(layout_id);
        // GCELLGRID X 0 DO 100 STEP 600 ;
        // GCELLGRID Y 10 DO 120 STEP 400 ;
        ASSERT_EQ(grid_ids.size(), 2u);

        const GCellGridData *x_grid = root.get_g_cell_grid(grid_ids[0]);
        ASSERT_NE(x_grid, nullptr);
        EXPECT_TRUE(x_grid->is_x);
        EXPECT_EQ(x_grid->start, 0);
        EXPECT_EQ(x_grid->count, 100);
        EXPECT_EQ(x_grid->step, 600);

        const GCellGridData *y_grid = root.get_g_cell_grid(grid_ids[1]);
        ASSERT_NE(y_grid, nullptr);
        EXPECT_FALSE(y_grid->is_x);
        EXPECT_EQ(y_grid->start, 10);
        EXPECT_EQ(y_grid->count, 120);
        EXPECT_EQ(y_grid->step, 400);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryPlacementWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<PlacementId> placement_ids = root.get_layout_placements(layout_id);
        // COMPONENTS declares a stale count of 13, but the fixture actually
        // has 43 real "- ..." entries (mostly bracket/escaping edge cases
        // for name parsing) - the vendored parser doesn't enforce the
        // declared count.
        ASSERT_EQ(placement_ids.size(), 43u);

        auto find_by_name = [&](const std::string &name) -> const PlacementData *
        {
            for (const PlacementId id : placement_ids)
            {
                const PlacementData *placement = root.get_placement(id);
                if (placement && placement->name == name)
                    return placement;
            }
            return nullptr;
        };

        const PlacementData *i1 = find_by_name("I1");
        ASSERT_NE(i1, nullptr);
        ASSERT_TRUE(i1->reference_design.valid());
        EXPECT_EQ(root.get_design(i1->reference_design)->name, "B");
        EXPECT_EQ(i1->placement_status, PlacementStatus::PLACED);
        ASSERT_TRUE(i1->location.has_value());
        EXPECT_EQ(i1->location->x, 100);
        EXPECT_EQ(i1->location->y, 100);
        ASSERT_TRUE(i1->orientation.has_value());
        EXPECT_EQ(*i1->orientation, Orientation::N);
        ASSERT_TRUE(i1->weight.has_value());
        EXPECT_EQ(*i1->weight, 100.0);
        ASSERT_TRUE(i1->source.has_value());
        EXPECT_EQ(*i1->source, "NETLIST");

        const PlacementData *i2 = find_by_name("I2");
        ASSERT_NE(i2, nullptr);
        ASSERT_TRUE(i2->reference_design.valid());
        EXPECT_EQ(root.get_design(i2->reference_design)->name, "A");
        ASSERT_TRUE(i2->orientation.has_value());
        EXPECT_EQ(*i2->orientation, Orientation::S);
        ASSERT_TRUE(i2->source.has_value());
        EXPECT_EQ(*i2->source, "DIST");

        const PlacementData *i9 = find_by_name("I9");
        ASSERT_NE(i9, nullptr);
        EXPECT_EQ(i9->placement_status, PlacementStatus::FIXED);

        const PlacementData *i10 = find_by_name("I10");
        ASSERT_NE(i10, nullptr);
        EXPECT_EQ(i10->placement_status, PlacementStatus::COVER);

        const PlacementData *i11 = find_by_name("I11");
        ASSERT_NE(i11, nullptr);
        EXPECT_EQ(i11->placement_status, PlacementStatus::UNPLACED);
        EXPECT_FALSE(i11->location.has_value());
        EXPECT_FALSE(i11->orientation.has_value());

        // Bracket/escaping edge cases in instance names parse without
        // crashing or truncating - a handful of representative ones.
        EXPECT_NE(find_by_name("I12[0]"), nullptr);
        EXPECT_NE(find_by_name("I13[0][10]"), nullptr);
        EXPECT_NE(find_by_name("I14\\[1\\]"), nullptr);
        EXPECT_NE(find_by_name("vectormodule[1]/scalarname"), nullptr);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryPhysicalPortWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<PhysicalPortId> port_ids = root.get_layout_physical_ports(layout_id);
        // PINS declares a stale count of 11 (same kind of mismatch as
        // COMPONENTS' own stale "13") - the fixture actually has 19 real
        // "- ..." entries.
        ASSERT_EQ(port_ids.size(), 19u);

        auto find_id_by_name = [&](const std::string &name) -> PhysicalPortId
        {
            for (const PhysicalPortId id : port_ids)
            {
                const PhysicalPortData *port = root.get_physical_port(id);
                if (port && port->name == name)
                    return id;
            }
            return PhysicalPortId{};
        };

        // P0: 5.7+ multi-port pin - 3 PORTs, each independently placed
        // (FIXED/COVER/PLACED at 3 different locations) with its own
        // single-layer rect. Note: each PORT also has a "+ VIA ..." entry
        // that isn't modeled (via placements standalone within
        // a PORT, not nested under a "+ LAYER" the way Shape.vias
        // represents a VIA within a LEF PIN/OBS geometry stream).
        const PhysicalPortId p0_id = find_id_by_name("P0");
        ASSERT_TRUE(p0_id.valid());
        const PhysicalPortData *p0 = root.get_physical_port(p0_id);
        ASSERT_NE(p0, nullptr);
        ASSERT_TRUE(p0->net_name.has_value());
        EXPECT_EQ(*p0->net_name, "N0");
        ASSERT_TRUE(p0->direction.has_value());
        EXPECT_EQ(*p0->direction, SignalDirection::INPUT);
        ASSERT_TRUE(p0->use.has_value());
        EXPECT_EQ(*p0->use, SignalUse::SIGNAL);
        // No top-level placement statement - it's all per-PORT.
        EXPECT_FALSE(p0->location.has_value());

        const std::vector<PhysicalPortSegmentId> p0_segments = root.get_physical_port_segments(p0_id);
        ASSERT_EQ(p0_segments.size(), 3u);

        const PhysicalPortSegmentData *segment0 = root.get_physical_port_segment(p0_segments[0]);
        ASSERT_NE(segment0, nullptr);
        ASSERT_TRUE(segment0->placement_status.has_value());
        EXPECT_EQ(*segment0->placement_status, PlacementStatus::FIXED);
        ASSERT_TRUE(segment0->location.has_value());
        EXPECT_EQ(segment0->location->x, 45);
        EXPECT_EQ(segment0->location->y, -2160);
        ASSERT_TRUE(segment0->orientation.has_value());
        EXPECT_EQ(*segment0->orientation, Orientation::N);
        const std::vector<ShapeId> segment0_shape_ids = root.get_physical_port_segment_shapes(p0_segments[0]);
        ASSERT_EQ(segment0_shape_ids.size(), 2u);
        const ShapeData *segment0_shape = root.get_shape(segment0_shape_ids[0]);
        ASSERT_NE(segment0_shape, nullptr);
        EXPECT_EQ(root.get_layer(segment0_shape->layer)->name, "M2");
        ASSERT_EQ(segment0_shape->rects.size(), 1u);
        // DEF's ( 0 0 ) ( 30 135 ), relative to the PORT's FIXED ( 45 -2160 ) N,
        // stored in design coordinates.
        EXPECT_EQ(segment0_shape->rects[0].ll.x, 45);
        EXPECT_EQ(segment0_shape->rects[0].ll.y, -2160);
        EXPECT_EQ(segment0_shape->rects[0].ur.x, 75);
        EXPECT_EQ(segment0_shape->rects[0].ur.y, -2025);
        // + VIA VIAGEN12_0 ( 0 100 ): on the via's first routing layer, also
        // in design coordinates.
        const ShapeData *segment0_via_shape = root.get_shape(segment0_shape_ids[1]);
        ASSERT_NE(segment0_via_shape, nullptr);
        EXPECT_EQ(root.get_layer(segment0_via_shape->layer)->name, "METAL1");
        ASSERT_EQ(segment0_via_shape->vias.size(), 1u);
        EXPECT_EQ(segment0_via_shape->vias[0].via_name, "VIAGEN12_0");
        EXPECT_EQ(segment0_via_shape->vias[0].origin, (Point{.x = 45, .y = -2060}));

        const PhysicalPortSegmentData *segment1 = root.get_physical_port_segment(p0_segments[1]);
        ASSERT_NE(segment1, nullptr);
        ASSERT_TRUE(segment1->placement_status.has_value());
        EXPECT_EQ(*segment1->placement_status, PlacementStatus::COVER);

        const PhysicalPortSegmentData *segment2 = root.get_physical_port_segment(p0_segments[2]);
        ASSERT_NE(segment2, nullptr);
        ASSERT_TRUE(segment2->placement_status.has_value());
        EXPECT_EQ(*segment2->placement_status, PlacementStatus::PLACED);

        // P1: simple (no PORT wrapper) pin with POLYGON geometry directly
        // attached and its own top-level placement.
        const PhysicalPortId p1_id = find_id_by_name("P1");
        ASSERT_TRUE(p1_id.valid());
        const PhysicalPortData *p1 = root.get_physical_port(p1_id);
        ASSERT_NE(p1, nullptr);
        ASSERT_TRUE(p1->direction.has_value());
        EXPECT_EQ(*p1->direction, SignalDirection::OUTPUT);
        ASSERT_TRUE(p1->use.has_value());
        EXPECT_EQ(*p1->use, SignalUse::POWER);
        ASSERT_TRUE(p1->placement_status.has_value());
        EXPECT_EQ(*p1->placement_status, PlacementStatus::PLACED);
        ASSERT_TRUE(p1->location.has_value());
        EXPECT_EQ(p1->location->x, 45);
        EXPECT_EQ(p1->location->y, -2160);

        const std::vector<PhysicalPortSegmentId> p1_segments = root.get_physical_port_segments(p1_id);
        ASSERT_EQ(p1_segments.size(), 1u);
        // The synthetic segment for a simple pin has no placement of its
        // own - it lives on the parent PhysicalPort instead.
        EXPECT_FALSE(root.get_physical_port_segment(p1_segments[0])->placement_status.has_value());
        const std::vector<ShapeId> p1_shape_ids = root.get_physical_port_segment_shapes(p1_segments[0]);
        ASSERT_EQ(p1_shape_ids.size(), 1u);
        const ShapeData *p1_shape = root.get_shape(p1_shape_ids[0]);
        ASSERT_NE(p1_shape, nullptr);
        EXPECT_EQ(root.get_layer(p1_shape->layer)->name, "M2");
        ASSERT_EQ(p1_shape->polygons.size(), 1u);
        EXPECT_EQ(p1_shape->polygons[0].points.size(), 6u);

        // P2/P2.extra1: DIRECTION INOUT, USE GROUND, simple LAYER rect,
        // COVER placement - and a name with a literal "." in it (a real
        // DEF-legal identifier character), confirming name parsing
        // doesn't misinterpret it as a hierarchy separator.
        const PhysicalPortData *p2 = root.get_physical_port(find_id_by_name("P2"));
        ASSERT_NE(p2, nullptr);
        ASSERT_TRUE(p2->direction.has_value());
        EXPECT_EQ(*p2->direction, SignalDirection::INOUT);
        ASSERT_TRUE(p2->placement_status.has_value());
        EXPECT_EQ(*p2->placement_status, PlacementStatus::COVER);
        EXPECT_TRUE(find_id_by_name("P2.extra1").valid());

        // P3: DIRECTION FEEDTHRU, USE CLOCK, no geometry and no placement
        // statement at all - placement_status defaults to UNPLACED
        // (mirrors Placement's own no-statement-at-all handling), and the
        // one synthetic segment simply has no shapes.
        const PhysicalPortId p3_id = find_id_by_name("P3");
        ASSERT_TRUE(p3_id.valid());
        const PhysicalPortData *p3 = root.get_physical_port(p3_id);
        ASSERT_NE(p3, nullptr);
        ASSERT_TRUE(p3->direction.has_value());
        EXPECT_EQ(*p3->direction, SignalDirection::FEEDTHRU);
        ASSERT_TRUE(p3->use.has_value());
        EXPECT_EQ(*p3->use, SignalUse::CLOCK);
        ASSERT_TRUE(p3->placement_status.has_value());
        EXPECT_EQ(*p3->placement_status, PlacementStatus::UNPLACED);
        EXPECT_FALSE(p3->location.has_value());
        const std::vector<PhysicalPortSegmentId> p3_segments = root.get_physical_port_segments(p3_id);
        ASSERT_EQ(p3_segments.size(), 1u);
        EXPECT_EQ(root.get_physical_port_segment_shapes(p3_segments[0]).size(), 0u);

        // Bracket/angle-bracket edge cases in pin names parse without
        // crashing or truncating.
        EXPECT_TRUE(find_id_by_name("ARRAYPIN[0][10]").valid());
        EXPECT_TRUE(find_id_by_name("OUTBUS<1>").valid());
        EXPECT_TRUE(find_id_by_name("vectorpin[0]").valid());
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryBlockageWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<BlockageId> blockage_ids = root.get_layout_blockages(layout_id);
        // BLOCKAGES declares a stale count of 8 (same stale-count pattern
        // as COMPONENTS/PINS) - the fixture actually has 11 real entries
        // (6 LAYER, 5 PLACEMENT), in file order.
        ASSERT_EQ(blockage_ids.size(), 11u);

        auto shapes_of = [&](BlockageId id) -> std::vector<const ShapeData *>
        {
            std::vector<const ShapeData *> result;
            for (const ShapeId shape_id : root.get_blockage_shapes(id))
                if (const ShapeData *shape = root.get_shape(shape_id))
                    result.push_back(shape);
            return result;
        };

        // 1st: LAYER METAL1, single RECT, no component/spacing/width.
        const BlockageData *first = root.get_blockage(blockage_ids[0]);
        ASSERT_NE(first, nullptr);
        EXPECT_EQ(first->kind, BlockageKind::ROUTING);
        ASSERT_TRUE(first->layer_name.has_value());
        EXPECT_EQ(*first->layer_name, "METAL1");
        EXPECT_FALSE(first->placement.valid());
        EXPECT_FALSE(first->spacing.has_value());
        EXPECT_FALSE(first->design_rule_width.has_value());
        EXPECT_FALSE(first->is_soft);
        const std::vector<const ShapeData *> first_shapes = shapes_of(blockage_ids[0]);
        ASSERT_EQ(first_shapes.size(), 1u);
        ASSERT_EQ(first_shapes[0]->rects.size(), 1u);
        EXPECT_EQ(first_shapes[0]->rects[0].ll.x, 60);
        EXPECT_EQ(first_shapes[0]->rects[0].ur.y, 90);

        // 2nd: LAYER M2 + COMPONENT I1, POLYGON geometry (6 points).
        const BlockageData *second = root.get_blockage(blockage_ids[1]);
        ASSERT_NE(second, nullptr);
        ASSERT_TRUE(second->layer_name.has_value());
        EXPECT_EQ(*second->layer_name, "M2");
        ASSERT_TRUE(second->placement.valid());
        const PlacementData *second_placement = root.get_placement(second->placement);
        ASSERT_NE(second_placement, nullptr);
        EXPECT_EQ(second_placement->name, "I1");
        const std::vector<const ShapeData *> second_shapes = shapes_of(blockage_ids[1]);
        ASSERT_EQ(second_shapes.size(), 1u);
        ASSERT_EQ(second_shapes[0]->polygons.size(), 1u);
        EXPECT_EQ(second_shapes[0]->polygons[0].points.size(), 6u);

        // 5th: LAYER M1 + SPACING 3.
        const BlockageData *fifth = root.get_blockage(blockage_ids[4]);
        ASSERT_NE(fifth, nullptr);
        ASSERT_TRUE(fifth->spacing.has_value());
        EXPECT_EQ(*fifth->spacing, 3);
        EXPECT_FALSE(fifth->design_rule_width.has_value());

        // 6th: LAYER M1 + DESIGNRULEWIDTH 45.
        const BlockageData *sixth = root.get_blockage(blockage_ids[5]);
        ASSERT_NE(sixth, nullptr);
        ASSERT_TRUE(sixth->design_rule_width.has_value());
        EXPECT_EQ(*sixth->design_rule_width, 45);
        EXPECT_FALSE(sixth->spacing.has_value());

        // 7th: bare PLACEMENT, 4 RECTs, no component/density/soft.
        const BlockageData *seventh = root.get_blockage(blockage_ids[6]);
        ASSERT_NE(seventh, nullptr);
        EXPECT_EQ(seventh->kind, BlockageKind::PLACEMENT);
        EXPECT_FALSE(seventh->layer_name.has_value());
        EXPECT_FALSE(seventh->placement.valid());
        EXPECT_FALSE(seventh->is_soft);
        EXPECT_FALSE(seventh->placement_max_density.has_value());
        EXPECT_EQ(shapes_of(blockage_ids[6])[0]->rects.size(), 4u);

        // 8th: PLACEMENT + PARTIAL 0.40 + COMPONENT I1.
        const BlockageData *eighth = root.get_blockage(blockage_ids[7]);
        ASSERT_NE(eighth, nullptr);
        ASSERT_TRUE(eighth->placement.valid());
        EXPECT_EQ(root.get_placement(eighth->placement)->name, "I1");
        ASSERT_TRUE(eighth->placement_max_density.has_value());
        EXPECT_DOUBLE_EQ(*eighth->placement_max_density, 0.40);

        // 10th: PLACEMENT + SOFT.
        const BlockageData *tenth = root.get_blockage(blockage_ids[9]);
        ASSERT_NE(tenth, nullptr);
        EXPECT_TRUE(tenth->is_soft);

        // 11th: PLACEMENT + PARTIAL 0.40 (no COMPONENT).
        const BlockageData *eleventh = root.get_blockage(blockage_ids[10]);
        ASSERT_NE(eleventh, nullptr);
        ASSERT_TRUE(eleventh->placement_max_density.has_value());
        EXPECT_DOUBLE_EQ(*eleventh->placement_max_density, 0.40);
        EXPECT_FALSE(eleventh->placement.valid());
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryLayoutViaWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<LayoutViaId> via_ids = root.get_layout_vias(layout_id);
        ASSERT_EQ(via_ids.size(), 11u);

        auto find_id_by_name = [&](const std::string &name) -> LayoutViaId
        {
            for (const LayoutViaId id : via_ids)
            {
                const LayoutViaData *via = root.get_layout_via(id);
                if (via && via->name == name)
                    return id;
            }
            return LayoutViaId{};
        };
        auto find_layer = [&](LayoutViaId id, const std::string &layer_name) -> const ViaLayerData *
        {
            for (const ViaLayerId layer_id : root.get_layout_via_layers(id))
                if (const ViaLayerData *layer = root.get_via_layer(layer_id); layer && layer->layer_name == layer_name)
                    return layer;
            return nullptr;
        };

        // VIAGEN12_0: 4 RECT statements on V1 alone, grouped into one
        // ViaLayer (not 4 separate ones) - same grouping idiom as
        // shapes_from_pin_like.
        const LayoutViaId viagen0_id = find_id_by_name("VIAGEN12_0");
        ASSERT_TRUE(viagen0_id.valid());
        ASSERT_EQ(root.get_layout_via_layers(viagen0_id).size(), 3u);
        const ViaLayerData *viagen0_v1 = find_layer(viagen0_id, "V1");
        ASSERT_NE(viagen0_v1, nullptr);
        EXPECT_EQ(viagen0_v1->rects.size(), 4u);
        const ViaLayerData *viagen0_metal1 = find_layer(viagen0_id, "METAL1");
        ASSERT_NE(viagen0_metal1, nullptr);
        ASSERT_EQ(viagen0_metal1->rects.size(), 1u);
        EXPECT_EQ(viagen0_metal1->rects[0].ll.x, -4400);
        EXPECT_EQ(viagen0_metal1->rects[0].ur.y, 3800);

        // VIAGEN12_4: VIARULE-generated, no RECT layers of its own.
        const LayoutViaId viagen4_id = find_id_by_name("VIAGEN12_4");
        ASSERT_TRUE(viagen4_id.valid());
        EXPECT_EQ(root.get_layout_via_layers(viagen4_id).size(), 0u);
        const ViaRuleReferenceId via_rule_id = root.get_layout_via_via_rule(viagen4_id);
        ASSERT_TRUE(via_rule_id.valid());
        const ViaRuleReferenceData *via_rule = root.get_via_rule_reference(via_rule_id);
        ASSERT_NE(via_rule, nullptr);
        EXPECT_EQ(via_rule->via_rule_name, "VIAGEN12");
        ASSERT_TRUE(via_rule->cut_size.has_value());
        EXPECT_EQ(via_rule->cut_size->x, 1600);
        EXPECT_EQ(via_rule->cut_size->y, 1600);
        EXPECT_EQ(via_rule->bot_layer_name, "M1");
        EXPECT_EQ(via_rule->cut_layer_name, "V1");
        EXPECT_EQ(via_rule->top_layer_name, "M2");
        ASSERT_TRUE(via_rule->cut_spacing.has_value());
        EXPECT_EQ(via_rule->cut_spacing->x, 5600);
        EXPECT_EQ(via_rule->cut_spacing->y, 6100);
        ASSERT_TRUE(via_rule->bot_enclosure.has_value());
        EXPECT_EQ(via_rule->bot_enclosure->x, 100);
        ASSERT_TRUE(via_rule->top_enclosure.has_value());
        EXPECT_EQ(via_rule->top_enclosure->x, 150);

        // VIAGEN12_1: one POLYGON layer plus two RECT layers.
        const LayoutViaId viagen1_id = find_id_by_name("VIAGEN12_1");
        ASSERT_TRUE(viagen1_id.valid());
        const ViaLayerData *viagen1_metal1 = find_layer(viagen1_id, "METAL1");
        ASSERT_NE(viagen1_metal1, nullptr);
        ASSERT_EQ(viagen1_metal1->polygons.size(), 1u);
        EXPECT_EQ(viagen1_metal1->polygons[0].points.size(), 6u);
        EXPECT_EQ(viagen1_metal1->rects.size(), 0u);
        ASSERT_NE(find_layer(viagen1_id, "M2"), nullptr);
        ASSERT_NE(find_layer(viagen1_id, "V1"), nullptr);

        // CUSTOMVIA: POLYGON only, no via_rule.
        const LayoutViaId custom_id = find_id_by_name("CUSTOMVIA");
        ASSERT_TRUE(custom_id.valid());
        ASSERT_EQ(root.get_layout_via_layers(custom_id).size(), 1u);
        EXPECT_FALSE(root.get_layout_via_via_rule(custom_id).valid());

        // myvia1: 3 RECT layers, no via_rule.
        const LayoutViaId myvia1_id = find_id_by_name("myvia1");
        ASSERT_TRUE(myvia1_id.valid());
        ASSERT_EQ(root.get_layout_via_layers(myvia1_id).size(), 3u);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryRegionWithCorrectFields)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);
        const std::vector<RegionId> region_ids = root.get_layout_regions(layout_id);
        ASSERT_EQ(region_ids.size(), 2u);

        auto find_by_name = [&](const std::string &name) -> const RegionData *
        {
            for (const RegionId id : region_ids)
            {
                const RegionData *region = root.get_region(id);
                if (region && region->name == name)
                    return region;
            }
            return nullptr;
        };

        // region1: 4 coordinate points = 2 rects (each a pair of opposite
        // corners), TYPE FENCE.
        const RegionData *region1 = find_by_name("region1");
        ASSERT_NE(region1, nullptr);
        ASSERT_TRUE(region1->region_type.has_value());
        EXPECT_EQ(*region1->region_type, "FENCE");
        ASSERT_EQ(region1->rects.size(), 2u);
        EXPECT_EQ(region1->rects[0].ll.x, -500);
        EXPECT_EQ(region1->rects[0].ur.x, 300);
        EXPECT_EQ(region1->rects[1].ll.x, 500);
        EXPECT_EQ(region1->rects[1].ur.x, 1000);

        // region2: 1 rect, TYPE GUIDE.
        const RegionData *region2 = find_by_name("region2");
        ASSERT_NE(region2, nullptr);
        ASSERT_TRUE(region2->region_type.has_value());
        EXPECT_EQ(*region2->region_type, "GUIDE");
        ASSERT_EQ(region2->rects.size(), 1u);
        EXPECT_EQ(region2->rects[0].ll.x, 4000);
        EXPECT_EQ(region2->rects[0].ur.y, 1000);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesRoutesWithRoutedGeometry)
    {
        const DesignId design_id = find_design_by_name(root, "design");
        const LayoutId layout_id = root.get_design_layout(design_id);

        // The route named `name`, if all its wiring is special or all regular.
        auto find_id_by_name_and_kind = [&](const std::string &name, bool is_special) -> RouteId
        {
            const RouteId id = root.get_route_by_name(layout_id, name);
            for (const WireId wire : root.get_route_wires(id))
                if (root.get_wire(wire)->is_special != is_special)
                    return RouteId{};
            for (const ShapeId shape : root.get_route_shapes(id))
                if (root.get_shape(shape)->is_special != is_special)
                    return RouteId{};
            return id;
        };
        auto shapes_of = [&](RouteId id) -> std::vector<ShapeData>
        {
            return routed_shapes(root, id);
        };

        // DUMMY (SPECIALNETS): a single "+ ROUTED M1 100 + SHAPE FILLWIRE
        // ( 0 0 ) ( 100 0 ) ;" - one Shape on M1, one 2-point Path, width
        // 100.
        const RouteId dummy_id = find_id_by_name_and_kind("DUMMY", true);
        ASSERT_TRUE(dummy_id.valid());
        const std::vector<ShapeData> dummy_shapes = shapes_of(dummy_id);
        ASSERT_EQ(dummy_shapes.size(), 1u);
        EXPECT_EQ(root.get_layer(dummy_shapes[0].layer)->name, "M1");
        ASSERT_EQ(dummy_shapes[0].paths.size(), 1u);
        EXPECT_EQ(dummy_shapes[0].paths[0].width, 100);
        ASSERT_EQ(dummy_shapes[0].paths[0].polygon.points.size(), 2u);
        EXPECT_EQ(dummy_shapes[0].paths[0].polygon.points[0].x, 0);
        EXPECT_EQ(dummy_shapes[0].paths[0].polygon.points[1].x, 100);
        // ... stored as one Wire: a Manhattan segment needs no general Shape.
        ASSERT_EQ(root.get_route_wires(dummy_id).size(), 1u);
        EXPECT_TRUE(root.get_route_shapes(dummy_id).empty());
        const WireData *dummy_wire = root.get_wire(root.get_route_wires(dummy_id)[0]);
        EXPECT_EQ(dummy_wire->routing_status, RoutingStatus::ROUTED);
        EXPECT_EQ(dummy_wire->route_shape, RouteShape::FILLWIRE);

        // N6 (NETS): 3 separate top-level ROUTED statements, all on M1,
        // no explicit WIDTH given -> M1's width (unset, so 0). The
        // Manhattan one is a Wire; the two diagonal ones a Wire can't hold
        // stay paths of one fallback Shape on M1.
        const RouteId n6_id = find_id_by_name_and_kind("N6", false);
        ASSERT_TRUE(n6_id.valid());
        ASSERT_EQ(root.get_route_wires(n6_id).size(), 1u);
        const WireData *n6_wire = root.get_wire(root.get_route_wires(n6_id)[0]);
        ASSERT_NE(n6_wire, nullptr);
        EXPECT_EQ(root.get_layer(n6_wire->layer)->name, "M1");
        ASSERT_EQ(n6_wire->segments.size(), 1u);
        EXPECT_EQ(n6_wire->segments[0].x, 1000);
        EXPECT_EQ(n6_wire->segments[0].y, -100);
        EXPECT_FALSE(n6_wire->segments[0].vertical);
        EXPECT_EQ(n6_wire->segments[0].length, 300);
        ASSERT_EQ(root.get_route_shapes(n6_id).size(), 1u);
        const ShapeData *n6_fallback = root.get_shape(root.get_route_shapes(n6_id)[0]);
        ASSERT_NE(n6_fallback, nullptr);
        EXPECT_EQ(root.get_layer(n6_fallback->layer)->name, "M1");
        EXPECT_EQ(n6_fallback->paths.size(), 2u);
        for (const ShapeData &shape : shapes_of(n6_id))
            for (const Path &path : shape.paths)
            {
                EXPECT_EQ(path.width, 0);
                EXPECT_EQ(path.polygon.points.size(), 2u);
            }

        // N4 (NETS): USE GROUND, + a routed path with a VIA (VIAGEN12) in
        // the middle - confirms VIA attachment at the last point seen.
        const RouteId n4_id = find_id_by_name_and_kind("N4", false);
        ASSERT_TRUE(n4_id.valid());
        ASSERT_TRUE(root.get_route(n4_id)->use.has_value());
        EXPECT_EQ(*root.get_route(n4_id)->use, SignalUse::GROUND);
        const std::vector<ShapeData> n4_shapes = shapes_of(n4_id);
        bool found_via = false;
        for (const ShapeData &shape : n4_shapes)
            if (!shape.vias.empty())
                found_via = true;
        EXPECT_TRUE(found_via);
    }

    TEST_F(DEFReaderCompleteFixture, CreatesEveryNonDefaultRuleWithCorrectFields)
    {
        // Scoped to the shared Technology (reused/created the same way
        // LEFReader does), not the Layout - find both rules by name
        // directly via Root's own by-name lookup (NonDefaultRule.name is
        // a plain index=True field, not unique_per_parent).
        const NonDefaultRuleId default_id = root.get_non_default_rule_by_name("DEFAULT");
        ASSERT_TRUE(default_id.valid());
        const NonDefaultRuleId rule2_id = root.get_non_default_rule_by_name("RULE2");
        ASSERT_TRUE(rule2_id.valid());

        const NonDefaultRuleData *default_rule = root.get_non_default_rule(default_id);
        ASSERT_NE(default_rule, nullptr);
        EXPECT_FALSE(default_rule->hard_spacing);
        const NonDefaultRuleData *rule2 = root.get_non_default_rule(rule2_id);
        ASSERT_NE(rule2, nullptr);
        EXPECT_TRUE(rule2->hard_spacing);

        // Both rules have the same layers/vias/viarules/mincuts - check
        // DEFAULT in full. WIDTH/DIAGWIDTH/SPACING/WIREEXT are written in
        // microns (10.1/8.01/2.2/1.1) - layerWidthVal()/etc. (the "Val"
        // accessors, as opposed to the obsolete plain double ones)
        // already convert to database units using the file's own UNITS
        // DISTANCE MICRONS 1000, same convention confirmed for ROW/
        // TRACKS/GCELLGRID earlier.
        ASSERT_EQ(default_rule->use_via_names.size(), 2u);
        EXPECT_EQ(default_rule->use_via_names[0], "M1_M2");
        EXPECT_EQ(default_rule->use_via_names[1], "M2_M3");
        ASSERT_EQ(default_rule->use_via_rule_names.size(), 1u);
        EXPECT_EQ(default_rule->use_via_rule_names[0], "VIAGEN12");
        ASSERT_EQ(default_rule->min_cuts.size(), 1u);
        EXPECT_EQ(default_rule->min_cuts[0].cut_layer_name, "V1");
        EXPECT_EQ(default_rule->min_cuts[0].num_cuts, 2);

        const std::vector<NonDefaultRuleLayerId> layer_ids = root.get_non_default_rule_layers(default_id);
        ASSERT_EQ(layer_ids.size(), 3u);

        auto find_layer = [&](const std::string &name) -> const NonDefaultRuleLayerData *
        {
            for (const NonDefaultRuleLayerId id : layer_ids)
                if (const NonDefaultRuleLayerData *layer = root.get_non_default_rule_layer(id); layer && layer->layer_name == name)
                    return layer;
            return nullptr;
        };

        const NonDefaultRuleLayerData *metal1 = find_layer("METAL1");
        ASSERT_NE(metal1, nullptr);
        ASSERT_TRUE(metal1->width.has_value());
        EXPECT_EQ(*metal1->width, 10100);
        ASSERT_TRUE(metal1->diag_width.has_value());
        EXPECT_EQ(*metal1->diag_width, 8010);
        ASSERT_TRUE(metal1->spacing.has_value());
        EXPECT_EQ(*metal1->spacing, 2200);
        ASSERT_TRUE(metal1->wire_extension.has_value());
        EXPECT_EQ(*metal1->wire_extension, 1100);

        const NonDefaultRuleLayerData *m2 = find_layer("M2");
        ASSERT_NE(m2, nullptr);
        ASSERT_TRUE(m2->width.has_value());
        EXPECT_EQ(*m2->width, 10100);
        EXPECT_FALSE(m2->diag_width.has_value());
        EXPECT_FALSE(m2->wire_extension.has_value());
    }

    TEST(DEFReaderErrors, FileNotFoundReturnsOne)
    {
        Root root;
        DEFReader reader;
        EXPECT_EQ(reader.read_def("/nonexistent/path.def", root, "test_lib"), 1);
    }

    // read_component_placements: UNITS 2000 rescaled onto 1000, the
    // repeated `a` ignored, and the malformed NETS after COMPONENTS never
    // parsed.
    TEST(DEFReaderComponentPlacements, ReadsOnlyComponentsRescaled)
    {
        DEFReader reader;
        DefComponentPlacements read;
        ASSERT_EQ(reader.read_component_placements(std::string(IO_TEST_FIXTURES_DIR) + "/component_placements.def", 1000.0, read), 0);
        EXPECT_EQ(read.design, "top");
        EXPECT_TRUE(read.invalid.empty());
        const std::vector<DefComponentPlacement> &placements = read.components;
        ASSERT_EQ(placements.size(), 3u);

        EXPECT_EQ(placements[0].name, "a");
        EXPECT_EQ(placements[0].cell, "CELL_A");
        EXPECT_EQ(placements[0].status, PlacementStatus::FIXED);
        ASSERT_TRUE(placements[0].location);
        EXPECT_EQ(placements[0].location->x, 1000);
        EXPECT_EQ(placements[0].location->y, 2000);
        EXPECT_EQ(placements[0].orientation, Orientation::FS);

        EXPECT_EQ(placements[1].name, "b");
        EXPECT_EQ(placements[1].status, PlacementStatus::UNPLACED);
        EXPECT_FALSE(placements[1].location);
        EXPECT_FALSE(placements[1].orientation);

        EXPECT_EQ(placements[2].name, "c");
        EXPECT_FALSE(placements[2].location);
        EXPECT_TRUE(std::ranges::any_of(reader.messages(), [](const std::string &m) { return m.find("COMPONENT a already exists") != std::string::npos; }));
    }

    // Each read registers only its own callbacks: a full read after a
    // placements read reads past COMPONENTS, and a placements read after
    // a full read creates nothing.
    TEST(DEFReaderComponentPlacements, ReadsDoNotKeepEachOthersCallbacks)
    {
        Root root;
        root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_design(DesignData{.library = root.create_library(LibraryData{.name = "lib"}), .name = "CELL_A"});
        const std::filesystem::path path = std::filesystem::path(test::scratch_path("def_reader_callbacks")) / "full.def";
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << "VERSION 5.8 ;\nDESIGN top ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                               "COMPONENTS 1 ;\n- u1 CELL_A + PLACED ( 0 0 ) N ;\nEND COMPONENTS\n"
                               "REGIONS 1 ;\n- r1 ( 0 0 ) ( 10 10 ) ;\nEND REGIONS\nEND DESIGN\n";

        DEFReader reader;
        DefComponentPlacements placements;
        ASSERT_EQ(reader.read_component_placements(path.string(), 1000.0, placements), 0);
        ASSERT_EQ(reader.read_def(path.string(), root, "lib"), 0);
        const DesignId top = find_design_by_name(root, "top");
        ASSERT_TRUE(top.valid());
        EXPECT_EQ(root.get_layout_regions(root.get_design_layout(top)).size(), 1u) << "REGIONS after COMPONENTS were read";

        const size_t designs = root.get_design_ids().size();
        ASSERT_EQ(reader.read_component_placements(path.string(), 1000.0, placements), 0);
        EXPECT_EQ(root.get_design_ids().size(), designs);
        EXPECT_EQ(placements.components.size(), 1u);
        std::filesystem::remove_all(path.parent_path());
    }

    TEST(DEFReaderComponentPlacements, UnknownTechnologyUnitsKeepTheFileValues)
    {
        DEFReader reader;
        DefComponentPlacements placements;
        ASSERT_EQ(reader.read_component_placements(std::string(IO_TEST_FIXTURES_DIR) + "/component_placements.def", 0, placements), 0);
        ASSERT_FALSE(placements.components.empty());
        ASSERT_TRUE(placements.components[0].location);
        EXPECT_EQ(placements.components[0].location->x, 2000);
    }

    TEST(DEFReaderComponentPlacements, AMissingFileIsAnError)
    {
        DEFReader reader;
        DefComponentPlacements placements;
        EXPECT_EQ(reader.read_component_placements("/nonexistent/path.def", 1000.0, placements), 1);
        EXPECT_TRUE(placements.components.empty());
    }

    TEST(DEFReaderComponentPlacements, AFileWithNoComponentsIsAnError)
    {
        const std::filesystem::path path = std::filesystem::path(test::scratch_path("def_reader_no_components")) / "rows.def";
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << "VERSION 5.8 ;\nDESIGN top ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                               "REGIONS 1 ;\n- r1 ( 0 0 ) ( 10 10 ) ;\nEND REGIONS\nEND DESIGN\n";
        DEFReader reader;
        DefComponentPlacements placements;
        EXPECT_EQ(reader.read_component_placements(path.string(), 1000.0, placements), 3);
        EXPECT_TRUE(std::ranges::any_of(reader.messages(), [](const std::string &m) { return m.find("no COMPONENTS section") != std::string::npos; }));
        std::filesystem::remove_all(path.parent_path());
    }

    // unit_scale_mismatch.def declares UNITS DISTANCE MICRONS 500 - coarser
    // than the pre-existing Technology's own 1000 (as if a LEF tech file
    // had already been read) - DEFReader must rescale every raw value it
    // reads (2x here: 1000/500) onto the Technology's actual grid rather
    // than storing them as if they were already at that scale (the
    // previous, buggy behavior - see defrUnitsCbkFn's own comment).
    TEST(DEFReaderUnitScale, RescalesGeometryWhenDefUnitsDifferFromTechnologyUnits)
    {
        Root root;
        root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        DEFReader reader;
        ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/unit_scale_mismatch.def", root, "test_lib"), 0);

        const DesignId design_id = find_design_by_name(root, "unit_scale_test");
        ASSERT_TRUE(design_id.valid());
        const LayoutId layout_id = root.get_design_layout(design_id);
        ASSERT_TRUE(layout_id.valid());

        const ShapeId diearea_id = root.get_layout_diearea(layout_id);
        const ShapeData *diearea = root.get_shape(diearea_id);
        ASSERT_TRUE(diearea && !diearea->polygons.empty());
        // The plain 2-corner DIEAREA shorthand goes through
        // Geometry::rect_to_polygon (a closed 5-point ring: ll, ll/ur.y,
        // ur, ur.x/ll.y, ll again) rather than staying a 2-point polygon.
        ASSERT_EQ(diearea->polygons.front().points.size(), 5u);
        EXPECT_EQ(diearea->polygons.front().points[0].x, 0);
        EXPECT_EQ(diearea->polygons.front().points[0].y, 0);
        EXPECT_EQ(diearea->polygons.front().points[2].x, 5000); // 2000 * (1000/400)
        EXPECT_EQ(diearea->polygons.front().points[2].y, 5000);

        const auto &row_ids = root.get_layout_rows(layout_id);
        ASSERT_EQ(row_ids.size(), 1u);
        const RowData *row = root.get_row(row_ids.front());
        ASSERT_TRUE(row && row->origin.has_value());
        EXPECT_EQ(row->origin->x, 250);  // 100 * 2.5
        EXPECT_EQ(row->origin->y, 500);  // 200 * 2.5
        ASSERT_TRUE(row->step_x.has_value());
        EXPECT_EQ(*row->step_x, 1000); // 400 * 2.5

        // The Technology's own shared scale must never be overwritten by a
        // disagreeing DEF - every Shape/Row/etc already created under LEF's
        // 1000 units/micron would otherwise silently go out of alignment.
        EXPECT_EQ(root.get_technology(root.get_technology_ids().front())->database_units_microns, 1000.0);

        bool saw_precision_warning = false;
        for (const std::string &message : reader.messages())
            if (message.find("WARNING") != std::string::npos && message.find("coarser") != std::string::npos)
                saw_precision_warning = true;
        EXPECT_TRUE(saw_precision_warning) << "expected a precision warning since DEF units (500) < technology units (1000)";
    }

    // A routed Path with no explicit PATHWIDTH token - the common case for
    // ordinary routing (most real DEF writers rely entirely on the LAYER's
    // own default LEF WIDTH instead) - takes the layer's width, not 0
    // (which would render as a hairline). route_default_width.def
    // has two nets on the same M1 layer - one with no PATHWIDTH at all,
    // one with an explicit override - proving both the default AND
    // that an explicit width still wins.
    TEST(DEFReaderRouteWidth, DefaultsToLayerWidthWhenPathwidthOmittedButExplicitOverrideStillWins)
    {
        Root root;
        const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 700});
        DEFReader reader;
        ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/route_default_width.def", root, "test_lib"), 0);

        const DesignId design_id = find_design_by_name(root, "route_width_test");
        ASSERT_TRUE(design_id.valid());
        const LayoutId layout_id = root.get_design_layout(design_id);
        ASSERT_TRUE(layout_id.valid());

        const std::vector<RouteId> &route_ids = root.get_layout_routes(layout_id);
        auto find_by_name = [&](const std::string &name) -> RouteId
        {
            for (const RouteId id : route_ids)
                if (const RouteData *route = root.get_route(id); route && route->name == name)
                    return id;
            return RouteId{};
        };
        auto first_path_width = [&](RouteId id) -> std::optional<int64_t>
        {
            for (const ShapeData &shape : routed_shapes(root, id))
                if (!shape.paths.empty())
                    return shape.paths.front().width;
            return std::nullopt;
        };

        const RouteId no_width_id = find_by_name("NET_NO_WIDTH");
        ASSERT_TRUE(no_width_id.valid());
        const std::optional<int64_t> no_width = first_path_width(no_width_id);
        ASSERT_TRUE(no_width.has_value());
        EXPECT_EQ(*no_width, 700); // defaults to M1's own declared LEF width

        const RouteId with_width_id = find_by_name("NET_WITH_WIDTH");
        ASSERT_TRUE(with_width_id.valid());
        const std::optional<int64_t> with_width = first_path_width(with_width_id);
        ASSERT_TRUE(with_width.has_value());
        EXPECT_EQ(*with_width, 50); // explicit PATHWIDTH still overrides the default
    }

    // DEF's own mirror of
    // lef_reader_test.cpp's LEFReaderViaRuleReferenceFixture tests:
    // ROWCOL/ORIGIN/OFFSET/PATTERN on a DEF VIAS VIARULE entry, plus
    // ShapeVia.width capture from a routed path's own current width at
    // each via's own point.
    class DEFReaderViaRuleReferenceFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 300});
            root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 300});
            root.create_layer(LayerData{.technology = technology_id, .name = "V1", .type = "CUT"});
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/via_rule_reference.def", root, "test_lib"), 0);

            design_id = find_design_by_name(root, "via_rule_reference_test");
            layout_id = design_id.valid() ? root.get_design_layout(design_id) : LayoutId{};
        }

        std::optional<int64_t> width_of_via_in_route(const std::string &route_name, const std::string &via_name)
        {
            for (const RouteId route_id : root.get_layout_routes(layout_id))
            {
                const RouteData *route = root.get_route(route_id);
                if (!route || route->name != route_name)
                    continue;
                for (const ShapeData &shape : routed_shapes(root, route_id))
                    for (const ShapeVia &via : shape.vias)
                        if (via.via_name == via_name)
                            return via.width;
            }
            return std::nullopt;
        }

        Root root;
        TechnologyId technology_id;
        DesignId design_id;
        LayoutId layout_id;
        DEFReader reader;
    };

    TEST_F(DEFReaderViaRuleReferenceFixture, ReadsAViaWithRowColOriginAndOffsetClauses)
    {
        ASSERT_TRUE(layout_id.valid());
        const LayoutViaId via_id = root.get_layout_via_by_name(layout_id, "VIA_ARRAY_1");
        ASSERT_TRUE(via_id.valid());
        const ViaRuleReferenceData *vr = root.get_via_rule_reference(root.get_layout_via_via_rule(via_id));
        ASSERT_TRUE(vr != nullptr);

        ASSERT_TRUE(vr->num_cut_rows.has_value());
        EXPECT_EQ(*vr->num_cut_rows, 2);
        EXPECT_EQ(*vr->num_cut_cols, 3);

        ASSERT_TRUE(vr->origin.has_value());
        EXPECT_EQ(vr->origin->x, 20);
        EXPECT_EQ(vr->origin->y, -30);

        ASSERT_TRUE(vr->bot_offset.has_value());
        EXPECT_EQ(vr->bot_offset->x, 10);
        EXPECT_EQ(vr->bot_offset->y, 20);
        ASSERT_TRUE(vr->top_offset.has_value());
        EXPECT_EQ(vr->top_offset->x, -10);
        EXPECT_EQ(vr->top_offset->y, -20);
    }

    TEST_F(DEFReaderViaRuleReferenceFixture, ReadsAViaWithAPatternClauseWithoutCrashingOrModelingIt)
    {
        ASSERT_TRUE(layout_id.valid());
        const LayoutViaId via_id = root.get_layout_via_by_name(layout_id, "VIA_PATTERN_1");
        ASSERT_TRUE(via_id.valid());
        const ViaRuleReferenceData *vr = root.get_via_rule_reference(root.get_layout_via_via_rule(via_id));
        ASSERT_TRUE(vr != nullptr);
        ASSERT_TRUE(vr->num_cut_rows.has_value());
        EXPECT_EQ(*vr->num_cut_rows, 2);
        EXPECT_EQ(*vr->num_cut_cols, 3);
    }

    TEST_F(DEFReaderViaRuleReferenceFixture, CapturesTheEnclosingPathsCurrentWidthAtEachViasOwnPoint)
    {
        ASSERT_TRUE(layout_id.valid());

        // "+ ROUTED M1 500 (0 0) (1000 0) VIA_ARRAY_1" - explicit PATHWIDTH
        // 500 still in effect when VIA_ARRAY_1 is placed.
        const std::optional<int64_t> width_with_override = width_of_via_in_route("NET_VIA_WITH_WIDTH", "VIA_ARRAY_1");
        ASSERT_TRUE(width_with_override.has_value());
        EXPECT_EQ(*width_with_override, 500);

        // "NEW M1 250 + SHAPE STRIPE (2000 0) (3000 0) VIA_PATTERN_1" - a
        // SPECIALNETS NEW sub-path requires its own explicit width token
        // (unlike ordinary NETS, where it's optional) - 250 here, not
        // the 500 the PRECEDING ROUTED segment used, confirming this
        // isn't just inherited from the first segment.
        const std::optional<int64_t> width_after_new = width_of_via_in_route("NET_VIA_WITH_WIDTH", "VIA_PATTERN_1");
        ASSERT_TRUE(width_after_new.has_value());
        EXPECT_EQ(*width_after_new, 250);

        // "+ ROUTED M1 (0 1000) (1000 1000) VIA_ARRAY_1" - no PATHWIDTH
        // token anywhere on this path at all, so this also defaults to
        // M1's own declared LEF width.
        const std::optional<int64_t> width_no_override = width_of_via_in_route("NET_VIA_NO_WIDTH", "VIA_ARRAY_1");
        ASSERT_TRUE(width_no_override.has_value());
        EXPECT_EQ(*width_no_override, 300);
    }

    // component_weight.def places two instances of CELL.
    namespace
    {
        std::string component_weight_path() { return std::string(IO_TEST_FIXTURES_DIR) + "/component_weight.def"; }

        size_t placement_count(const Root &root, LibraryId library)
        {
            const DesignId design = root.get_design_by_name(library, "component_weight_test");
            return design.valid() ? root.get_layout_placements(root.get_design_layout(design)).size() : 0;
        }
    }

    TEST(DEFReaderComponents, AComponentPrefersTheCellInTheDefsOwnLibrary)
    {
        Root root;
        root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        const LibraryId top = root.create_library(LibraryData{.name = "top"});
        const LibraryId other = root.create_library(LibraryData{.name = "other"});
        const DesignId own_cell = root.create_design(DesignData{.library = top, .name = "CELL"});
        root.create_design(DesignData{.library = other, .name = "CELL"});

        DEFReader reader;
        ASSERT_EQ(reader.read_def(component_weight_path(), root, "top"), 0);
        ASSERT_EQ(placement_count(root, top), 2u);
        const DesignId design = root.get_design_by_name(top, "component_weight_test");
        for (const PlacementId placement : root.get_layout_placements(root.get_design_layout(design)))
            EXPECT_EQ(root.get_placement(placement)->reference_design, own_cell);
    }

    TEST(DEFReaderComponents, AnAmbiguousCellNameIsReportedAndSkipped)
    {
        Root root;
        root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_design(DesignData{.library = root.create_library(LibraryData{.name = "x"}), .name = "CELL"});
        root.create_design(DesignData{.library = root.create_library(LibraryData{.name = "y"}), .name = "CELL"});

        DEFReader reader;
        reader.read_def(component_weight_path(), root, "top");
        EXPECT_EQ(placement_count(root, root.get_library_by_name("top")), 0u);
        const bool reported = std::ranges::any_of(reader.messages(), [](const std::string &m)
                                                  { return m.find("'CELL', which libraries x, y all have") != std::string::npos; });
        EXPECT_TRUE(reported);
    }


    // route_wires.def: net A on M1/M2 with a multi-point Manhattan path,
    // vias by technology, design and unknown name, and a diagonal path;
    // special net VDD with an explicit width and a via array.
    class DEFReaderRouteWiresFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
            root.create_layer(LayerData{.technology = technology_id, .name = "V1", .type = "CUT"});
            root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
            tech_via = root.create_via(ViaData{.technology = technology_id, .name = "TECH_VIA"});
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/route_wires.def", root, "test_lib"), 0);
            layout_id = root.get_design_layout(find_design_by_name(root, "route_wires_test"));
            ASSERT_TRUE(layout_id.valid());
        }

        RouteId route(const std::string &name) const
        {
            for (const RouteId id : root.get_layout_routes(layout_id))
                if (root.get_route(id)->name == name)
                    return id;
            return RouteId{};
        }

        const WireData *wire_on(RouteId route_id, const std::string &layer) const
        {
            for (const WireId id : root.get_route_wires(route_id))
                if (const WireData *wire = root.get_wire(id); wire && root.get_layer(wire->layer)->name == layer)
                    return wire;
            return nullptr;
        }

        Root root;
        DEFReader reader;
        ViaId tech_via;
        LayoutId layout_id;
    };

    TEST_F(DEFReaderRouteWiresFixture, AMultiPointManhattanPathIsContinuingSegmentsAtTheLayersWidth)
    {
        const WireData *m1 = wire_on(route("A"), "M1");
        ASSERT_NE(m1, nullptr);
        ASSERT_EQ(m1->segments.size(), 2u);
        const WireSegment &first = m1->segments[0];
        EXPECT_EQ(first.x, 0);
        EXPECT_EQ(first.y, 0);
        EXPECT_EQ(first.length, 1000);
        EXPECT_FALSE(first.vertical);
        EXPECT_FALSE(first.continues);
        EXPECT_EQ(first.width_index, 0);
        const WireSegment &second = m1->segments[1];
        EXPECT_EQ(second.x, 1000);
        EXPECT_EQ(second.y, 0);
        EXPECT_EQ(second.length, 2000);
        EXPECT_TRUE(second.vertical);
        EXPECT_TRUE(second.continues);
        EXPECT_TRUE(m1->widths.empty());

        const ShapeData shape = wire_to_shape(root, *m1);
        ASSERT_EQ(shape.paths.size(), 1u);
        EXPECT_EQ(shape.paths[0].width, 100);
        ASSERT_EQ(shape.paths[0].polygon.points.size(), 3u);
        EXPECT_EQ(shape.paths[0].polygon.points[2].x, 1000);
        EXPECT_EQ(shape.paths[0].polygon.points[2].y, 2000);
    }

    TEST_F(DEFReaderRouteWiresFixture, AViaReferencesTheDesignsViaBeforeTheTechnologys)
    {
        const WireData *m1 = wire_on(route("A"), "M1");
        ASSERT_NE(m1, nullptr);
        ASSERT_EQ(m1->vias.size(), 1u);
        EXPECT_EQ(m1->vias[0].via, tech_via);
        EXPECT_FALSE(m1->vias[0].layout_via.valid());
        EXPECT_EQ(m1->vias[0].x, 1000);
        EXPECT_EQ(m1->vias[0].y, 2000);
        EXPECT_EQ(m1->vias[0].orientation, Orientation::N);

        const WireData *m2 = wire_on(route("A"), "M2");
        ASSERT_NE(m2, nullptr);
        EXPECT_TRUE(m2->segments.empty());
        ASSERT_EQ(m2->vias.size(), 1u);
        EXPECT_EQ(m2->vias[0].layout_via, root.get_layout_via_by_name(layout_id, "DESIGN_VIA"));
        EXPECT_FALSE(m2->vias[0].via.valid());
        EXPECT_EQ(m2->vias[0].orientation, Orientation::FS);
        EXPECT_EQ(wire_via_name(root, m2->vias[0]), "DESIGN_VIA");
    }

    TEST_F(DEFReaderRouteWiresFixture, WhatAWireCantHoldStaysInAShapeOnItsLayer)
    {
        const RouteId a = route("A");
        ASSERT_EQ(root.get_route_shapes(a).size(), 1u);
        const ShapeData *fallback = root.get_shape(root.get_route_shapes(a)[0]);
        ASSERT_NE(fallback, nullptr);
        EXPECT_EQ(root.get_layer(fallback->layer)->name, "M1");
        ASSERT_EQ(fallback->paths.size(), 1u); // ( 0 0 ) ( 500 500 )
        EXPECT_EQ(fallback->paths[0].polygon.points[1].x, 500);
        ASSERT_EQ(fallback->vias.size(), 1u); // no via of that name
        EXPECT_EQ(fallback->vias[0].via_name, "UNKNOWN_VIA");

        const RouteId vdd = route("VDD");
        ASSERT_EQ(root.get_route_shapes(vdd).size(), 1u);
        const ShapeData *array = root.get_shape(root.get_route_shapes(vdd)[0]);
        ASSERT_NE(array, nullptr);
        ASSERT_EQ(array->via_iterates.size(), 1u);
        EXPECT_EQ(array->via_iterates[0].num_x, 2);
        EXPECT_EQ(array->via_iterates[0].num_y, 3);
    }

    TEST_F(DEFReaderRouteWiresFixture, AWidthOtherThanTheLayersIsIndexedIntoTheWiresWidths)
    {
        const WireData *m1 = wire_on(route("VDD"), "M1");
        ASSERT_NE(m1, nullptr);
        ASSERT_EQ(m1->segments.size(), 1u);
        EXPECT_EQ(m1->segments[0].width_index, 1);
        ASSERT_EQ(m1->widths.size(), 1u);
        EXPECT_EQ(m1->widths[0], 200);
        EXPECT_EQ(wire_width(root, *m1, m1->segments[0].width_index), 200);
    }
}

namespace le
{
    // Routing status, SHAPE, SHIELD and SPECIALNETS RECT/POLYGON/VIA
    // statements: each distinct wiring on a layer is its own Wire (and
    // Shape, for what a Wire can't hold).
    class DEFReaderRouteWiringFixture : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
            root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
            root.create_layer(LayerData{.technology = technology_id, .name = "V1", .type = "CUT"});
            root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
            const ViaId tech_via = root.create_via(ViaData{.technology = technology_id, .name = "TECH_VIA"});
            for (const char *layer : {"V1", "M1", "M2"})
                root.create_via_layer(ViaLayerData{.via = tech_via, .layer_name = layer});
            ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/route_wiring.def", root, "test_lib"), 0);
            layout_id = root.get_design_layout(find_design_by_name(root, "route_wiring_test"));
            ASSERT_TRUE(layout_id.valid());
        }

        RouteId route(const std::string &name) const
        {
            for (const RouteId id : root.get_layout_routes(layout_id))
                if (root.get_route(id)->name == name)
                    return id;
            return RouteId{};
        }

        // The Wire of `route_id` on `layer` with that status and shape.
        const WireData *wire_with(RouteId route_id, const std::string &layer, std::optional<RoutingStatus> status,
                                  std::optional<RouteShape> shape) const
        {
            for (const WireId id : root.get_route_wires(route_id))
                if (const WireData *wire = root.get_wire(id); wire && root.get_layer(wire->layer)->name == layer &&
                                                               wire->routing_status == status && wire->route_shape == shape)
                    return wire;
            return nullptr;
        }

        Root root;
        DEFReader reader;
        LayoutId layout_id;
    };

    TEST_F(DEFReaderRouteWiringFixture, EachPathKeepsItsStatementsStatusAndItsOwnShape)
    {
        const RouteId vdd = route("VDD");
        const WireData *stripe = wire_with(vdd, "M1", RoutingStatus::ROUTED, RouteShape::STRIPE);
        ASSERT_NE(stripe, nullptr);
        EXPECT_EQ(stripe->segments.size(), 1u);
        const WireData *followpin = wire_with(vdd, "M2", RoutingStatus::ROUTED, RouteShape::FOLLOWPIN);
        ASSERT_NE(followpin, nullptr);
        EXPECT_TRUE(followpin->segments[0].vertical);
        const WireData *fixed = wire_with(vdd, "M1", RoutingStatus::FIXED, std::nullopt);
        ASSERT_NE(fixed, nullptr);
        EXPECT_EQ(fixed->segments[0].y, 2000);
    }

    TEST_F(DEFReaderRouteWiringFixture, ShieldWiringNamesTheNetItShields)
    {
        const RouteId vdd = route("VDD");
        EXPECT_EQ(root.get_route(vdd)->shield_nets, (CompactVector<std::string>{"SIG"}));
        const WireData *shield = wire_with(vdd, "M2", RoutingStatus::SHIELD, std::nullopt);
        ASSERT_NE(shield, nullptr);
        EXPECT_EQ(shield->shield_index, std::optional<unsigned char>(0));
        EXPECT_EQ(shield->segments[0].y, 3000);
    }

    TEST_F(DEFReaderRouteWiringFixture, RegularNetsKeepFixedAndNoshield)
    {
        const RouteId sig = route("SIG");
        const WireData *fixed = wire_with(sig, "M1", RoutingStatus::FIXED, std::nullopt);
        ASSERT_NE(fixed, nullptr);
        EXPECT_EQ(fixed->segments.size(), 2u); // the NEW path continues the FIXED statement
        EXPECT_NE(wire_with(sig, "M2", RoutingStatus::NOSHIELD, std::nullopt), nullptr);
        EXPECT_TRUE(root.get_route(sig)->shield_nets.empty());
    }

    TEST_F(DEFReaderRouteWiringFixture, RectsAndPolygonsAreRouteShapesWithTheirWiringAndMask)
    {
        const RouteId vdd = route("VDD");
        const ShapeData *rect = nullptr;
        const ShapeData *polygon = nullptr;
        for (const ShapeId id : root.get_route_shapes(vdd))
        {
            const ShapeData *shape = root.get_shape(id);
            if (!shape->rects.empty())
                rect = shape;
            if (!shape->polygons.empty())
                polygon = shape;
        }
        ASSERT_NE(rect, nullptr);
        EXPECT_EQ(root.get_layer(rect->layer)->name, "M1");
        EXPECT_EQ(rect->routing_status, RoutingStatus::FIXED);
        EXPECT_EQ(rect->route_shape, RouteShape::RING);
        ASSERT_EQ(rect->rects.size(), 1u);
        EXPECT_EQ(rect->rects[0].ll.x, 0);
        EXPECT_EQ(rect->rects[0].ur.y, 100);
        EXPECT_EQ(rect->rect_masks, (CompactVector<int>{2}));
        ASSERT_NE(polygon, nullptr);
        EXPECT_EQ(root.get_layer(polygon->layer)->name, "M2");
        EXPECT_EQ(polygon->routing_status, RoutingStatus::COVER);
        EXPECT_FALSE(polygon->route_shape.has_value());
        EXPECT_EQ(polygon->polygons[0].points.size(), 3u);
        EXPECT_TRUE(polygon->polygon_masks.empty());
    }

    TEST_F(DEFReaderRouteWiringFixture, ViaStatementsPlaceTheirViaAtEveryPointOnItsRoutingLayer)
    {
        const RouteId vdd = route("VDD");
        // The parser gives a VIA statement without a status ROUTED.
        const WireData *tech = wire_with(vdd, "M1", RoutingStatus::ROUTED, std::nullopt);
        ASSERT_NE(tech, nullptr);
        ASSERT_EQ(tech->vias.size(), 2u);
        EXPECT_EQ(tech->vias[0].orientation, Orientation::FS);
        EXPECT_EQ(tech->vias[1].x, 600);
        const WireData *design = wire_with(vdd, "M1", RoutingStatus::ROUTED, RouteShape::STRIPE);
        ASSERT_NE(design, nullptr);
        ASSERT_EQ(design->vias.size(), 1u);
        EXPECT_TRUE(design->vias[0].layout_via.valid());
    }

    // Technology and cells shared by the fixtures below.
    void add_route_test_technology(Root &root)
    {
        const TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
        root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING", .width = 100});
        root.create_layer(LayerData{.technology = technology_id, .name = "M2", .type = "ROUTING", .width = 100});
        root.create_design(DesignData{.library = root.create_library(LibraryData{.name = "test_lib"}), .name = "CELL"});
    }

    // How much of `route`'s wiring is special and regular, Wires and Shapes
    // apart.
    struct WiringCounts
    {
        int special_wires = 0, regular_wires = 0, special_shapes = 0, regular_shapes = 0;
        bool operator==(const WiringCounts &) const = default;
    };
    WiringCounts wiring_counts(const Root &root, RouteId route)
    {
        WiringCounts counts;
        for (const WireId id : root.get_route_wires(route))
            ++(root.get_wire(id)->is_special ? counts.special_wires : counts.regular_wires);
        for (const ShapeId id : root.get_route_shapes(route))
            ++(root.get_shape(id)->is_special ? counts.special_shapes : counts.regular_shapes);
        return counts;
    }
    void PrintTo(const WiringCounts &c, std::ostream *os)
    {
        *os << "special wires " << c.special_wires << ", regular wires " << c.regular_wires << ", special shapes " << c.special_shapes
            << ", regular shapes " << c.regular_shapes;
    }

    // Every Wire, Shape, PhysicalPortSegment and ViaLayer has a live owner.
    void expect_no_orphans(const Root &root)
    {
        for (const WireId id : root.get_wire_ids())
            EXPECT_NE(root.get_route(root.get_wire(id)->route), nullptr) << "wire " << id.index;
        for (const ShapeId id : root.get_shape_ids())
            EXPECT_TRUE(root.get_shape(id)->owner.valid()) << "shape " << id.index;
        for (const PhysicalPortSegmentId id : root.get_physical_port_segment_ids())
            EXPECT_NE(root.get_physical_port(root.get_physical_port_segment(id)->physical_port), nullptr) << "segment " << id.index;
        for (const ViaLayerId id : root.get_via_layer_ids())
        {
            const ViaLayerData *layer = root.get_via_layer(id);
            EXPECT_TRUE(root.get_layout_via(layer->layout_via) || root.get_via(layer->via) || root.get_non_default_rule_via(layer->non_default_rule_via))
                << "via layer " << id.index;
        }
    }

    bool has_message(const DEFReader &reader, const std::string &text)
    {
        return std::ranges::any_of(reader.messages(), [&](const std::string &message) { return message.find(text) != std::string::npos; });
    }

    TEST(DEFReaderNets, ANetInBothSectionsIsOneRouteWithBothSectionsWiring)
    {
        Root root;
        add_route_test_technology(root);
        DEFReader reader;
        ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/net_in_both_sections.def", root, "test_lib"), 0);
        EXPECT_TRUE(reader.messages().empty()) << reader.messages().front();
        const LayoutId layout = root.get_design_layout(find_design_by_name(root, "net_in_both_sections_test"));
        ASSERT_EQ(root.get_layout_routes(layout).size(), 1u);
        const RouteId vdd = root.get_route_by_name(layout, "VDD");
        const RouteData *route = root.get_route(vdd);
        ASSERT_NE(route, nullptr);
        EXPECT_EQ(route->use, std::optional<SignalUse>(SignalUse::POWER));
        EXPECT_EQ(route->shield_nets, (CompactVector<std::string>{"SIG"}));

        // SPECIALNETS: a STRIPE wire on M1, a SHIELD wire on M2, a RECT;
        // NETS: a wire on M1 and a diagonal path only a Shape can hold.
        EXPECT_EQ(wiring_counts(root, vdd), (WiringCounts{.special_wires = 2, .regular_wires = 1, .special_shapes = 1, .regular_shapes = 1}));
        for (const WireId id : root.get_route_wires(vdd))
        {
            const WireData *wire = root.get_wire(id);
            EXPECT_EQ(wire->is_special, wire->segments[0].y != 500) << "the NETS wire is at y 500";
            if (wire->routing_status == RoutingStatus::SHIELD)
                EXPECT_EQ(wire->shield_index, std::optional<unsigned char>(0));
        }
        for (const ShapeId id : root.get_route_shapes(vdd))
        {
            const ShapeData *shape = root.get_shape(id);
            EXPECT_EQ(shape->is_special, !shape->rects.empty());
        }
        expect_no_orphans(root);
    }

    TEST(DEFReaderDuplicates, EachDuplicateIsReportedAndSkippedWithItsContents)
    {
        Root root;
        add_route_test_technology(root);
        DEFReader reader;
        ASSERT_EQ(reader.read_def(std::string(IO_TEST_FIXTURES_DIR) + "/duplicates.def", root, "test_lib"), 0);
        const LayoutId layout = root.get_design_layout(find_design_by_name(root, "duplicates_test"));
        ASSERT_TRUE(layout.valid());

        for (const char *message : {"DIEAREA already exists - ignored", "ROW ROW_0 already exists - ignored", "VIA DESIGN_VIA already exists - ignored",
                                    "REGION R1 already exists - ignored", "COMPONENT U1 already exists - ignored",
                                    "PIN P1 already exists - ignored", "PIN P2 already exists - ignored",
                                    "SPECIALNET VDD already exists - ignored", "NET SIG already exists - ignored"})
            EXPECT_TRUE(has_message(reader, message)) << message;

        // The first of each is kept, whole.
        const ShapeData *diearea = root.get_shape(root.get_layout_diearea(layout));
        ASSERT_NE(diearea, nullptr);
        EXPECT_EQ(std::ranges::max(diearea->polygons[0].points, {}, &Point::x).x, 10000);
        ASSERT_EQ(root.get_layout_rows(layout).size(), 1u);
        EXPECT_EQ(root.get_row(root.get_layout_rows(layout)[0])->num_x, 10);
        ASSERT_EQ(root.get_layout_vias(layout).size(), 1u);
        const std::vector<ViaLayerId> &via_layers = root.get_layout_via_layers(root.get_layout_vias(layout)[0]);
        ASSERT_EQ(via_layers.size(), 1u);
        EXPECT_EQ(root.get_via_layer(via_layers[0])->layer_name, "M1");
        ASSERT_EQ(root.get_layout_regions(layout).size(), 1u);
        EXPECT_EQ(root.get_region(root.get_layout_regions(layout)[0])->rects[0].ur.x, 100);
        ASSERT_EQ(root.get_layout_placements(layout).size(), 1u);
        EXPECT_EQ(root.get_placement(root.get_layout_placements(layout)[0])->location->x, 0);
        ASSERT_EQ(root.get_layout_physical_ports(layout).size(), 2u);
        for (const PhysicalPortId port : root.get_layout_physical_ports(layout))
            EXPECT_EQ(root.get_physical_port_segments(port).size(), 1u) << root.get_physical_port(port)->name;
        const PhysicalPortData *p1 = root.get_physical_port(root.get_physical_port_by_name(layout, "P1"));
        ASSERT_NE(p1, nullptr);
        EXPECT_EQ(p1->location->x, 100);
        ASSERT_EQ(root.get_layout_routes(layout).size(), 2u);
        EXPECT_EQ(wiring_counts(root, root.get_route_by_name(layout, "VDD")), (WiringCounts{.special_wires = 1}));
        EXPECT_EQ(wiring_counts(root, root.get_route_by_name(layout, "SIG")), (WiringCounts{.regular_wires = 1}));
        expect_no_orphans(root);
    }

    TEST(DEFReaderNets, AUseTheTwoSectionsDisagreeOnKeepsTheFirstWithAWarning)
    {
        const std::string path = test::scratch_path("le_def_reader_use_mismatch.def");
        std::ofstream(path) << "VERSION 5.8 ;\nDESIGN use_mismatch ;\nUNITS DISTANCE MICRONS 1000 ;\n"
                               "SPECIALNETS 1 ;\n- VDD + USE POWER ;\nEND SPECIALNETS\n"
                               "NETS 1 ;\n- VDD + USE GROUND ;\nEND NETS\nEND DESIGN\n";
        Root root;
        add_route_test_technology(root);
        DEFReader reader;
        ASSERT_EQ(reader.read_def(path, root, "test_lib"), 0);
        EXPECT_TRUE(has_message(reader, "NET VDD: USE GROUND differs from the other section's USE POWER - kept POWER"));
        const LayoutId layout = root.get_design_layout(find_design_by_name(root, "use_mismatch"));
        EXPECT_EQ(root.get_route(root.get_route_by_name(layout, "VDD"))->use, std::optional<SignalUse>(SignalUse::POWER));
    }
}
