#include "views.hpp"
#include "../../core/saved_value_check.hpp"

#include <gtest/gtest.h>

namespace
{
    // TOP: net w, Instance u of MID (Pin IN -> w); MID: Port IN on net in,
    // Instance c of CELL (Pin A -> in); CELL has no Schematic.
    struct Design
    {
        le::Session session;
        le::LibraryId library;
        le::DesignId top, mid, cell;
        le::SchematicId top_s, mid_s;
        le::NetId w, in;
        le::InstanceId c;

        Design()
        {
            le::WriteView view = session.write();
            library = view.create_library({.name = "lib"}).value();
            cell = view.create_design({.library = library, .name = "CELL"}).value();
            mid = view.create_design({.library = library, .name = "MID"}).value();
            mid_s = view.create_schematic({.design = mid}).value();
            in = view.create_net({.schematic = mid_s, .name = "in"}).value();
            view.create_port({.schematic = mid_s, .name = "IN", .direction = le::SignalDirection::INPUT, .net = in}).value();
            c = view.create_instance({.schematic = mid_s, .name = "c", .reference_design = cell}).value();
            view.create_pin({.instance = c, .name = "A", .net = in}).value();
            top = view.create_design({.library = library, .name = "TOP"}).value();
            top_s = view.create_schematic({.design = top}).value();
            w = view.create_net({.schematic = top_s, .name = "w"}).value();
            const le::InstanceId u = view.create_instance({.schematic = top_s, .name = "u", .reference_design = mid}).value();
            view.create_pin({.instance = u, .name = "IN", .net = w}).value();
        }

        std::shared_ptr<const le::FlatConnectivity> connectivity(const le::ConnectivityOptions &options = {})
        {
            auto snapshot = session.read().connectivity(top, options);
            EXPECT_TRUE(snapshot.has_value()) << (snapshot ? "" : snapshot.error());
            return snapshot ? *snapshot : nullptr;
        }
    };
}

TEST(Connectivity, TheSameSnapshotUntilTheNetlistChanges)
{
    Design design;
    const auto first = design.connectivity();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(design.connectivity(), first);

    // Classes it doesn't watch: the physical views.
    {
        le::WriteView view = design.session.write();
        view.create_library({.name = "other"}).value();
        const le::LayoutId layout = view.create_layout({.design = design.top}).value();
        view.create_placement({.layout = layout, .name = "u", .reference_design = design.mid}).value();
    }
    EXPECT_EQ(design.connectivity(), first);

    design.session.write("add a net").create_net({.schematic = design.top_s, .name = "extra"}).value();
    const auto second = design.connectivity();
    EXPECT_NE(second, first);
    EXPECT_EQ(second->nets().size(), first->nets().size() + 1);
    EXPECT_EQ(design.connectivity(), second);

    ASSERT_TRUE(design.session.write().undo().value());
    const auto undone = design.connectivity();
    EXPECT_NE(undone, second);
    EXPECT_EQ(std::ranges::count_if(undone->nets(), [](const le::FlatConnectivity::Net &net) { return !net.removed; }), first->nets().size());
}

// A cell's Abstract is taken as fixed once read, so editing one by hand
// leaves the saved connectivity as it was: the one stale value that is meant
// to be, so read with the saved-value checks off.
TEST(Connectivity, ACellsAbstractIsNotWatched)
{
#ifndef NDEBUG
    struct ChecksOff
    {
        bool before = le::saved_values::enabled();
        ChecksOff() { le::saved_values::set_enabled(false); }
        ~ChecksOff() { le::saved_values::set_enabled(before); }
    } checks_off;
#endif
    Design design;
    const auto first = design.connectivity();
    ASSERT_NE(first, nullptr);
    {
        le::WriteView view = design.session.write();
        const le::AbstractId abstract = view.create_abstract({.design = design.cell}).value();
        view.create_terminal({.abstract = abstract, .name = "A", .direction = le::SignalDirection::INPUT}).value();
    }
    EXPECT_EQ(design.connectivity(), first);
}

TEST(Connectivity, AResizeReadsTheNewCellsTerminals)
{
    Design design;
    le::DesignId big;
    {
        le::WriteView view = design.session.write();
        const le::AbstractId cell = view.create_abstract({.design = design.cell}).value();
        view.create_terminal({.abstract = cell, .name = "A", .direction = le::SignalDirection::INPUT}).value();
        big = view.create_design({.library = design.library, .name = "CELL_X2"}).value();
        const le::AbstractId abstract = view.create_abstract({.design = big}).value();
        view.create_terminal({.abstract = abstract, .name = "A", .direction = le::SignalDirection::INOUT}).value();
    }
    const auto before = design.connectivity();
    ASSERT_EQ(before->pins().size(), 1u);
    EXPECT_EQ(before->pins()[0].direction, le::SignalDirection::INPUT);

    design.session.write("resize").update_instance(design.c, {.reference_design = big}).value();
    const auto after = design.connectivity();
    EXPECT_NE(after, before);
    EXPECT_EQ(after->pins()[0].direction, le::SignalDirection::INOUT);
    EXPECT_EQ(after->leaves()[0].design, big);
}

TEST(Connectivity, EachLeafSetIsKeptApart)
{
    Design design;
    const auto walked = design.connectivity();
    const auto stopped = design.connectivity({.leaf_designs = {design.mid}});
    ASSERT_NE(walked, nullptr);
    ASSERT_NE(stopped, nullptr);
    EXPECT_NE(walked, stopped);
    EXPECT_EQ(walked->hiers().size(), 2u);
    EXPECT_EQ(stopped->hiers().size(), 1u);
    EXPECT_EQ(design.connectivity(), walked);
    // A leaf set is a set: order and repeats don't matter.
    EXPECT_EQ(design.connectivity({.leaf_designs = {design.mid, design.mid}}), stopped);
}

TEST(Connectivity, ASnapshotOutlivesItsView)
{
    Design design;
    std::shared_ptr<const le::FlatConnectivity> snapshot;
    {
        const le::ReadView view = design.session.read();
        snapshot = view.connectivity(design.top).value();
    }
    design.session.write().create_net({.schematic = design.mid_s, .name = "later"}).value();
    const le::FlatConnectivity::Index w = snapshot->net({.id = design.w});
    ASSERT_NE(w, le::FlatConnectivity::none);
    EXPECT_EQ(snapshot->segments(w).size(), 2u);
    EXPECT_EQ(snapshot->net_pins(w).size(), 1u);
}

TEST(Connectivity, ADesignWithoutSchematicIsAnError)
{
    Design design;
    const auto snapshot = design.session.read().connectivity(design.cell);
    ASSERT_FALSE(snapshot.has_value());
    EXPECT_NE(snapshot.error().find("CELL"), std::string::npos);
}

TEST(Connectivity, EditsPatchItAndAHeldSnapshotStaysAsItWas)
{
    Design design;
    le::FlatConnectivity::Index pin_count = 0;
    std::uint64_t version = 0;
    {
        const auto first = design.connectivity();
        pin_count = le::FlatConnectivity::Index(first->pins().size());
        version = first->version();
    }

    // Nobody holds it: the write patches it in place, as it ends.
    le::InstanceId d;
    {
        le::WriteView view = design.session.write("add a cell");
        d = view.create_instance({.schematic = design.mid_s, .name = "d", .reference_design = design.cell}).value();
        view.create_pin({.instance = d, .name = "A", .net = design.in}).value();
    }
    const auto patched = design.connectivity();
    EXPECT_EQ(patched->pins().size(), pin_count + 1);
    const le::FlatConnectivity::Changes changes = patched->changes_since(version);
    EXPECT_FALSE(changes.all);
    EXPECT_EQ(changes.pins, std::vector<le::FlatConnectivity::Index>{pin_count});
    EXPECT_EQ(changes.leaves.size(), 1u);

    // Held: the next read copies it before patching.
    {
        le::WriteView view = design.session.write("drop it");
        view.delete_pin(view.root().get_instance_pins(d).front()).value();
    }
    const auto after = design.connectivity();
    EXPECT_NE(after, patched);
    EXPECT_FALSE(patched->pins()[pin_count].removed);
    EXPECT_TRUE(after->pins()[pin_count].removed);
    EXPECT_EQ(after->changes_since(patched->version()).pins, std::vector<le::FlatConnectivity::Index>{pin_count});
}

TEST(Connectivity, WhatChangesHowSegmentsMergeRebuildsIt)
{
    Design design;
    const std::uint64_t version = design.connectivity()->version();
    design.session.write("a port").create_port({.schematic = design.top_s, .name = "w", .direction = le::SignalDirection::INPUT, .net = design.w}).value();
    const auto rebuilt = design.connectivity();
    EXPECT_EQ(rebuilt->ports().size(), 1u);
    EXPECT_GT(rebuilt->version(), version);
    EXPECT_TRUE(rebuilt->changes_since(version).all);
}

TEST(Connectivity, UndoingANetsDeletionReconnectsItsPins)
{
    Design design;
    const le::NetId net = design.session.write("add a net").create_net({.schematic = design.top_s, .name = "n"}).value();
    const le::InstanceId x = design.session.write("place a cell").create_instance({.schematic = design.top_s, .name = "x", .reference_design = design.cell}).value();
    const le::PinId pin = design.session.write("add a pin").create_pin({.instance = x, .name = "A", .net = net}).value();
    const auto leaf_pins = [&]
    {
        const auto flat = design.connectivity();
        const auto merged = flat->net({.id = net});
        return merged == le::FlatConnectivity::none ? -1 : static_cast<int>(flat->net_pins(merged).size());
    };
    ASSERT_EQ(leaf_pins(), 1);
    design.session.write("delete the net").delete_net(net).value();
    EXPECT_EQ(leaf_pins(), -1);
    ASSERT_TRUE(design.session.write().undo().value());
    ASSERT_EQ(design.session.read().root().get_pin(pin)->net, net);
    EXPECT_EQ(leaf_pins(), 1);
}

TEST(Connectivity, UndoingANetsDeletionRejoinsItAcrossHierarchy)
{
    Design design;
    const auto segments = [&]
    {
        const auto flat = design.connectivity();
        const auto merged = flat->net({.id = design.w});
        return merged == le::FlatConnectivity::none ? 0 : static_cast<int>(flat->segments(merged).size());
    };
    ASSERT_EQ(segments(), 2);
    design.session.write("delete the net").delete_net(design.w).value();
    EXPECT_EQ(segments(), 0);
    ASSERT_TRUE(design.session.write().undo().value());
    EXPECT_EQ(segments(), 2);
}

TEST(Connectivity, DeletingALowerSegmentTakesItOffItsNet)
{
    Design design;
    const auto before = design.connectivity();
    ASSERT_EQ(before->segments(before->net({.id = design.w})).size(), 2u);
    design.session.write("delete the net inside MID").delete_net(design.in).value();
    const auto after = design.connectivity();
    EXPECT_EQ(after->segments(after->net({.id = design.w})).size(), 1u);
    EXPECT_TRUE(after->net_pins(after->net({.id = design.w})).empty());
}

TEST(Connectivity, RenamingALowerSegmentKeepsItOnItsNet)
{
    Design design;
    ASSERT_NE(design.connectivity(), nullptr);
    design.session.write("rename the net inside MID").update_net(design.in, {.name = "in2"}).value();
    const auto after = design.connectivity();
    const le::InstanceId u = after->hiers()[1].instance;
    EXPECT_EQ(after->net({.id = design.in, .occurrence = {.path = {u}}}), after->net({.id = design.w}));
    EXPECT_EQ(after->net_pins(after->net({.id = design.w})).size(), 1u);
}

// The saved connectivity depends on Net.joined_to: read it, change only
// that, and read it again.
TEST(Connectivity, JoiningNetsIsSeenByTheNextRead)
{
    Design design;
    const le::NetId extra = design.session.write("add a net").create_net({.schematic = design.top_s, .name = "extra"}).value();
    const auto one_net = [&]
    {
        const auto flat = design.connectivity();
        const auto net = flat->net({.id = extra});
        return net != le::FlatConnectivity::none && net == flat->net({.id = design.w});
    };
    EXPECT_FALSE(one_net());
    design.session.write("join").update_net(extra, {.joined_to = design.w}).value();
    EXPECT_TRUE(one_net());
    ASSERT_TRUE(design.session.write().undo().value());
    EXPECT_FALSE(one_net());
    ASSERT_TRUE(design.session.write().redo().value());
    EXPECT_TRUE(one_net());
    design.session.write("part").update_net(extra, {.joined_to = le::NetId{}}).value();
    EXPECT_FALSE(one_net());

    // The net joined to goes, and comes back.
    design.session.write("join").update_net(extra, {.joined_to = design.w}).value();
    EXPECT_TRUE(one_net());
    design.session.write("delete").delete_net(design.w).value();
    EXPECT_FALSE(one_net());
    ASSERT_TRUE(design.session.write().undo().value());
    EXPECT_TRUE(one_net());
}

TEST(Connectivity, ANetJoinsOnlyAnotherOfItsSchematic)
{
    Design design;
    le::WriteView view = design.session.write("join");
    EXPECT_FALSE(view.update_net(design.w, {.joined_to = design.w}));
    EXPECT_FALSE(view.update_net(design.w, {.joined_to = design.in}));
    EXPECT_FALSE(view.create_net({.schematic = design.top_s, .name = "n", .joined_to = design.in}));
    EXPECT_TRUE(view.create_net({.schematic = design.top_s, .name = "n", .joined_to = design.w}));
}
