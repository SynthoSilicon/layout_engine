#include "le/extension.hpp"
#include "le/extension_overlay.hpp"
#include "le/schematic.hpp"
#include "session_test.hpp"
#include "../../pipelines/pipeline_options.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace
{
    using WriteViewEdits = le::test::SessionTest;
    using ExtensionContext = le::test::SessionTest;
    using SessionFiles = le::test::SessionTest;
    using SessionRulers = le::test::SessionTest;
    using ExtensionData = le::test::SessionTest;
    using ShapeBuilder = le::test::SessionTest;
    using Units = le::test::SessionTest;
    using ViewShapeOps = le::test::SessionTest;
    using SessionSelection = le::test::SessionTest;
    // Runs `f` on its own thread and returns what it returned, or nullopt if
    // it hasn't finished in a few seconds - so a deadlock fails the test
    // instead of hanging it. A thread that never finishes is left running.
    // An exception (libstdc++ throws EDEADLK for a same-thread re-lock)
    // is rethrown here, where gtest reports it.
    template <class F>
    auto within_timeout(F f) -> std::optional<decltype(f())>
    {
        auto result = std::make_shared<std::promise<decltype(f())>>();
        std::future<decltype(f())> future = result->get_future();
        std::thread([result, f]() {
            try
            {
                result->set_value(f());
            }
            catch (...)
            {
                result->set_exception(std::current_exception());
            }
        }).detach();
        if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
            return std::nullopt;
        return future.get();
    }

    le::LayoutId add_layout(le::test::SessionHelpers &s)
    {
        le::WriteView view = s.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        return view.create_layout({.design = design}).value();
    }

    le::AbstractId add_abstract(le::ext::WriteView &view)
    {
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "cell"}).value();
        return view.create_abstract({.design = design}).value();
    }
}

TEST_F(ExtensionContext, AnOverlayIsToldTheLayoutOnShow)
{
    BLImage image(10, 10, BL_FORMAT_PRGB32);
    BLContext canvas(image);
    const le::OverlayFrame frame{};
    const le::ext::OverlayContext overlay(canvas, frame, handle, "test_ext");
    EXPECT_FALSE(overlay.current_layout().valid());

    const le::LayoutId layout = add_layout(*this);
    const le::DesignId design = read().root().get_layout(layout)->design;
    ASSERT_TRUE(write().create_abstract({.design = design}));
    ASSERT_TRUE(write().open_layout(design));
    EXPECT_EQ(overlay.current_layout(), layout);
    ASSERT_TRUE(write().open_abstract(design));
    EXPECT_FALSE(overlay.current_layout().valid()) << "the abstract is on show";
}

TEST_F(ExtensionContext, CurrentObjectsAreInvalidUntilSet)
{
    const le::ext::ExtensionContext ctx(handle, "test_ext");
    EXPECT_FALSE(ctx.current_technology().valid());
    EXPECT_FALSE(ctx.current_abstract().valid());
    EXPECT_FALSE(ctx.current_schematic().valid());
    EXPECT_FALSE(ctx.current_layout().valid());
}

TEST_F(ExtensionContext, CurrentObjectsMatchWhatWasSet)
{
    const le::LayoutId layout = add_layout(*this);
    le::SchematicId schematic;
    {
        le::WriteView view = write();
        const le::LibraryId library = view.create_library({.name = "logic"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        schematic = view.create_schematic({.design = design}).value();
        ASSERT_TRUE(view.set_current_layout(layout));
        ASSERT_TRUE(view.set_current_schematic(schematic));
    }

    const le::ext::ExtensionContext ctx(handle, "test_ext");
    EXPECT_EQ(ctx.current_layout(), layout);
    EXPECT_EQ(ctx.current_schematic(), schematic);
}

TEST_F(ExtensionContext, CurrentObjectsAreReadableInsideViewsAndTransactions)
{
    const le::LayoutId layout = add_layout(*this);
    ASSERT_TRUE(write().set_current_layout(layout));
    const le::LayoutId expected = layout;

    const auto in_read = within_timeout([handle = handle]() {
        le::ext::ExtensionContext ctx(handle, "test_ext");
        const le::ext::ReadView view = ctx.read();
        return view.current_layout();
    });
    ASSERT_TRUE(in_read.has_value()) << "ReadView::current_layout deadlocked";
    EXPECT_EQ(*in_read, expected);

    const auto in_write = within_timeout([handle = handle]() {
        le::ext::ExtensionContext ctx(handle, "test_ext");
        const le::ext::WriteView view = ctx.write();
        return view.current_layout();
    });
    ASSERT_TRUE(in_write.has_value()) << "WriteView::current_layout deadlocked";
    EXPECT_EQ(*in_write, expected);

    const auto in_transaction = within_timeout([handle = handle]() {
        le::ext::ExtensionContext ctx(handle, "test_ext");
        const le::ext::Transaction transaction = ctx.transaction("test");
        return ctx.current_layout();
    });
    ASSERT_TRUE(in_transaction.has_value()) << "ExtensionContext::current_layout deadlocked in a transaction";
    EXPECT_EQ(*in_transaction, expected);
}

// Writing straight to the database has to be asked for by name: root()
// is read-only, unrecorded_root() the writable Root that bypasses undo.
static_assert(std::is_same_v<decltype(std::declval<le::ext::WriteView &>().root()), const le::Root &>);
static_assert(std::is_same_v<decltype(std::declval<le::ext::WriteView &>().unrecorded_root()), le::Root &>);

TEST_F(WriteViewEdits, ALabelledViewIsOneUndoStep)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::LibraryId library;
    {
        le::ext::WriteView view = ctx.write("add library");
        library = view.create_library({.name = "lib"}).value();
        ASSERT_TRUE(view.update_library(library, {.name = "renamed"}));
    }
    ASSERT_EQ(static_cast<int>(read().command_history_size()), 1);
    EXPECT_EQ(read().command_history_at(0), "add library");
    EXPECT_EQ(ctx.read().root().get_library(library)->name, "renamed");

    ASSERT_EQ(write().undo(), true);
    EXPECT_TRUE(ctx.read().root().get_library_ids().empty());
    ASSERT_EQ(write().redo(), 1);
    {
        const le::ext::ReadView view = ctx.read();
        ASSERT_EQ(view.root().get_library_ids().size(), 1u);
        EXPECT_EQ(view.root().get_library(view.root().get_library_ids().front())->name, "renamed");
    }
}

TEST_F(WriteViewEdits, RenamesKeepTheGlobalNameIndexThroughUndoAndRedo)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::LibraryId library;
    le::LayerId layer;
    {
        le::ext::WriteView view = ctx.write("create");
        library = view.create_library({.name = "lib"}).value();
        const le::TechnologyId technology = view.create_technology({.database_units_microns = 1000.0}).value();
        layer = view.create_layer({.technology = technology, .name = "M1", .type = "ROUTING"}).value();
    }
    {
        le::ext::WriteView view = ctx.write("rename");
        ASSERT_TRUE(view.update_library(library, {.name = "renamed"}));
        ASSERT_TRUE(view.update_layer(layer, {.name = "M9"}));
    }

    const auto expect_names = [&](const char *library_name, const char *stale_library_name, const char *layer_name, const char *stale_layer_name)
    {
        const le::ext::ReadView view = ctx.read();
        EXPECT_EQ(view.root().get_library_by_name(library_name), library);
        EXPECT_FALSE(view.root().get_library_by_name(stale_library_name).valid());
        EXPECT_EQ(view.root().get_layer_by_name(layer_name), layer);
        EXPECT_FALSE(view.root().get_layer_by_name(stale_layer_name).valid());
    };
    expect_names("renamed", "lib", "M9", "M1");
    ASSERT_EQ(write().undo(), true);
    expect_names("lib", "renamed", "M1", "M9");
    ASSERT_EQ(write().redo(), 1);
    expect_names("renamed", "lib", "M9", "M1");
}

TEST_F(WriteViewEdits, ADuplicateGlobalNameIsAnErrorAndRecordsNothing)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::LibraryId other;
    {
        le::ext::WriteView view = ctx.write("create");
        ASSERT_TRUE(view.create_library({.name = "lib"}));
        other = view.create_library({.name = "other"}).value();
    }
    {
        le::ext::WriteView view = ctx.write("clash");
        const auto created = view.create_library({.name = "lib"});
        ASSERT_FALSE(created.has_value());
        EXPECT_EQ(created.error(), "a Library with this name ('lib') already exists");
        const auto renamed = view.update_library(other, {.name = "lib"});
        ASSERT_FALSE(renamed.has_value());
        EXPECT_EQ(renamed.error(), "a Library with this name ('lib') already exists");
    }
    EXPECT_EQ(ctx.read().root().get_library_ids().size(), 2u);
    EXPECT_EQ(ctx.read().root().get_library(other)->name, "other");
}

TEST_F(WriteViewEdits, AnUnlabelledViewRecordsNothing)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.create_library({.name = "lib"}));
    }
    EXPECT_EQ(static_cast<int>(read().command_history_size()), 0);
    EXPECT_EQ(read().can_undo(), 0);
}

TEST_F(WriteViewEdits, ALabelledViewJoinsAnOpenStep)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    write().begin_command("outer");
    {
        le::ext::WriteView view = ctx.write("inner");
        ASSERT_TRUE(view.create_library({.name = "lib"}));
    }
    EXPECT_EQ(session.renderer().renders_held(), 1);
    write().end_command(1);
    ASSERT_EQ(static_cast<int>(read().command_history_size()), 1);
    EXPECT_EQ(read().command_history_at(0), "outer");
    ASSERT_EQ(write().undo(), true);
    EXPECT_TRUE(ctx.read().root().get_library_ids().empty());
}

TEST_F(WriteViewEdits, ErrorsComeBackAsValues)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write("errors");

        const auto orphan = view.create_design({.library = le::LibraryId{}, .name = "cell"});
        ASSERT_FALSE(orphan);
        EXPECT_EQ(orphan.error(), "unknown library - no such Library exists");

        const le::AbstractId abstract = add_abstract(view);
        ASSERT_TRUE(view.create_terminal({.abstract = abstract, .name = "A"}));
        const auto clash = view.create_terminal({.abstract = abstract, .name = "A"});
        ASSERT_FALSE(clash);
        EXPECT_EQ(clash.error(), "a sibling Terminal with this name ('A') already exists");

        const auto unknown_update = view.update_library(le::LibraryId{}, {.name = "x"});
        ASSERT_FALSE(unknown_update);
        EXPECT_EQ(unknown_update.error(), "unknown id");
        const auto bad_move = view.update_abstract(abstract, {.design = le::DesignId{}});
        ASSERT_FALSE(bad_move);
        EXPECT_EQ(bad_move.error(), "unknown design - no such Design exists");
        EXPECT_FALSE(view.delete_library(le::LibraryId{}));

        const auto ownerless = view.create_shape({.rects = {le::Rect{{0, 0}, {10, 10}}}});
        ASSERT_FALSE(ownerless);
        EXPECT_EQ(ownerless.error(), "an owner is required");
    }
}

TEST_F(WriteViewEdits, ACascadingDeleteUndoes)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write("setup");
        const le::AbstractId abstract = add_abstract(view);
        ASSERT_TRUE(view.create_terminal({.abstract = abstract, .name = "A"}));
        ASSERT_TRUE(view.create_terminal({.abstract = abstract, .name = "B"}));
    }
    const auto abstract_of = [&ctx]() {
        const le::ext::ReadView view = ctx.read();
        const le::DesignId design = view.root().get_library_designs(view.root().get_library_by_name("lib")).front();
        return view.root().get_design_abstract(design);
    };
    {
        const le::AbstractId abstract = abstract_of();
        le::ext::WriteView view = ctx.write("delete");
        ASSERT_TRUE(view.delete_abstract(abstract));
    }
    EXPECT_FALSE(abstract_of().valid());

    ASSERT_EQ(write().undo(), true);
    const le::AbstractId restored = abstract_of();
    ASSERT_TRUE(restored.valid());
    EXPECT_EQ(ctx.read().root().get_abstract_terminals(restored).size(), 2u);
}

namespace
{
    // A Technology (1000 dbu per micron), layers M1/M2 and a Layout holding
    // two free-standing M1 rects, all made through the WriteView API.
    struct ShapeScene
    {
        le::LayerId m1;
        le::LayerId m2;
        le::LayoutId layout;
        std::vector<le::ShapeId> rects;

        std::vector<le::GeometryId> inputs() const { return {rects.begin(), rects.end()}; }
    };

    ShapeScene add_shape_scene(le::ext::WriteView &view)
    {
        ShapeScene scene;
        const le::TechnologyId technology = view.create_technology({.database_units_microns = 1000}).value();
        scene.m1 = view.create_layer({.technology = technology, .name = "M1", .type = "ROUTING"}).value();
        scene.m2 = view.create_layer({.technology = technology, .name = "M2", .type = "ROUTING"}).value();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
        scene.layout = view.create_layout({.design = design}).value();
        for (const le::Rect rect : {le::Rect{{0, 0}, {1000, 2000}}, le::Rect{{500, 500}, {4000, 4000}}})
            scene.rects.push_back(view.create_shape({.owner = le::ShapeOwner::in_layout(scene.layout), .layer = scene.m1, .rects = {rect}}).value());
        return scene;
    }
}

TEST_F(ViewShapeOps, BboxCoversTheGivenShapes)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    ShapeScene scene;
    {
        le::ext::WriteView view = ctx.write();
        scene = add_shape_scene(view);
        const auto box = view.shape_bbox(scene.inputs());
        ASSERT_TRUE(box);
        EXPECT_EQ(box->ll.x, 0);
        EXPECT_EQ(box->ll.y, 0);
        EXPECT_EQ(box->ur.x, 4000);
        EXPECT_EQ(box->ur.y, 4000);
    }
    const auto one = ctx.read().shape_bbox({scene.rects[0]});
    ASSERT_TRUE(one);
    EXPECT_EQ(one->ur.x, 1000);
    EXPECT_EQ(one->ur.y, 2000);

    const auto none = ctx.read().shape_bbox({});
    ASSERT_FALSE(none);
    EXPECT_EQ(none.error(), "no shapes given");
}

TEST_F(ViewShapeOps, CreatingOpsReturnTheirIdsAndUndo)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    ShapeScene scene;
    {
        le::ext::WriteView view = ctx.write();
        scene = add_shape_scene(view);
    }
    ASSERT_TRUE(write().set_current_layout(scene.layout));
    {
        le::ext::WriteView view = ctx.write("shape ops");
        // No parent: the open Layout's free shapes.
        const auto copies = view.shape_copy(scene.inputs(), {.layer = scene.m2});
        ASSERT_TRUE(copies) << copies.error();
        ASSERT_EQ(copies->size(), 2u);
        EXPECT_EQ(view.root().get_shape(copies->front())->layer, scene.m2);

        const auto merged = view.shape_boolean({scene.rects[0]}, {scene.rects[1]}, le::BooleanOp::Or, std::nullopt, scene.layout);
        ASSERT_TRUE(merged) << merged.error();
        ASSERT_EQ(merged->size(), 1u);
        EXPECT_EQ(view.root().get_shape(merged->front())->layer, scene.m1);

        ASSERT_TRUE(view.shape_change_layer({scene.rects[0]}, {.layer = scene.m2}));
        EXPECT_EQ(view.root().get_layout_free_shapes(scene.layout).size(), 5u);
    }
    ASSERT_EQ(write().undo(), true);
    {
        const le::ext::ReadView view = ctx.read();
        EXPECT_EQ(view.root().get_layout_free_shapes(scene.layout).size(), 2u);
        EXPECT_EQ(view.root().get_shape(scene.rects[0])->layer, scene.m1);
    }
}

TEST_F(Units, ConvertAtTheTechnologysScaleRoundingToTheNearestDbu)
{
    const le::ext::Units units(1000.0);
    EXPECT_EQ(units.to_dbu(0.1), 100);
    EXPECT_EQ(units.to_dbu(-0.0016), -2);
    EXPECT_DOUBLE_EQ(units.to_um(int64_t{2500}), 2.5);
    const le::Rect rect = units.to_dbu(le::ext::RectUm{{0.5, 1.0}, {2.0, 3.25}});
    EXPECT_EQ(rect.ll.x, 500);
    EXPECT_EQ(rect.ur.y, 3250);
    const le::ext::RectUm back = units.to_um(rect);
    EXPECT_DOUBLE_EQ(back.ll.x, 0.5);
    EXPECT_DOUBLE_EQ(back.ur.y, 3.25);
}

TEST_F(Units, NeedATechnology)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    const auto units = ctx.read().units();
    ASSERT_FALSE(units);
    EXPECT_EQ(units.error(), "no Technology with a DATABASE MICRONS scale has been read yet");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.create_technology({.database_units_microns = 2000}));
        ASSERT_TRUE(view.units());
        EXPECT_DOUBLE_EQ(view.units()->dbu_per_um(), 2000.0);
    }
}

TEST_F(ShapeBuilder, BuildsAShapeInMicronsAsOneUndoStep)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    ShapeScene scene;
    {
        le::ext::WriteView view = ctx.write();
        scene = add_shape_scene(view);
    }
    le::ShapeId shape;
    {
        le::ext::WriteView view = ctx.write("build");
        const auto built = view.build_shape(le::ShapeOwner::in_layout(scene.layout))
                               .layer(scene.m2)
                               .rect(0, 0, 2, 1)
                               .rect({{3, 3}, {4, 4}})
                               .polygon({{0, 0}, {1, 0}, {0.5, 0.75}})
                               .path(0.1, {{0, 5}, {10, 5}})
                               .create();
        ASSERT_TRUE(built) << built.error();
        shape = *built;

        const le::ShapeData &data = *view.root().get_shape(shape);
        EXPECT_EQ(data.layer, scene.m2);
        EXPECT_EQ(data.owner.kind, le::ShapeOwnerKind::InLayout);
        ASSERT_EQ(data.rects.size(), 2u);
        EXPECT_EQ(data.rects[0].ur.x, 2000);
        EXPECT_EQ(data.rects[0].ur.y, 1000);
        EXPECT_EQ(data.rects[1].ll.x, 3000);
        ASSERT_EQ(data.polygons.size(), 1u);
        EXPECT_EQ(data.polygons[0].points[2].y, 750);
        ASSERT_EQ(data.paths.size(), 1u);
        EXPECT_EQ(data.paths[0].width, 100);
        EXPECT_EQ(data.paths[0].polygon.points[1].x, 10000);

        // Reading back in microns; the path reaches half its width past its ends.
        const le::ext::RectUm box = view.units()->to_um(view.shape_bbox({shape}).value());
        EXPECT_DOUBLE_EQ(box.ll.x, -0.05);
        EXPECT_DOUBLE_EQ(box.ll.y, 0.0);
        EXPECT_DOUBLE_EQ(box.ur.x, 10.05);
        EXPECT_DOUBLE_EQ(box.ur.y, 5.05);
        EXPECT_DOUBLE_EQ(view.units()->to_um(data.polygons[0])[1].x, 1.0);
    }
    ASSERT_EQ(write().undo(), true);
    EXPECT_EQ(ctx.read().root().get_shape(shape), nullptr);
}

TEST_F(ShapeBuilder, ALayerlessShapeTakesAPurpose)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        const ShapeScene scene = add_shape_scene(view);
        const auto built = view.build_shape(le::ShapeOwner::in_layout(scene.layout)).layer(scene.m1).purpose(le::ShapePurpose::DEBUG).rect(0, 0, 1, 1).create();
        ASSERT_TRUE(built) << built.error();
        EXPECT_FALSE(view.root().get_shape(*built)->layer.valid());
        EXPECT_EQ(view.root().get_shape(*built)->purpose, le::ShapePurpose::DEBUG);
    }
}

TEST_F(ShapeBuilder, ReportsTheFirstErrorAndCreatesNothing)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        const auto no_technology = view.build_shape(le::ShapeOwner{}).rect(0, 0, 1, 1).create();
        ASSERT_FALSE(no_technology);
        EXPECT_EQ(no_technology.error(), "no Technology with a DATABASE MICRONS scale has been read yet");

        const ShapeScene scene = add_shape_scene(view);
        const size_t shapes = view.root().get_shape_ids().size();
        const auto owner = le::ShapeOwner::in_layout(scene.layout);
        const auto flat = view.build_shape(owner).layer(scene.m1).polygon({{0, 0}, {1, 1}}).path(0.1, {{0, 0}}).create();
        ASSERT_FALSE(flat);
        EXPECT_EQ(flat.error(), "a polygon needs at least 3 points");
        const auto short_path = view.build_shape(owner).layer(scene.m1).path(0.1, {{0, 0}}).create();
        ASSERT_FALSE(short_path);
        EXPECT_EQ(short_path.error(), "a path needs at least 2 points");
        const auto thin_path = view.build_shape(owner).layer(scene.m1).path(0, {{0, 0}, {1, 0}}).create();
        ASSERT_FALSE(thin_path);
        EXPECT_EQ(thin_path.error(), "a path's width must be positive");
        const auto ownerless = view.build_shape(le::ShapeOwner{}).layer(scene.m1).rect(0, 0, 1, 1).create();
        ASSERT_FALSE(ownerless);
        EXPECT_EQ(ownerless.error(), "an owner is required");
        EXPECT_EQ(view.root().get_shape_ids().size(), shapes);
    }
}

TEST_F(WriteViewEdits, RemovingAShapePieceTakesItsMaskAndUndoes)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::ShapeId shape;
    {
        le::ext::WriteView view = ctx.write();
        const ShapeScene scene = add_shape_scene(view);
        le::ShapeData data{.owner = le::ShapeOwner::in_layout(scene.layout), .layer = scene.m1};
        data.rects = {le::Rect{{0, 0}, {1, 1}}, le::Rect{{2, 2}, {3, 3}}, le::Rect{{4, 4}, {5, 5}}};
        data.rect_masks = {1, 2, 3};
        shape = view.create_shape(data).value();
    }
    {
        le::ext::WriteView view = ctx.write("remove");
        ASSERT_TRUE(view.remove_shape_piece(shape, le::PieceKind::RECT, 1));
        const le::ShapeData &data = *view.root().get_shape(shape);
        ASSERT_EQ(data.rects.size(), 2u);
        EXPECT_EQ(data.rects[1].ll.x, 4);
        EXPECT_EQ(data.rect_masks, (std::vector<int>{1, 3}));

        const auto out_of_range = view.remove_shape_piece(shape, le::PieceKind::RECT, 5);
        ASSERT_FALSE(out_of_range);
        EXPECT_EQ(out_of_range.error(), "index out of range");
        EXPECT_FALSE(view.remove_shape_piece(shape, le::PieceKind::VIA, 0));
        EXPECT_FALSE(view.remove_shape_piece(le::ShapeId{}, le::PieceKind::RECT, 0));
    }
    ASSERT_EQ(write().undo(), true);
    {
        const le::ext::ReadView view = ctx.read();
        EXPECT_EQ(view.root().get_shape(shape)->rects.size(), 3u);
        EXPECT_EQ(view.root().get_shape(shape)->rect_masks, (std::vector<int>{1, 2, 3}));
    }
}

namespace
{
    // One mutation listener for the whole test binary (the registry is
    // process-wide); it records events for the session watched_session()
    // made only, and can be told to read or edit from inside the call.
    struct ListenerLog
    {
        std::vector<le::ext::MutationEvent> events; // `changes` copied into `changes`
        std::vector<std::vector<le::ChangeLogEntry>> changes;
        std::function<void(le::ext::ExtensionContext &)> respond;
        std::thread::id thread;
    };

    ListenerLog &listener_log()
    {
        static ListenerLog log;
        return log;
    }

    // Marks the session the listener watches.
    struct Watched
    {
        bool watched = false;
    };

    void record_mutation(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        ListenerLog &log = listener_log();
        if (!ctx.data<Watched>().watched)
            return;
        log.events.push_back(le::ext::MutationEvent{.everything = event.everything, .replay = event.replay});
        log.changes.emplace_back(event.changes.begin(), event.changes.end());
        log.thread = std::this_thread::get_id();
        if (log.respond)
            log.respond(ctx);
    }

    // A session the listener watches, with its log cleared.
    le::Session watched_session()
    {
        static const bool registered = []
        {
            le::ext::registry().add(le::ext::ExtensionInfo{.name = "mutation_listener_test", .version = "1"});
            le::ext::registry().add_mutation_listener(&record_mutation);
            return true;
        }();
        (void)registered;
        le::Session session;
        le::ext::ExtensionContext(session.handle(), "mutation_listener_test").data<Watched>().watched = true;
        listener_log() = ListenerLog{};
        return session;
    }

    bool has_change(const std::vector<le::ChangeLogEntry> &changes, le::ChangeKlass klass, le::ChangeOp op)
    {
        return std::ranges::any_of(changes, [&](const le::ChangeLogEntry &entry)
                                   { return entry.klass == klass && entry.op == op; });
    }
}

TEST(MutationListeners, AThrowingListenerIsLoggedAndTheEditStands)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    listener_log().respond = [](le::ext::ExtensionContext &) { throw std::runtime_error("listener broke"); };
    const le::LibraryId library = le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
    EXPECT_EQ(listener_log().events.size(), 1u);
    EXPECT_NE(library.index, UINT32_MAX);
    // The next edit still reaches it.
    listener_log().respond = nullptr;
    le::WriteView(handle).create_library({.name = "lib2"}).value_or(le::LibraryId{});
    EXPECT_EQ(listener_log().events.size(), 2u);
    EXPECT_EQ(static_cast<int>(le::ReadView(handle).root().get_library_ids().size()), 2);
}

TEST(MutationListeners, EachEditIsOneEventListingWhatChanged)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    const le::LibraryId library = le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
    ASSERT_EQ(listener_log().events.size(), 1u);
    EXPECT_FALSE(listener_log().events[0].everything);
    ASSERT_EQ(listener_log().changes[0].size(), 1u);
    EXPECT_EQ(listener_log().changes[0][0].klass, le::ChangeKlass::Library);
    EXPECT_EQ(listener_log().changes[0][0].op, le::ChangeOp::CREATE);
    EXPECT_EQ(listener_log().changes[0][0].index, library.index);
    EXPECT_EQ(listener_log().thread, std::this_thread::get_id());

    le::WriteView(handle).create_design({.library = library, .name = "top"}).value_or(le::DesignId{});
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_TRUE(has_change(listener_log().changes[1], le::ChangeKlass::Design, le::ChangeOp::CREATE));
}

TEST(MutationListeners, ViewChangesAreNotMutations)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::WriteView(handle).set_mode(le::InteractionMode::EDIT);
    le::WriteView(handle).set_viewport_size(100, 100);
    le::WriteView(handle).clear_selection();
    EXPECT_TRUE(listener_log().events.empty());
}

TEST(MutationListeners, ATypedCommandIsOneEventWhenItEnds)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::WriteView(handle).begin_command("two edits");
    const le::LibraryId library = le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
    le::WriteView(handle).create_design({.library = library, .name = "top"}).value_or(le::DesignId{});
    EXPECT_TRUE(listener_log().events.empty());
    le::WriteView(handle).end_command(1);
    ASSERT_EQ(listener_log().events.size(), 1u);
    EXPECT_EQ(listener_log().changes[0].size(), 2u);

    ASSERT_NE(le::WriteView(handle).undo(), 0);
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_TRUE(has_change(listener_log().changes[1], le::ChangeKlass::Design, le::ChangeOp::DELETE));
}

TEST(MutationListeners, AFileReadReportsEverything)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    ASSERT_TRUE(le::WriteView(handle).read_lef((std::string(API_TEST_FIXTURES_DIR) + "/testcell.lef"), "testcell").has_value());
    ASSERT_FALSE(listener_log().events.empty());
    EXPECT_TRUE(listener_log().events.back().everything);
    EXPECT_TRUE(listener_log().changes.back().empty());
}

TEST(MutationListeners, AWriteViewIsOneEvent)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::ext::ExtensionContext ctx(handle, "mutation_listener_test");
    {
        le::ext::WriteView view = ctx.write("abstract");
        add_abstract(view);
        EXPECT_TRUE(listener_log().events.empty()) << "not while the view is open";
    }
    ASSERT_EQ(listener_log().events.size(), 1u);
    EXPECT_TRUE(has_change(listener_log().changes[0], le::ChangeKlass::Abstract, le::ChangeOp::CREATE));
}

TEST(MutationListeners, AListenerCanReadAndEditButIsNotToldOfItsOwnEdits)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    listener_log().respond = [](le::ext::ExtensionContext &ctx)
    {
        const std::size_t libraries = ctx.read().root().get_library_ids().size();
        if (libraries == 1) // the edit below would loop if it were reported back
            ctx.write("derived").create_library({.name = "derived"});
    };
    const auto outcome = within_timeout([handle = handle]
                                        {
                                            le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
                                            return static_cast<int>(le::ReadView(handle).root().get_library_ids().size()); });
    ASSERT_TRUE(outcome.has_value()) << "deadlocked";
    EXPECT_EQ(*outcome, 2);
    EXPECT_EQ(listener_log().events.size(), 1u);

    listener_log().respond = nullptr;
    le::WriteView(handle).create_library({.name = "later"}).value_or(le::LibraryId{});
    ASSERT_EQ(listener_log().events.size(), 2u);
    ASSERT_EQ(listener_log().changes[1].size(), 1u) << "not the listener's earlier edit either";
}

namespace
{
    std::vector<std::string> library_names(LeHandle *handle)
    {
        const le::ReadView view(handle);
        std::vector<std::string> names;
        for (const le::LibraryId id : view.root().get_library_ids())
            names.push_back(view.root().get_library(id)->name);
        std::ranges::sort(names);
        return names;
    }

    // Creates library "derived" for every ordinary (not replayed) event.
    void derive_a_library(le::ext::ExtensionContext &ctx)
    {
        if (listener_log().events.back().replay)
            return;
        ctx.write().create_library({.name = "derived"});
    }
}

TEST(MutationListeners, AListenersEditsAreUndoneAndRedoneWithTheChangeThatTriggeredThem)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::ext::ExtensionContext ctx(handle, "mutation_listener_test");
    listener_log().respond = &derive_a_library;
    ctx.write("make lib").create_library({.name = "lib"});
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"derived", "lib"}));

    ASSERT_EQ(le::WriteView(handle).undo(), true);
    EXPECT_TRUE(library_names(handle).empty()) << "one undo reverts both";
    EXPECT_FALSE(le::WriteView(handle).undo().value_or(true));
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_TRUE(listener_log().events[1].replay);

    ASSERT_EQ(le::WriteView(handle).redo(), true);
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"derived", "lib"})) << "replayed, not derived again";
    ASSERT_EQ(listener_log().events.size(), 3u);
    EXPECT_TRUE(listener_log().events[2].replay);
    EXPECT_FALSE(le::WriteView(handle).redo().value_or(true));
}

TEST(MutationListeners, ATypedCommandsListenerEditsJoinItsStep)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    listener_log().respond = &derive_a_library;
    le::WriteView(handle).begin_command("create_library -name lib");
    le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
    le::WriteView(handle).end_command(1);
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"derived", "lib"}));
    EXPECT_EQ(le::ReadView(handle).command_history_size(), 1u) << "not recalled twice";

    ASSERT_EQ(le::WriteView(handle).undo(), true);
    EXPECT_TRUE(library_names(handle).empty());
}

TEST(MutationListeners, AListenersFailedWriteRollsBackOnlyItsOwnEdits)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::ext::ExtensionContext ctx(handle, "mutation_listener_test");
    listener_log().respond = [](le::ext::ExtensionContext &ctx)
    {
        le::ext::WriteView view = ctx.write("derive");
        view.create_library({.name = "derived"});
        view.fail();
    };
    ctx.write("make lib").create_library({.name = "lib"});
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"lib"}));
    ASSERT_EQ(le::WriteView(handle).undo(), true);
    EXPECT_TRUE(library_names(handle).empty());
}

TEST(MutationListeners, AnUnrecordedChangeDoesNotReopenAnEarlierStep)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::ext::ExtensionContext ctx(handle, "mutation_listener_test");
    ctx.write("make a").create_library({.name = "a"});
    listener_log().respond = &derive_a_library;
    le::WriteView(handle).create_library({.name = "b"}).value_or(le::LibraryId{}); // no step open
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"a", "b", "derived"}));
    ASSERT_EQ(le::WriteView(handle).undo(), true);
    EXPECT_EQ(library_names(handle), (std::vector<std::string>{"b", "derived"}));
}

TEST(MutationListeners, AnUndoAndAnEditInOneCommandAreSeparateCalls)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    le::ext::ExtensionContext ctx(handle, "mutation_listener_test");
    ctx.write("make a").create_library({.name = "a"});
    listener_log() = ListenerLog{};
    le::WriteView(handle).begin_command("undo; create_library -name c");
    ASSERT_EQ(le::WriteView(handle).undo(), true);
    le::WriteView(handle).create_library({.name = "c"}).value_or(le::LibraryId{});
    le::WriteView(handle).end_command(1);
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_TRUE(listener_log().events[0].replay);
    EXPECT_TRUE(has_change(listener_log().changes[0], le::ChangeKlass::Library, le::ChangeOp::DELETE));
    EXPECT_FALSE(listener_log().events[1].replay);
    EXPECT_TRUE(has_change(listener_log().changes[1], le::ChangeKlass::Library, le::ChangeOp::CREATE));
}

TEST(MutationListeners, AnotherThreadsEditDuringACallComesInTheNextCall)
{
    le::Session session = watched_session();
    LeHandle *handle = session.handle();
    listener_log().respond = [handle = handle](le::ext::ExtensionContext &)
    {
        listener_log().respond = nullptr;
        std::thread([handle = handle] { le::WriteView(handle).create_library({.name = "from_another_thread"}).value_or(le::LibraryId{}); }).join();
    };
    const auto outcome = within_timeout([handle = handle]
                                        {
                                            le::WriteView(handle).create_library({.name = "lib"}).value_or(le::LibraryId{});
                                            return listener_log().events.size(); });
    ASSERT_TRUE(outcome.has_value()) << "deadlocked";
    ASSERT_EQ(*outcome, 2u);
    ASSERT_EQ(listener_log().changes[1].size(), 1u);
    EXPECT_EQ(listener_log().changes[1][0].klass, le::ChangeKlass::Library);
}

namespace
{
    // The names of a session's Libraries as its listener keeps them, brought
    // up to date by the changes alone.
    struct LibrariesKept
    {
        std::map<uint32_t, std::string> by_index;
        int calls = 0;
    };

    void keep_libraries(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        const le::ext::ReadView view = ctx.read();
        ctx.with_data<LibrariesKept>(
            [&](LibrariesKept &kept)
            {
                ++kept.calls;
                if (event.everything)
                {
                    kept.by_index.clear();
                    for (const le::LibraryId id : view.root().get_library_ids())
                        kept.by_index[id.index] = view.root().get_library(id)->name;
                    return;
                }
                for (const le::ChangeLogEntry &change : event.changes)
                    if (change.klass == le::ChangeKlass::Library)
                    {
                        const le::LibraryData *library = view.root().get_library({change.index, change.generation});
                        if (library)
                            kept.by_index[change.index] = library->name;
                        else
                            kept.by_index.erase(change.index);
                    }
            });
    }

    class WaitingEdits : public ::testing::Test
    {
    protected:
        WaitingEdits() : session(watched_session()), handle(session.handle()), ctx(handle, "waiting_edits_test")
        {
            static const bool registered = []
            {
                le::ext::registry().add(le::ext::ExtensionInfo{.name = "waiting_edits_test", .version = "1"});
                le::ext::registry().add_mutation_listener(&keep_libraries);
                return true;
            }();
            (void)registered;
        }

        le::LibraryId create(const std::string &name) { return le::WriteView(handle).create_library({.name = name}).value(); }

        // What the listener keeps, as an extension reads it: with a view
        // open.
        std::vector<std::string> kept()
        {
            const le::ext::ReadView view = ctx.read();
            return kept_now();
        }
        std::vector<std::string> kept_now()
        {
            return ctx.with_data<LibrariesKept>(
                [](const LibrariesKept &kept)
                {
                    std::vector<std::string> names;
                    for (const auto &[index, name] : kept.by_index)
                        names.push_back(name);
                    std::ranges::sort(names);
                    return names;
                });
        }
        int calls()
        {
            return ctx.with_data<LibrariesKept>([](const LibrariesKept &kept) { return kept.calls; });
        }

        le::Session session;
        LeHandle *handle;
        le::ext::ExtensionContext ctx;
    };

    using Names = std::vector<std::string>;
}

TEST_F(WaitingEdits, ReachListenersBeforeAReadInTheSameCommand)
{
    le::WriteView(handle).begin_command("line");
    const le::LibraryId a = create("a");
    EXPECT_EQ(kept(), (Names{"a"}));
    ASSERT_TRUE(le::WriteView(handle).update_library(a, {.name = "b"}).has_value());
    EXPECT_EQ(kept(), (Names{"b"}));
    ASSERT_TRUE(le::WriteView(handle).delete_library(a).has_value());
    EXPECT_EQ(kept(), Names{});
    const int before = calls();
    EXPECT_EQ(kept(), Names{});
    le::WriteView(handle).end_command(true);
    EXPECT_EQ(calls(), before) << "told twice, or of nothing";
}

TEST_F(WaitingEdits, ReachListenersBeforeEachWayToOpenAView)
{
    le::ext::Transaction step = ctx.transaction("step");
    create("a");
    {
        const le::ext::WriteView view = ctx.write();
        EXPECT_EQ(kept_now(), (Names{"a"}));
    }
    create("b");
    {
        const le::ext::WriteView view = ctx.write("labelled");
        EXPECT_EQ(kept_now(), (Names{"a", "b"}));
    }
    create("c");
    ctx.current_layout();
    EXPECT_EQ(kept_now(), (Names{"a", "b", "c"}));
    create("d");
    {
        const le::ReadView view = session.read();
        EXPECT_EQ(kept_now(), (Names{"a", "b", "c", "d"}));
    }
    create("e");
    const le::ext::Transaction inner = ctx.transaction("inner");
    EXPECT_EQ(kept_now(), (Names{"a", "b", "c", "d", "e"}));
}

TEST_F(WaitingEdits, AFileReadAndAnUndoInTheSameCommandAreSeenToo)
{
    create("a");
    le::WriteView(handle).begin_command("line");
    ASSERT_TRUE(le::WriteView(handle).read_lef((std::string(API_TEST_FIXTURES_DIR) + "/testcell.lef"), "testcell").has_value());
    EXPECT_EQ(kept(), library_names(handle));
    EXPECT_EQ(kept().size(), 2u);
    le::WriteView(handle).end_command(true);
    ctx.write("make c").create_library({.name = "c"});

    le::WriteView(handle).begin_command("undo; redo");
    ASSERT_EQ(le::WriteView(handle).undo(), true);
    listener_log() = ListenerLog{};
    EXPECT_EQ(kept(), library_names(handle));
    le::WriteView(handle).redo().value();
    EXPECT_EQ(kept(), library_names(handle));
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_TRUE(listener_log().events[0].replay);
    EXPECT_TRUE(listener_log().events[1].replay);
    le::WriteView(handle).end_command(true);
}

TEST_F(WaitingEdits, ADatabaseReadInTheSameCommandIsSeenToo)
{
    const std::string path = le::test::scratch_path("waiting_edits.led");
    {
        le::Session saved;
        saved.write().create_library({.name = "saved"}).value();
        ASSERT_TRUE(saved.write().write_db(path).has_value());
    }
    le::WriteView(handle).begin_command("line");
    EXPECT_EQ(kept(), Names{});
    ASSERT_TRUE(le::WriteView(handle).read_db(path).has_value());
    EXPECT_EQ(kept(), (Names{"saved"}));
    create("later");
    EXPECT_EQ(kept(), (Names{"later", "saved"}));
    le::WriteView(handle).end_command(true);
    EXPECT_EQ(kept(), (Names{"later", "saved"}));
}

TEST_F(WaitingEdits, AListenersEditsMidCommandJoinItsOneUndoStep)
{
    listener_log().respond = &derive_a_library;
    le::WriteView(handle).begin_command("line");
    create("a");
    ctx.read();
    listener_log().respond = nullptr;
    EXPECT_EQ(library_names(handle), (Names{"a", "derived"}));
    create("b");
    le::WriteView(handle).end_command(true);
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_EQ(listener_log().changes[1].size(), 1u) << "b alone: not a again, nor the listener's own edit";

    ASSERT_EQ(le::WriteView(handle).undo(), true);
    EXPECT_TRUE(library_names(handle).empty());
    EXPECT_FALSE(le::ReadView(handle).can_undo());
    ASSERT_EQ(le::WriteView(handle).redo(), true);
    EXPECT_EQ(library_names(handle), (Names{"a", "b", "derived"}));
}

TEST_F(WaitingEdits, ARollbackTakesTheListenersEditsWithItAndIsAReplay)
{
    listener_log().respond = &derive_a_library;
    {
        le::ext::Transaction step = ctx.transaction("fails");
        create("a");
        EXPECT_EQ(ctx.read().root().get_library_ids().size(), 2u);
        create("b");
        step.fail();
    }
    EXPECT_TRUE(library_names(handle).empty()) << "nothing derived from an edit that was undone";
    EXPECT_EQ(kept(), Names{});
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_FALSE(listener_log().events[0].replay);
    EXPECT_TRUE(listener_log().events[1].replay);
    EXPECT_FALSE(le::ReadView(handle).can_undo());
}

TEST_F(WaitingEdits, AnUndeliveredRollbackIsOneReplay)
{
    listener_log().respond = &derive_a_library;
    le::WriteView(handle).begin_command("line");
    create("kept");
    {
        le::WriteView view(handle);
        const le::editing::StepScope scope = view.begin_command_scope("fails");
        view.create_library({.name = "gone"}).value();
        view.end_command_scope(scope, /*succeeded=*/false);
    }
    le::WriteView(handle).end_command(true);
    ASSERT_EQ(listener_log().events.size(), 2u);
    EXPECT_FALSE(listener_log().events[0].replay);
    EXPECT_EQ(listener_log().changes[0].size(), 1u);
    EXPECT_TRUE(listener_log().events[1].replay);
    EXPECT_EQ(library_names(handle), (Names{"derived", "kept"}));
    EXPECT_EQ(kept(), (Names{"kept"})) << "a listener isn't told of another's edits";
}

TEST_F(WaitingEdits, AFailedTransactionKeepsWhatListenersDidForEarlierEdits)
{
    listener_log().respond = &derive_a_library;
    le::WriteView(handle).begin_command("line");
    create("a");
    {
        le::ext::Transaction step = ctx.transaction("fails");
        listener_log().respond = nullptr;
        ctx.read();
        create("b");
        step.fail();
    }
    le::WriteView(handle).end_command(true);
    EXPECT_EQ(library_names(handle), (Names{"a", "derived"}));
}

TEST_F(WaitingEdits, AnotherThreadsReadLeavesThemForTheCommand)
{
    le::WriteView(handle).begin_command("line");
    create("a");
    const auto outcome = within_timeout([&]
                                        { ctx.read(); return calls(); });
    ASSERT_TRUE(outcome.has_value()) << "deadlocked";
    EXPECT_EQ(*outcome, 0);
    EXPECT_EQ(kept(), (Names{"a"}));
    EXPECT_EQ(listener_log().thread, std::this_thread::get_id());
    le::WriteView(handle).end_command(true);
}

TEST_F(WaitingEdits, AReadWaitsForListenersAnotherThreadIsCalling)
{
    std::promise<void> called;
    std::atomic<bool> returned{false};
    listener_log().respond = [&](le::ext::ExtensionContext &)
    {
        listener_log().respond = nullptr;
        called.set_value();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        returned = true;
    };
    std::thread other([&] { create("other"); });
    called.get_future().wait();
    le::WriteView(handle).begin_command("line");
    create("a");
    EXPECT_EQ(kept(), (Names{"a", "other"}));
    EXPECT_TRUE(returned);
    le::WriteView(handle).end_command(true);
    other.join();
}

namespace
{
    // Extension A's state, which its listener keeps and extension B reads.
    struct LibrariesSeen
    {
        int count = 0;
    };

    void count_libraries(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        const auto created = std::ranges::count_if(event.changes, [](const le::ChangeLogEntry &entry)
                                                   { return entry.klass == le::ChangeKlass::Library && entry.op == le::ChangeOp::CREATE; });
        ctx.with_data<LibrariesSeen>([&](LibrariesSeen &seen) { seen.count += static_cast<int>(created); });
    }

    void register_other_test_extensions()
    {
        static const bool registered = []
        {
            le::ext::registry().add(le::ext::ExtensionInfo{.name = "other_test_a", .version = "1"});
            le::ext::registry().add_mutation_listener(&count_libraries);
            le::ext::registry().add(le::ext::ExtensionInfo{.name = "other_test_b", .version = "1"});
            return true;
        }();
        (void)registered;
    }
}

TEST(ExtensionContextOther, ReachesAnotherExtensionsStateOnTheSameSession)
{
    register_other_test_extensions();
    le::Session session;
    le::Session elsewhere;
    le::WriteView(session.handle()).create_library({.name = "lib"}).value_or(le::LibraryId{});
    le::WriteView(session.handle()).create_library({.name = "lib2"}).value_or(le::LibraryId{});

    le::ext::ExtensionContext b(session.handle(), "other_test_b");
    auto a = b.other("other_test_a");
    ASSERT_TRUE(a.has_value()) << a.error();
    EXPECT_EQ(a->with_data<LibrariesSeen>([](LibrariesSeen &seen) { return seen.count; }), 2);
    // B's own state of the same type is separate, and so is another session's.
    EXPECT_EQ(b.data<LibrariesSeen>().count, 0);
    EXPECT_EQ(le::ext::ExtensionContext(elsewhere.handle(), "other_test_b").other("other_test_a")->data<LibrariesSeen>().count, 0);
}

TEST(ExtensionContextOther, RefusesAnExtensionThatIsNotBuiltIn)
{
    register_other_test_extensions();
    le::Session session;
    const auto missing = le::ext::ExtensionContext(session.handle(), "other_test_b").other("no_such_ext");
    ASSERT_FALSE(missing.has_value());
    EXPECT_NE(missing.error().find("no_such_ext"), std::string::npos);
}

namespace
{
    struct SharedCounter
    {
        int value = 0; // deliberately not atomic: with_data is the only guard
    };
}

TEST_F(ExtensionData, WithDataSerializesEveryThreadUsingTheSameState)
{
    constexpr int kThreads = 4;
    constexpr int kIncrements = 20000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([handle = handle]
                             {
            le::ext::ExtensionContext ctx(handle, "data_test");
            for (int i = 0; i < kIncrements; ++i)
                ctx.with_data<SharedCounter>([](SharedCounter &counter) { ++counter.value; }); });
    for (std::thread &thread : threads)
        thread.join();
    le::ext::ExtensionContext ctx(handle, "data_test");
    EXPECT_EQ(ctx.with_data<SharedCounter>([](const SharedCounter &counter) { return counter.value; }), kThreads * kIncrements);
    // data<T>() is the same object.
    EXPECT_EQ(ctx.data<SharedCounter>().value, kThreads * kIncrements);
}

TEST_F(ExtensionData, WithDataBlocksAnotherThreadUntilTheFirstReturns)
{
    std::promise<void> inside, release;
    std::shared_future<void> released = release.get_future().share();
    std::thread holder([&]
                       {
        le::ext::ExtensionContext ctx(handle, "data_test");
        ctx.with_data<SharedCounter>([&](SharedCounter &counter) {
            inside.set_value();
            released.wait();
            counter.value = 1;
        }); });
    inside.get_future().wait();

    std::atomic<bool> second_entered = false;
    std::thread second([&]
                       {
        le::ext::ExtensionContext ctx(handle, "data_test");
        ctx.with_data<SharedCounter>([&](SharedCounter &counter) {
            second_entered = true;
            EXPECT_EQ(counter.value, 1); // ran after the holder's write
        }); });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_FALSE(second_entered.load());
    release.set_value();
    holder.join();
    second.join();
    EXPECT_TRUE(second_entered.load());

    // Another extension's state of the same type is a separate slot.
    le::ext::ExtensionContext other(handle, "other_ext");
    EXPECT_EQ(other.with_data<SharedCounter>([](const SharedCounter &counter) { return counter.value; }), 0);
}

namespace
{
    std::string fixture(const char *name) { return std::string(API_TEST_FIXTURES_DIR) + "/" + name; }
}

TEST_F(SessionSelection, IsTheSessionsSelection)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    ShapeScene scene;
    {
        le::ext::WriteView view = ctx.write();
        scene = add_shape_scene(view);
        ASSERT_TRUE(view.select(scene.rects[0]));
        ASSERT_EQ(view.selection().size(), 1u);
        const auto &piece = std::get<le::ShapePiece>(view.selection()[0]);
        EXPECT_EQ(piece.shape_id, scene.rects[0]);
        EXPECT_EQ(piece.piece_kind, le::PieceKind::RECT);
    }
    ASSERT_EQ(selection_count(), 1);
    EXPECT_EQ(selected(0), le::ObjectId{scene.rects[0]});

    // A selection made outside the extension is the same one.
    ASSERT_TRUE(select(scene.rects[1]));
    const uint64_t version = read().selection_version();
    {
        const le::ext::ReadView view = ctx.read();
        ASSERT_EQ(view.selection().size(), 2u);
        EXPECT_EQ(std::get<le::ShapePiece>(view.selection()[1]).shape_id, scene.rects[1]);
        EXPECT_EQ(view.selection_version(), version);
    }
    {
        le::ext::WriteView view = ctx.write();
        view.deselect(le::ShapePiece{.shape_id = scene.rects[0]});
        ASSERT_EQ(view.selection().size(), 1u);
        view.clear_selection();
        EXPECT_TRUE(view.selection().empty());
    }
    EXPECT_EQ(selection_count(), 0);
}

TEST_F(SessionSelection, ErrorsComeBackAsValues)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::ext::WriteView view = ctx.write();
    const ShapeScene scene = add_shape_scene(view);

    const auto unknown = view.select(le::PlacementId{.index = 99, .generation = 0});
    ASSERT_FALSE(unknown);
    EXPECT_EQ(unknown.error(), "no such Placement");

    const le::ShapeId empty = view.create_shape({.owner = le::ShapeOwner::in_layout(scene.layout), .layer = scene.m1}).value();
    const auto nothing = view.select(empty);
    ASSERT_FALSE(nothing);
    EXPECT_EQ(nothing.error(), "Shape has no geometry to select");

    const auto past_end = view.select_entry(le::ShapePiece{.shape_id = scene.rects[0], .piece_index = 1});
    ASSERT_FALSE(past_end);
    EXPECT_EQ(past_end.error(), "no piece 1 of that kind - it has 1");

    ASSERT_TRUE(view.select_entry(le::ShapePiece{.shape_id = scene.rects[0]}));
    EXPECT_EQ(view.selection().size(), 1u);
}

// Selection, the view and rulers are session state: changing them through a
// labelled view records no undo step and leaves the database saved.
TEST_F(SessionSelection, IsNotADatabaseEdit)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    ShapeScene scene;
    {
        le::ext::WriteView view = ctx.write();
        scene = add_shape_scene(view);
    }
    const std::string path = le::test::scratch_path("session_state.led");
    ASSERT_TRUE(write().write_db(path));
    ASSERT_FALSE(read().has_unsaved_database());
    {
        le::ext::WriteView view = ctx.write("session state");
        ASSERT_TRUE(view.select(scene.rects[0]));
        ASSERT_TRUE(view.add_ruler(std::vector<le::Point>{{0, 0}, {100, 0}}));
        view.set_view_flip(le::ViewFlip::VERTICAL);
    }
    EXPECT_EQ(read().has_unsaved_database(), 0);
    EXPECT_EQ(write().undo(), false) << "nothing to undo";
    EXPECT_EQ(selection_count(), 1);
}

// An extension's view changes match the same changes made one call at a
// time on another session.
TEST(SessionView, MatchesSeparateCalls)
{
    le::test::SessionHelpers c_handle;
    le::test::SessionHelpers session;
    for (le::test::SessionHelpers *h : {&c_handle, &session})
    {
        add_layout(*h);
        h->write().set_viewport_size(800, 600);
    }
    const le::DesignId design = c_handle.library_design_at(0, 0).id;

    ASSERT_TRUE(c_handle.open_layout(design));
    c_handle.fit_rect(0, 0, 4000, 2000, 10); // no Technology: microns are dbu
    c_handle.write().zoom(0.5, 100, 100);
    c_handle.write().pan(0.25, -0.5);
    c_handle.write().set_view_flip(le::ViewFlip::HORIZONTAL);

    le::ext::ExtensionContext ctx(session.handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.open_layout(design));
        view.fit_rect(le::Rect{{0, 0}, {4000, 2000}}, 10);
        view.zoom(0.5, 100, 100);
        view.pan(0.25, -0.5);
        view.set_view_flip(le::ViewFlip::HORIZONTAL);
    }
    const le::ViewState state = ctx.read().view();
    EXPECT_EQ(state.layout, c_handle.read().current_layout());
    EXPECT_FALSE(state.abstract.valid());
    EXPECT_EQ(ctx.current_layout(), state.layout) << "Tcl's current Layout moves with the view";
    EXPECT_EQ(state.flip, le::ViewFlip::HORIZONTAL);
    EXPECT_EQ(state.width_px, 800);
    EXPECT_EQ(state.height_px, 600);
    const le::ext::ExtensionContext c_ctx(c_handle.handle, "test_ext");
    const le::ViewState c_state = c_ctx.read().view();
    EXPECT_DOUBLE_EQ(state.scale, c_state.scale);
    EXPECT_EQ(state.visible_area.ll.x, c_state.visible_area.ll.x);
    EXPECT_EQ(state.visible_area.ll.y, c_state.visible_area.ll.y);
    EXPECT_EQ(state.visible_area.ur.x, c_state.visible_area.ur.x);
    EXPECT_EQ(state.visible_area.ur.y, c_state.visible_area.ur.y);
    EXPECT_EQ(state.visible_area.ur.x, state.visible_area.ll.x + static_cast<int64_t>(800 / state.scale));

    {
        le::ext::WriteView view = ctx.write();
        const auto unknown = view.open_abstract(le::DesignId{.index = 42, .generation = 0});
        ASSERT_FALSE(unknown);
        EXPECT_EQ(unknown.error(), "unknown Design");
        EXPECT_EQ(view.view().layout, state.layout) << "a failed open changes nothing";

        view.fit_view(0);
    }
    c_handle.write().fit_view(0);
    EXPECT_DOUBLE_EQ(ctx.read().view().scale, c_ctx.read().view().scale);
}

TEST_F(SessionRulers, AddedRulersAreTheSessionsRulers)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.create_technology({.database_units_microns = 1000}));
        const std::vector<le::Point> one{{0, 0}};
        const auto too_short = view.add_ruler(one);
        ASSERT_FALSE(too_short);
        EXPECT_EQ(too_short.error(), "a ruler needs at least 2 points");
        ASSERT_TRUE(view.add_ruler(std::vector<le::Point>{{0, 0}, {1500, 0}, {1500, 2000}}));
        ASSERT_EQ(view.rulers().size(), 1u);
        EXPECT_TRUE(view.rulers()[0].finished);
    }
    ASSERT_EQ(static_cast<int>(read().rulers().size()), 1);
    ASSERT_EQ(ruler_point_count(0), 3);
    EXPECT_DOUBLE_EQ(ruler_point_at(0, 1).x, 1.5);
    EXPECT_DOUBLE_EQ(ruler_point_at(0, 2).y, 2.0);

    {
        le::ext::WriteView view = ctx.write();
        view.clear_rulers();
    }
    EXPECT_EQ(static_cast<int>(read().rulers().size()), 0);
}

// A ruler being drawn stays the one clicks append to.
TEST_F(SessionRulers, AnAddedRulerGoesAheadOfTheOneBeingDrawn)
{
    add_layout(*this);
    write().set_viewport_size(200, 200);
    write().set_mode(le::InteractionMode::RULER);
    write().set_mouse_position(100, 100);
    write().mouse_down(100, 100);
    write().mouse_up(100, 100);
    ASSERT_EQ(static_cast<int>(read().rulers().size()), 1);

    le::ext::ExtensionContext ctx(handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.add_ruler(std::vector<le::Point>{{0, 0}, {10, 0}}));
        ASSERT_EQ(view.rulers().size(), 2u);
        EXPECT_TRUE(view.rulers()[0].finished);
        EXPECT_FALSE(view.rulers()[1].finished);
        view.finish_ruler();
        EXPECT_TRUE(view.rulers()[1].finished);
    }
}

TEST_F(SessionFiles, ReadsMatchSeparateReadsAndUndo)
{
    le::test::SessionHelpers c_handle;
    ASSERT_TRUE(c_handle.read_lef(fixture("testcell.lef"), "cells"));
    ASSERT_TRUE(c_handle.read_def(fixture("testcell.def"), "top"));

    le::test::SessionHelpers session;
    le::ext::ExtensionContext ctx(session.handle, "test_ext");
    {
        le::ext::WriteView view = ctx.write("read");
        const auto lef = view.read_lef(fixture("testcell.lef"), "cells");
        ASSERT_TRUE(lef) << lef.error();
        const auto def = view.read_def(fixture("testcell.def"), "top");
        ASSERT_TRUE(def) << def.error();
        EXPECT_TRUE(view.current_technology().valid());
    }
    EXPECT_EQ(session.design_count(), c_handle.design_count());
    EXPECT_EQ(session.read().layer_rows().size(), c_handle.read().layer_rows().size());
    EXPECT_GT(session.design_count(), 0u);

    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(session.design_count(), 0u) << "both reads were one undo step";
}

TEST_F(SessionFiles, ErrorsComeBackAsValues)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    le::ext::WriteView view = ctx.write();

    const auto missing = view.read_lef("/no/such/file.lef", "cells");
    ASSERT_FALSE(missing);
    EXPECT_NE(missing.error().find("/no/such/file.lef"), std::string::npos) << missing.error();

    const auto no_library = view.read_lef(fixture("testcell.lef"), "");
    ASSERT_FALSE(no_library);
    EXPECT_EQ(no_library.error(), "a library name is required");

    const auto no_layout = view.write_def(le::test::scratch_path("none.def"));
    ASSERT_FALSE(no_layout);
    EXPECT_EQ(no_layout.error(), "no Layout given and no current Layout set");

    ASSERT_TRUE(view.read_lef(fixture("testcell.lef"), "cells"));
    const auto not_empty = view.read_db(le::test::scratch_path("none.led"));
    ASSERT_FALSE(not_empty);
    EXPECT_EQ(not_empty.error(), "the database already has data in it - read_db only loads into an empty session");
}

TEST_F(SessionFiles, WritesRoundTrip)
{
    le::ext::ExtensionContext ctx(handle, "test_ext");
    const std::string lef = le::test::scratch_path("written.lef");
    const std::string db = le::test::scratch_path("written.led");
    {
        le::ext::WriteView view = ctx.write();
        ASSERT_TRUE(view.read_lef(fixture("testcell.lef"), "cells"));
        const le::LibraryId library = view.root().get_library_by_name("cells");
        ASSERT_TRUE(library.valid());
        const auto written = view.write_lef(lef, {}, library, le::LefLayerWriteMode::INCLUDE_WITH_ABSTRACT);
        ASSERT_TRUE(written) << written.error();
        const auto saved = view.write_db(db);
        ASSERT_TRUE(saved) << saved.error();
    }
    EXPECT_EQ(read().has_unsaved_database(), 0);
    EXPECT_EQ(read().db_path(), db);

    le::test::SessionHelpers reread;
    le::ext::ExtensionContext reread_ctx(reread.handle, "test_ext");
    {
        le::ext::WriteView view = reread_ctx.write();
        const auto loaded = view.read_db(db);
        ASSERT_TRUE(loaded) << loaded.error();
    }
    EXPECT_EQ(static_cast<int>(reread.design_count()), static_cast<int>(design_count()));

    le::test::SessionHelpers from_lef;
    ASSERT_TRUE(from_lef.read_lef(lef.c_str(), "cells"));
    EXPECT_EQ(static_cast<int>(from_lef.design_count()), static_cast<int>(design_count()));
}

namespace
{
    // An extension computing `computed_test_name_length` on Library, a
    // core class: the length of its name, and no value for one named "none".
    bool register_computed_test()
    {
        static const bool registered = []
        {
            le::ext::registry().add(le::ext::ExtensionInfo{.name = "computed_test", .version = "1", .prefix = "ComputedTest"});
            return le::ext::registry().add_property<le::LibraryId>(
                {.name = "computed_test_name_length", .description = "Its name's length"},
                [](const le::ext::ReadView &view, le::LibraryId id) -> le::ext::ComputedValue
                {
                    const std::string &name = view.root().get_library(id)->name;
                    if (name == "none")
                        return std::monostate{};
                    return static_cast<int64_t>(name.size());
                }) &&
                   le::ext::registry().add_property<le::LibraryId>(
                       {.name = "computed_test_named_none", .description = "Whether its name is none"},
                       [](const le::ext::ReadView &view, le::LibraryId id) -> le::ext::ComputedValue
                       { return view.root().get_library(id)->name == "none"; });
        }();
        return registered;
    }
}

TEST(ComputedProperties, AreReadFilteredAndOmittedWithoutAValue)
{
    ASSERT_TRUE(register_computed_test());
    le::Session session;
    le::LibraryId longer;
    le::LibraryId none;
    {
        le::WriteView view = session.write();
        ASSERT_TRUE(view.create_library({.name = "ab"}));
        longer = view.create_library({.name = "abcdef"}).value();
        none = view.create_library({.name = "none"}).value();
    }
    const le::ReadView view = session.read();
    const auto length = view.property(longer, ".computed_test_name_length");
    ASSERT_TRUE(length.has_value()) << length.error();
    ASSERT_TRUE(length->has_value());
    EXPECT_EQ((*length)->int_value, 6);
    const auto missing = view.property(none, ".computed_test_name_length");
    ASSERT_TRUE(missing.has_value()) << missing.error();
    EXPECT_FALSE(missing->has_value());

    const auto has_row = [](const std::vector<le::PropertyValue> &properties)
    { return std::ranges::any_of(properties, [](const le::PropertyValue &row) { return row.name == "computed_test_name_length"; }); };
    EXPECT_TRUE(has_row(view.properties(longer)));
    EXPECT_FALSE(has_row(view.properties(none)));

    const auto found = view.get_libraries({.filter = ".computed_test_name_length > 2 && .name =~ a*"});
    ASSERT_TRUE(found.has_value()) << found.error();
    EXPECT_EQ(*found, std::vector<le::LibraryId>{longer});

    const auto flag = view.property(none, ".computed_test_named_none");
    ASSERT_TRUE(flag.has_value() && flag->has_value());
    EXPECT_EQ((*flag)->type, le::PropertyValue::Type::BOOL);
    EXPECT_EQ(le::format_property_text(**flag), "true");
    for (const char *filter : {".computed_test_named_none == true", ".computed_test_named_none == 1", ".computed_test_named_none != false"})
        EXPECT_EQ(view.get_libraries({.filter = filter}).value(), std::vector<le::LibraryId>{none}) << filter;

    const auto after_a_hop = view.get_designs({.filter = ".library.computed_test_name_length > 2"});
    EXPECT_FALSE(after_a_hop.has_value()) << "a computed property is read from the object itself, not after a hop";
}

namespace
{
    // The libraries computed_state_test's mutation listener saw created, in
    // order; `computed_state_test_order` on Library is the place in it.
    struct CreationOrder
    {
        std::vector<le::LibraryId> libraries;
    };

    void record_creation_order(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        ctx.with_data<CreationOrder>(
            [&](CreationOrder &order)
            {
                for (const le::ChangeLogEntry &entry : event.changes)
                    if (entry.klass == le::ChangeKlass::Library && entry.op == le::ChangeOp::CREATE)
                        order.libraries.push_back({entry.index, entry.generation});
            });
    }

    bool register_computed_state_test()
    {
        static const bool registered = []
        {
            le::ext::Registry &registry = le::ext::registry();
            registry.add(le::ext::ExtensionInfo{.name = "computed_state_test", .version = "1", .prefix = "ComputedStateTest"});
            registry.add_mutation_listener(&record_creation_order);
            return registry.add_property<le::LibraryId>(
                {.name = "computed_state_test_order", .description = "Its place among the libraries created"},
                [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::LibraryId id) -> le::ext::ComputedValue
                {
                    return ctx.with_data<CreationOrder>(
                        [&](const CreationOrder &order) -> le::ext::ComputedValue
                        {
                            const auto found = std::ranges::find(order.libraries, id);
                            if (found == order.libraries.end())
                                return std::monostate{};
                            return static_cast<int64_t>(found - order.libraries.begin()) + 1;
                        });
                });
        }();
        return registered;
    }
}

TEST(ComputedProperties, ReadTheirExtensionsStateOnTheSessionBeingRead)
{
    ASSERT_TRUE(register_computed_state_test());
    // The property belongs to the extension that added it, whichever was
    // registered last.
    ASSERT_TRUE(register_computed_test());
    const auto add_library = [](le::Session &session, const char *name)
    { return session.write().create_library({.name = name}).value(); };
    const auto order = [](const le::ReadView &view, le::LibraryId id) -> std::optional<int64_t>
    {
        const auto value = view.property(id, ".computed_state_test_order");
        if (!value || !*value)
            return std::nullopt;
        return (*value)->int_value;
    };
    le::Session session;
    const le::LibraryId first = add_library(session, "first");
    const le::LibraryId second = add_library(session, "second");
    le::Session elsewhere;
    const le::LibraryId other = add_library(elsewhere, "other");
    {
        const le::ReadView view = session.read();
        EXPECT_EQ(order(view, first), 1);
        EXPECT_EQ(order(view, second), 2);
        const std::vector<le::PropertyValue> properties = view.properties(second);
        const auto row = std::ranges::find(properties, "computed_state_test_order", &le::PropertyValue::name);
        ASSERT_NE(row, properties.end());
        EXPECT_EQ(row->int_value, 2);
        const auto found = view.get_libraries({.filter = ".computed_state_test_order > 1"});
        ASSERT_TRUE(found.has_value()) << found.error();
        EXPECT_EQ(*found, std::vector<le::LibraryId>{second});
    }
    EXPECT_EQ(order(elsewhere.read(), other), 1) << "another session has its own state";

    // Computed on every read: clearing the state leaves no value.
    le::ext::ExtensionContext(session.handle(), "computed_state_test").with_data<CreationOrder>([](CreationOrder &state) { state.libraries.clear(); });
    EXPECT_EQ(order(session.read(), first), std::nullopt);
}

namespace
{
    // A slack per net occurrence, as a timer keeps it.
    struct Slacks
    {
        std::map<le::OccurrenceOf<le::NetId>, int64_t> values;
    };

    bool register_computed_occurrence_test()
    {
        static const bool registered = []
        {
            le::ext::Registry &registry = le::ext::registry();
            registry.add(le::ext::ExtensionInfo{.name = "computed_occurrence_test", .version = "1", .prefix = "ComputedOccurrenceTest"});
            const bool on_library = registry.add_property<le::LibraryId>(
                {.name = "computed_occurrence_test_steps", .description = "How long its walk is"},
                [](le::ext::ExtensionContext &, const le::ext::ReadView &, le::LibraryId, const le::Occurrence &occurrence) -> le::ext::ComputedValue
                { return static_cast<int64_t>(occurrence.path.size()); });
            return on_library && registry.add_property<le::NetId>(
                {.name = "computed_occurrence_test_slack", .description = "Its slack where it's read"},
                [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::NetId id, const le::Occurrence &occurrence) -> le::ext::ComputedValue
                {
                    return ctx.with_data<Slacks>(
                        [&](const Slacks &slacks) -> le::ext::ComputedValue
                        {
                            const auto found = slacks.values.find({id, occurrence});
                            if (found == slacks.values.end())
                                return std::monostate{};
                            return found->second;
                        });
                });
        }();
        return registered;
    }
}

TEST(ComputedProperties, ReadTheOccurrenceTheObjectIsNamedIn)
{
    ASSERT_TRUE(register_computed_occurrence_test());
    le::Session session;
    le::SchematicId mid_schematic;
    le::InstanceId u1, u2, u_leaf;
    le::NetId top_net, mid_net, leaf_net;
    {
        // top has u1 and u2 of mid, which has u_leaf of leaf.
        le::WriteView view = session.write();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const auto design = [&](const char *name) { return view.create_design({.library = library, .name = name}).value(); };
        const le::DesignId leaf = design("leaf");
        const le::DesignId mid = design("mid");
        leaf_net = view.create_net({.schematic = view.create_schematic({.design = leaf}).value(), .name = "a/b"}).value();
        mid_schematic = view.create_schematic({.design = mid}).value();
        const le::SchematicId top = view.create_schematic({.design = design("top")}).value();
        u_leaf = view.create_instance({.schematic = mid_schematic, .name = "u_leaf", .reference_design = leaf}).value();
        u1 = view.create_instance({.schematic = top, .name = "u1", .reference_design = mid}).value();
        u2 = view.create_instance({.schematic = top, .name = "u2", .reference_design = mid}).value();
        top_net = view.create_net({.schematic = top, .name = "n_top"}).value();
        mid_net = view.create_net({.schematic = mid_schematic, .name = "n"}).value();
        ASSERT_TRUE(view.set_current_schematic(top));
    }
    le::ext::ExtensionContext(session.handle(), "computed_occurrence_test")
        .with_data<Slacks>([&](Slacks &slacks) { slacks.values = {{{top_net, {}}, 5}, {{mid_net, {{u1}}}, 10}, {{mid_net, {{u2}}}, -20}, {{leaf_net, {{u1, u_leaf}}}, 20}, {{leaf_net, {{u2, u_leaf}}}, -30}}; });
    const auto slack = [&](le::NetId net, const le::Occurrence &occurrence) -> std::optional<int64_t>
    {
        const auto value = session.read().property(net, ".computed_occurrence_test_slack", occurrence);
        if (!value || !*value)
            return std::nullopt;
        return (*value)->int_value;
    };
    EXPECT_EQ(slack(top_net, {}), 5);
    EXPECT_EQ(slack(mid_net, {{u1}}), 10);
    EXPECT_EQ(slack(mid_net, {{u2}}), -20);
    // As the net's token names it: a walk that goes on past its schematic
    // is cut there, one that doesn't reach it takes the shortest path.
    EXPECT_EQ(slack(mid_net, {{u2, u_leaf}}), -20);
    EXPECT_EQ(slack(top_net, {{u2}}), 5);
    EXPECT_EQ(slack(mid_net, {}), 10);
    // The leaf below, two steps down and by no walk or a stale one.
    EXPECT_EQ(slack(leaf_net, {{u2, u_leaf}}), -30);
    EXPECT_EQ(slack(leaf_net, {}), 20);
    EXPECT_EQ(slack(leaf_net, {{u_leaf}}), 20);
    {
        const le::ReadView view = session.read();
        const std::vector<le::PropertyValue> properties = view.properties(mid_net, {{u2}});
        const auto row = std::ranges::find(properties, "computed_occurrence_test_slack", &le::PropertyValue::name);
        ASSERT_NE(row, properties.end());
        EXPECT_EQ(row->int_value, -20);

        using Nets = std::vector<le::OccurrenceOf<le::NetId>>;
        const auto failing = view.get_net_occurrences_by_path({}, "*/n", ".computed_occurrence_test_slack < 0");
        ASSERT_TRUE(failing.has_value()) << failing.error();
        EXPECT_EQ(*failing, (Nets{{mid_net, {{u2}}}}));
        const auto in_u2 = view.get_nets({.of_schematic = mid_schematic, .filter = ".computed_occurrence_test_slack < 0", .occurrence = {{u2}}});
        ASSERT_TRUE(in_u2.has_value()) << in_u2.error();
        EXPECT_EQ(*in_u2, std::vector<le::NetId>{mid_net});
    }
    // An object that isn't a Schematic's has no occurrence, however it's read.
    {
        const le::ReadView view = session.read();
        const le::LibraryId library = view.root().get_library_by_name("lib");
        EXPECT_EQ(view.property(library, ".computed_occurrence_test_steps", {{u2}}).value()->int_value, 0);
        EXPECT_EQ(view.get_libraries({.filter = ".computed_occurrence_test_steps > 0", .occurrence = {{u2}}}).value(), std::vector<le::LibraryId>{});
    }
    // A walk through a deleted Instance names the net as its token then
    // does, by the way that is left; undo brings the walk back.
    {
        le::WriteView view = session.write("delete u2");
        ASSERT_TRUE(view.delete_instance(u2));
    }
    EXPECT_EQ(session.read().format_token(mid_net, {{u2}}), "net:u1/n");
    EXPECT_EQ(slack(mid_net, {{u2}}), 10);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(slack(mid_net, {{u2}}), -20);
    // Walked from the current Schematic: mid's own net has no path there.
    ASSERT_TRUE(session.write().set_current_schematic(mid_schematic));
    EXPECT_EQ(slack(mid_net, {}), std::nullopt);
}

TEST(ComputedProperties, RefuseBadNamesAndMissingPrefixes)
{
    ASSERT_TRUE(register_computed_test());
    const auto getter = [](const le::ext::ReadView &, le::LibraryId) -> le::ext::ComputedValue { return int64_t{1}; };
    le::ext::Registry &registry = le::ext::registry();
    // Properties go to the extension added last, which another test in this
    // process may have changed.
    registry.add(le::ext::ExtensionInfo{.name = "computed_test", .version = "1", .prefix = "ComputedTest"});
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "name_length"}, getter)) << "Library isn't computed_test's: needs its prefix";
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "computed_testx"}, getter)) << "the prefix and an underscore";
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "Computed_test_x"}, getter));
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "computed_test_name_length"}, getter)) << "already added";
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "computed_test_y"}, nullptr));
    EXPECT_FALSE(registry.add_property<le::LibraryId>({.name = "computed_test_y"}, std::function<le::ext::ComputedValue(const le::ext::ReadView &, le::LibraryId)>{}));
    EXPECT_FALSE(registry.add_property<le::LibraryId>(
        {.name = "computed_test_y"}, std::function<le::ext::ComputedValue(le::ext::ExtensionContext &, const le::ext::ReadView &, le::LibraryId)>{}));
    EXPECT_TRUE(registry.add_property<le::LibraryId>({.name = "computed_test_y"}, getter));
}

TEST(ExtensionSchematic, ShowsAPathInTheSchematicView)
{
    le::test::SessionHelpers session;
    le::ext::ExtensionContext context(session.handle, "test_ext");
    le::ext::WriteView view = context.write("netlist");
    const le::LibraryId library = view.create_library({.name = "lib"}).value();
    const le::DesignId design = view.create_design({.library = library, .name = "top"}).value();
    const le::SchematicId top = view.create_schematic({.design = design}).value();
    const le::InstanceId u0 = view.create_instance({.schematic = top, .name = "u0"}).value();
    const le::PinId pin = view.create_pin({.instance = u0, .name = "Z"}).value();
    le::schematic::Contents contents(top);
    le::schematic::show_path(view.root(), contents, std::vector<le::schematic::PathPoint>{le::OccurrenceOf<le::PinId>{pin, {}}});
    view.set_schematic_contents(contents);
    EXPECT_TRUE(view.schematic_contents().shows({u0, {}}));
    EXPECT_EQ(view.schematic_contents().path().size(), 1u);
}
