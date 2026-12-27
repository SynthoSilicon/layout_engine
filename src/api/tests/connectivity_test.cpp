#include "views.hpp"

#include <gtest/gtest.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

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

// A leaf pin with no direction of its own takes the direction and use of the
// same-named Terminal of its cell's Abstract: each edit that changes which
// Terminal that is, or what it says, is seen by the next read, and so is its
// undo.
TEST(Connectivity, FollowsItsCellsTerminals)
{
    using enum le::SignalDirection;
    struct Cell
    {
        le::DesignId cell, other;
        le::AbstractId abstract, other_abstract;
        le::TerminalId a, b;
    };
    const struct
    {
        const char *what;
        std::function<bool(le::WriteView &, const Cell &)> edit;
        le::SignalDirection direction;
        le::SignalUse use = le::SignalUse::SIGNAL;
    } cases[] = {
        {"rename", [](le::WriteView &view, const Cell &cell) { return view.update_terminal(cell.a, {.name = "C"}).has_value(); }, NONE},
        {"rename another to it", [](le::WriteView &view, const Cell &cell)
         { return view.update_terminal(cell.a, {.name = "C"}).has_value() && view.update_terminal(cell.b, {.name = "A"}).has_value(); }, OUTPUT},
        {"direction", [](le::WriteView &view, const Cell &cell) { return view.update_terminal(cell.a, {.direction = INOUT}).has_value(); }, INOUT},
        {"use", [](le::WriteView &view, const Cell &cell) { return view.update_terminal(cell.a, {.use = le::SignalUse::POWER}).has_value(); }, INPUT, le::SignalUse::POWER},
        {"delete", [](le::WriteView &view, const Cell &cell) { return view.delete_terminal(cell.a).has_value(); }, NONE},
        {"delete and create", [](le::WriteView &view, const Cell &cell)
         { return view.delete_terminal(cell.a).has_value() && view.create_terminal({.abstract = cell.abstract, .name = "A", .direction = OUTPUT}).has_value(); }, OUTPUT},
        {"move to another Abstract", [](le::WriteView &view, const Cell &cell) { return view.update_terminal(cell.a, {.abstract = cell.other_abstract}).has_value(); }, NONE},
        {"delete the Abstract", [](le::WriteView &view, const Cell &cell) { return view.delete_abstract(cell.abstract).has_value(); }, NONE},
        {"another Abstract", [](le::WriteView &view, const Cell &cell)
         {
             const bool deleted = view.delete_abstract(cell.abstract).has_value();
             const auto abstract = view.create_abstract({.design = cell.cell});
             return deleted && abstract && view.create_terminal({.abstract = *abstract, .name = "A", .direction = INOUT}).has_value();
         }, INOUT},
    };
    for (const auto &[what, edit, direction, use] : cases)
    {
        SCOPED_TRACE(what);
        Design design;
        Cell cell{.cell = design.cell};
        {
            le::WriteView view = design.session.write("setup");
            cell.abstract = view.create_abstract({.design = design.cell}).value();
            cell.a = view.create_terminal({.abstract = cell.abstract, .name = "A", .direction = INPUT}).value();
            cell.b = view.create_terminal({.abstract = cell.abstract, .name = "B", .direction = OUTPUT}).value();
            cell.other = view.create_design({.library = design.library, .name = "OTHER"}).value();
            cell.other_abstract = view.create_abstract({.design = cell.other}).value();
        }
        const auto expect = [&](le::SignalDirection pin_direction, le::SignalUse pin_use)
        {
            const auto flat = design.connectivity();
            ASSERT_NE(flat, nullptr);
            const auto pin = std::ranges::find_if(flat->pins(), [](const auto &each) { return !each.removed; });
            ASSERT_NE(pin, flat->pins().end());
            EXPECT_EQ(pin->direction, pin_direction);
            EXPECT_EQ(pin->use, pin_use);
            EXPECT_EQ(flat->nets()[pin->net].supply, pin_use == le::SignalUse::POWER);
        };
        expect(INPUT, le::SignalUse::SIGNAL);
        {
            le::WriteView view = design.session.write("edit");
            ASSERT_TRUE(edit(view, cell));
        }
        expect(direction, use);
        ASSERT_TRUE(design.session.write().undo().value());
        expect(INPUT, le::SignalUse::SIGNAL);
        ASSERT_TRUE(design.session.write().redo().value());
        expect(direction, use);
    }
}

// The other things a leaf pin's direction and use come from, one at a time:
// the Pin's own name and direction, and with no Terminal of its name, the Port
// of a leaf Design's Schematic.
TEST(Connectivity, FollowsItsPinsAndPorts)
{
    using enum le::SignalDirection;
    Design design;
    le::TerminalId a;
    le::PinId pin;
    le::PortId port;
    {
        le::WriteView view = design.session.write("setup");
        const le::AbstractId abstract = view.create_abstract({.design = design.cell}).value();
        a = view.create_terminal({.abstract = abstract, .name = "A", .direction = INPUT}).value();
        view.create_terminal({.abstract = abstract, .name = "B", .direction = OUTPUT, .use = le::SignalUse::POWER}).value();
        // No Instances, so the cell stays a leaf.
        const le::SchematicId schematic = view.create_schematic({.design = design.cell}).value();
        port = view.create_port({.schematic = schematic, .name = "A", .direction = INOUT}).value();
        pin = view.root().get_instance_pins(design.c).front();
    }
    const auto expect = [&](le::SignalDirection direction, le::SignalUse use, const char *what)
    {
        const auto flat = design.connectivity();
        const auto at = std::ranges::find_if(flat->pins(), [](const auto &each) { return !each.removed; });
        ASSERT_NE(at, flat->pins().end()) << what;
        EXPECT_EQ(at->direction, direction) << what;
        EXPECT_EQ(at->use, use) << what;
    };
    expect(INPUT, le::SignalUse::SIGNAL, "to begin with");
    ASSERT_TRUE(design.session.write().update_pin(pin, {.name = "B"}));
    expect(OUTPUT, le::SignalUse::POWER, "the Pin's name");
    ASSERT_TRUE(design.session.write().update_pin(pin, {.name = "A"}));
    expect(INPUT, le::SignalUse::SIGNAL, "the Pin's name put back");
    ASSERT_TRUE(design.session.write().update_pin(pin, {.direction = OUTPUT}));
    expect(OUTPUT, le::SignalUse::SIGNAL, "the Pin's own direction");
    ASSERT_TRUE(design.session.write().update_pin(pin, {.clear_direction = true}));
    expect(INPUT, le::SignalUse::SIGNAL, "the Pin's own direction cleared");
    ASSERT_TRUE(design.session.write().delete_terminal(a));
    expect(INOUT, le::SignalUse::SIGNAL, "the Terminal gone, so the Port's");
    ASSERT_TRUE(design.session.write().update_port(port, {.direction = OUTPUT}));
    expect(OUTPUT, le::SignalUse::SIGNAL, "the Port's direction");
    ASSERT_TRUE(design.session.write().update_port(port, {.use = le::SignalUse::GROUND}));
    expect(OUTPUT, le::SignalUse::GROUND, "the Port's use");
    ASSERT_TRUE(design.session.write().update_port(port, {.name = "B"}));
    expect(NONE, le::SignalUse::SIGNAL, "the Port's name");
}

// Deleting a cell's or a block's Design takes the Abstract or Schematic that
// said what its pins, or what is below it, are.
TEST(Connectivity, DeletingAnInstantiatedDesignIsSeenByTheNextRead)
{
    Design design;
    {
        le::WriteView view = design.session.write();
        view.create_terminal({.abstract = view.create_abstract({.design = design.cell}).value(), .name = "A", .direction = le::SignalDirection::INPUT}).value();
    }
    EXPECT_EQ(design.connectivity()->pins()[0].direction, le::SignalDirection::INPUT);
    ASSERT_TRUE(design.session.write("delete the cell").delete_design(design.cell));
    EXPECT_EQ(design.connectivity()->pins()[0].direction, le::SignalDirection::NONE);
    ASSERT_TRUE(design.session.write().undo().value());
    EXPECT_EQ(design.connectivity()->pins()[0].direction, le::SignalDirection::INPUT);

    EXPECT_EQ(design.connectivity()->hiers().size(), 2u);
    ASSERT_TRUE(design.session.write("delete the block").delete_design(design.mid));
    EXPECT_EQ(design.connectivity()->hiers().size(), 1u); // a leaf now
    ASSERT_TRUE(design.session.write().undo().value());
    EXPECT_EQ(design.connectivity()->hiers().size(), 2u);
    EXPECT_EQ(design.connectivity()->pins()[0].direction, le::SignalDirection::INPUT);
}

// Every leaf of the cell, in whichever occurrence; a snapshot still held
// stays as it was; a Terminal of a cell with no leaf changes nothing.
TEST(Connectivity, ATerminalEditReachesEveryLeafOfItsCell)
{
    Design design;
    le::TerminalId a, unused;
    {
        le::WriteView view = design.session.write();
        a = view.create_terminal({.abstract = view.create_abstract({.design = design.cell}).value(), .name = "A", .direction = le::SignalDirection::INPUT}).value();
        const le::DesignId other = view.create_design({.library = design.library, .name = "OTHER"}).value();
        unused = view.create_terminal({.abstract = view.create_abstract({.design = other}).value(), .name = "A", .direction = le::SignalDirection::INPUT}).value();
        view.create_instance({.schematic = design.top_s, .name = "u2", .reference_design = design.mid}).value();
        const le::InstanceId direct = view.create_instance({.schematic = design.top_s, .name = "c", .reference_design = design.cell}).value();
        view.create_pin({.instance = direct, .name = "A", .net = design.w}).value();
    }
    const auto all = [](const le::FlatConnectivity &flat, le::SignalDirection direction)
    { return flat.pins().size() == 3 && std::ranges::all_of(flat.pins(), [&](const auto &pin) { return pin.direction == direction; }); };
    const auto held = design.connectivity();
    EXPECT_TRUE(all(*held, le::SignalDirection::INPUT));
    design.session.write().update_terminal(a, {.direction = le::SignalDirection::OUTPUT}).value();
    const std::uint64_t version = design.connectivity()->version();
    EXPECT_TRUE(all(*design.connectivity(), le::SignalDirection::OUTPUT));
    EXPECT_EQ(design.connectivity()->changes_since(held->version()).pins.size(), 3u);
    EXPECT_TRUE(all(*held, le::SignalDirection::INPUT));

    design.session.write().update_terminal(unused, {.direction = le::SignalDirection::OUTPUT}).value();
    EXPECT_EQ(design.connectivity()->version(), version);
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

// A build runs in parallel while its caller holds the cache's lock: the
// caller mustn't take up another of its own loop's tasks meanwhile, which
// would wait for that lock on the same thread.
TEST(Connectivity, IsBuiltInsideAParallelLoop)
{
    Design design;
    {
        le::WriteView view = design.session.write();
        for (int at = 0; at < 20'000; ++at)
            view.create_net({.schematic = design.top_s, .name = "n" + std::to_string(at)}).value();
    }
    for (int round = 0; round < 10; ++round)
    {
        // A new Port of a walked Schematic rebuilds it.
        design.session.write("port").create_port({.schematic = design.top_s, .name = "p" + std::to_string(round)}).value();
        const le::ReadView view = design.session.read();
        // Most tasks do something else, so that threads are free to help
        // with the build and its caller waits for them.
        std::atomic<int> alike = 0;
        tbb::parallel_for(0, 64, [&](int task) {
            if (task % 8 == 7)
                alike += view.connectivity(design.top).value()->nets().size() == 20'001;
            else
                std::this_thread::sleep_for(std::chrono::microseconds(100 * (task % 8)));
        }, tbb::simple_partitioner{});
        EXPECT_EQ(alike, 8);
    }
}
