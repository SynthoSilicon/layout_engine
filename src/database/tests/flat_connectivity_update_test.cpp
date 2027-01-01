#include "../database.hpp"
#include "../flat_connectivity.hpp"
#include "../flat_connectivity_difference.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <random>
#include <set>

using namespace le;

namespace
{
    using FlatIndex = FlatConnectivity::Index;

    // A flat netlist: cells INV (A in, Z out, VDD power) in two sizes,
    // INV_B whose A is INOUT, and ND2 (A, B in, Z out); TOP with a port
    // and `cells` cells over a pool of nets.
    struct Netlist
    {
        Root root;
        LibraryId library;
        std::vector<DesignId> cells;
        DesignId top;
        SchematicId top_s;
        std::vector<InstanceId> instances;
        std::vector<NetId> nets;
        std::mt19937 rng{7};
        int fresh = 0;

        explicit Netlist(int count)
        {
            library = root.create_library(LibraryData{.name = "lib"});
            cell("INV_X1", {{"A", SignalDirection::INPUT}, {"Z", SignalDirection::OUTPUT}}, true);
            cell("INV_X2", {{"A", SignalDirection::INPUT}, {"Z", SignalDirection::OUTPUT}}, true);
            cell("INV_B", {{"A", SignalDirection::INOUT}, {"Z", SignalDirection::OUTPUT}}, true);
            cell("ND2", {{"A", SignalDirection::INPUT}, {"B", SignalDirection::INPUT}, {"Z", SignalDirection::OUTPUT}}, false);
            top = root.create_design(DesignData{.library = library, .name = "TOP"});
            top_s = root.create_schematic(SchematicData{.design = top});
            const NetId in = add_net();
            root.create_port(PortData{.schematic = top_s, .name = "in", .direction = SignalDirection::INPUT, .net = in});
            for (int i = 0; i < count / 2; ++i)
                add_net();
            for (int i = 0; i < count; ++i)
                add_instance();
        }

        // Makes a CHIP the top, with the netlist as one block of it, beside
        // two occurrences of another; the edits stay in the netlist's own.
        void place_in_a_chip()
        {
            const DesignId pair = root.create_design(DesignData{.library = library, .name = "PAIR"});
            const SchematicId pair_s = root.create_schematic(SchematicData{.design = pair});
            const NetId inner = root.create_net(NetData{.schematic = pair_s, .name = "P"});
            root.create_port(PortData{.schematic = pair_s, .name = "P", .direction = SignalDirection::INPUT, .net = inner});
            const DesignId chip = root.create_design(DesignData{.library = library, .name = "CHIP"});
            const SchematicId chip_s = root.create_schematic(SchematicData{.design = chip});
            const NetId outer = root.create_net(NetData{.schematic = chip_s, .name = "outer"});
            const auto place = [&](SchematicId schematic, const char *name, DesignId design, const char *pin, NetId net) {
                const InstanceId instance = root.create_instance(InstanceData{.schematic = schematic, .name = name, .reference_design = design});
                root.create_pin(PinData{.instance = instance, .name = pin, .net = net});
            };
            place(pair_s, "a", cells[0], "A", inner);
            place(pair_s, "b", cells[1], "Z", inner);
            place(chip_s, "before", pair, "P", outer);
            place(chip_s, "netlist", top, "in", outer);
            place(chip_s, "after", pair, "P", outer);
            place(chip_s, "leaf", cells[0], "Z", outer);
            top = chip;
        }

        void cell(const std::string &name, std::vector<std::pair<std::string, SignalDirection>> terminals, bool vdd)
        {
            const DesignId design = root.create_design(DesignData{.library = library, .name = name});
            const AbstractId abstract = root.create_abstract(AbstractData{.design = design});
            for (const auto &[terminal, direction] : terminals)
                root.create_terminal(TerminalData{.abstract = abstract, .name = terminal, .direction = direction});
            if (vdd)
                root.create_terminal(TerminalData{.abstract = abstract, .name = "VDD", .direction = SignalDirection::INOUT, .use = SignalUse::POWER});
            cells.push_back(design);
        }

        template <typename T>
        T pick(const std::vector<T> &from)
        {
            return from[std::uniform_int_distribution<std::size_t>(0, from.size() - 1)(rng)];
        }
        bool chance(double p) { return std::uniform_real_distribution<>(0, 1)(rng) < p; }

        bool joins = false; // whether edits also join nets, which rebuilds

        NetId add_net()
        {
            nets.push_back(root.create_net(NetData{.schematic = top_s, .name = "n" + std::to_string(fresh++)}));
            return nets.back();
        }

        // A live net, or none a fifth of the time.
        NetId any_net()
        {
            for (int tries = 0; tries < 8 && !nets.empty(); ++tries)
                if (const NetId net = pick(nets); root.get_net(net))
                    return chance(0.2) ? NetId{} : net;
            return {};
        }

        InstanceId any_instance()
        {
            for (int tries = 0; tries < 8 && !instances.empty(); ++tries)
                if (const InstanceId instance = pick(instances); root.get_instance(instance))
                    return instance;
            return {};
        }

        void add_instance()
        {
            const DesignId design = pick(cells);
            const InstanceId instance = root.create_instance(InstanceData{.schematic = top_s, .name = "u" + std::to_string(fresh++), .reference_design = design});
            for (const char *pin : {"A", "Z"})
                root.create_pin(PinData{.instance = instance, .name = pin, .net = any_net()});
            if (chance(0.3))
                root.create_pin(PinData{.instance = instance, .name = "VDD", .net = chance(0.5) ? nets.front() : any_net()});
            instances.push_back(instance);
        }

        void delete_instance(InstanceId instance)
        {
            for (PinId pin : std::vector<PinId>(root.get_instance_pins(instance)))
                root.delete_pin(pin);
            root.delete_instance(instance);
        }

        // One random edit of the kinds an optimiser makes.
        void edit()
        {
            const InstanceId instance = any_instance();
            const auto &pins = instance.valid() ? root.get_instance_pins(instance) : std::vector<PinId>{};
            switch (std::uniform_int_distribution<int>(0, joins ? 14 : 13)(rng))
            {
            case 0: // resize, or a cell whose pin directions differ
                if (instance.valid())
                    root.update_instance(instance, SchematicId{}, pick(cells), std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                break;
            case 1: // reconnect a pin
            case 2:
                if (!pins.empty())
                    root.update_pin(pick(pins), InstanceId{}, any_net(), std::nullopt, std::nullopt, std::nullopt);
                break;
            case 3:
                add_instance();
                break;
            case 4:
                if (instance.valid())
                    delete_instance(instance);
                break;
            case 5:
                add_net();
                break;
            case 6: // its pins are left naming it
                if (const NetId net = any_net(); net.valid() && net != nets.front())
                    root.delete_net(net);
                break;
            case 7:
                if (const NetId net = any_net(); net.valid() && net != nets.front())
                {
                    const bool ground = chance(0.5);
                    root.update_net(net, SchematicId{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt, ground ? std::optional(SignalUse::GROUND) : std::nullopt, std::nullopt, std::nullopt,
                                    std::nullopt, /*clear_use=*/!ground);
                }
                break;
            case 8:
                if (const NetId net = any_net(); net.valid() && net != nets.front())
                    root.update_net(net, SchematicId{}, std::nullopt, std::nullopt, std::nullopt, "r" + std::to_string(fresh++), std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                break;
            case 9: // a pin added to or removed from an existing cell
                if (instance.valid() && chance(0.5))
                    root.create_pin(PinData{.instance = instance, .name = "B", .net = any_net()});
                else if (!pins.empty())
                    root.delete_pin(pick(pins));
                break;
            case 10: // the Pin's own direction
                if (!pins.empty())
                {
                    const bool clear = chance(0.5);
                    root.update_pin(pick(pins), InstanceId{}, std::nullopt, std::nullopt, clear ? std::nullopt : std::optional(SignalDirection::OUTPUT), std::nullopt,
                                    /*clear_direction=*/clear);
                }
                break;
            case 11: // deleted and restored at the same id, as undo does
                if (instance.valid())
                {
                    std::vector<std::pair<PinId, PinRetired>> retired;
                    for (PinId pin : std::vector<PinId>(pins))
                        retired.emplace_back(pin, *root.retire(pin));
                    InstanceRetired self = *root.retire(instance);
                    root.restore(instance, self);
                    for (auto it = retired.rbegin(); it != retired.rend(); ++it)
                        root.restore(it->first, it->second);
                }
                break;
            case 12: // what a cell's pins are
            {
                const AbstractId abstract = root.get_design_abstract(pick(cells));
                if (!abstract.valid())
                    break;
                const std::vector<TerminalId> terminals = root.get_abstract_terminals(abstract);
                const std::string name = pick(std::vector<std::string>{"A", "Z", "VDD", "Q"});
                const SignalDirection direction = pick(std::vector{SignalDirection::INPUT, SignalDirection::OUTPUT, SignalDirection::INOUT});
                if (terminals.empty() || chance(0.3))
                    root.create_terminal(TerminalData{.abstract = abstract, .name = name, .direction = direction});
                else if (chance(0.3))
                    root.delete_terminal(pick(terminals));
                else // renamed, unless that name is taken
                    root.update_terminal(pick(terminals), chance(0.2) ? root.get_design_abstract(pick(cells)) : AbstractId{}, chance(0.5) ? std::optional(name) : std::nullopt,
                                         direction, std::nullopt, chance(0.3) ? std::optional(SignalUse::POWER) : std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                         std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                break;
            }
            case 13: // its Abstract replaced, or gone until the next one of these
            {
                const DesignId cell = pick(cells);
                if (const AbstractId abstract = root.get_design_abstract(cell); abstract.valid())
                {
                    for (TerminalId terminal : std::vector<TerminalId>(root.get_abstract_terminals(abstract)))
                        root.delete_terminal(terminal);
                    root.delete_abstract(abstract);
                }
                if (chance(0.7) && !root.get_design_abstract(cell).valid())
                {
                    const AbstractId abstract = root.create_abstract(AbstractData{.design = cell});
                    root.create_terminal(TerminalData{.abstract = abstract, .name = "A", .direction = SignalDirection::INPUT});
                    root.create_terminal(TerminalData{.abstract = abstract, .name = "Z", .direction = SignalDirection::OUTPUT});
                }
                break;
            }
            case 14: // one signal with another net, or no longer
                if (const NetId net = any_net(); net.valid() && net != nets.front())
                    if (const NetId other = any_net(); other != net && other != nets.front())
                        root.update_net(net, SchematicId{}, std::nullopt, chance(0.4) ? NetId{} : other, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                break;
            }
        }
    };

    // What each index looked like, to compare against changes_since.
    struct State
    {
        std::vector<std::tuple<bool, DesignId>> leaves;
        std::vector<std::tuple<bool, FlatIndex, SignalDirection, SignalUse>> pins;
        std::vector<std::tuple<bool, bool, std::multiset<FlatIndex>>> nets;

        explicit State(const FlatConnectivity &flat)
        {
            for (const auto &leaf : flat.leaves())
                leaves.emplace_back(leaf.removed, leaf.design);
            for (const auto &pin : flat.pins())
                pins.emplace_back(pin.removed, pin.net, pin.direction, pin.use);
            for (FlatIndex net = 0; net < flat.nets().size(); ++net)
                nets.emplace_back(flat.nets()[net].removed, flat.nets()[net].supply,
                                  std::multiset<FlatIndex>(flat.net_pins(net).begin(), flat.net_pins(net).end()));
        }
    };

    template <typename T>
    void expect_reported(const std::vector<T> &before, const std::vector<T> &after, const std::vector<FlatIndex> &reported, const char *what)
    {
        for (FlatIndex at = 0; at < after.size(); ++at)
            if (at >= before.size() || before[at] != after[at])
                EXPECT_TRUE(std::ranges::binary_search(reported, at)) << what << " " << at << " changed but isn't reported";
    }
}

static void random_edits_match_a_rebuild(Netlist &n)
{
    auto patched = FlatConnectivity::build(n.root, n.top).value();
    int patched_steps = 0;
    for (int step = 0; step < 300; ++step)
    {
        const std::uint64_t since = n.root.change_log().end_sequence();
        const int edits = step % 10 == 0 ? 25 : 1 + step % 4;
        for (int e = 0; e < edits; ++e)
            n.edit();

        const State before(*patched);
        const std::uint64_t version = patched->version();
        ASSERT_TRUE(patched->update(n.root, n.root.change_log(), since)) << "step " << step;
        const FlatConnectivity::Changes changes = patched->changes_since(version);
        ASSERT_FALSE(changes.all);
        const State after(*patched);
        expect_reported(before.leaves, after.leaves, changes.leaves, "leaf");
        expect_reported(before.pins, after.pins, changes.pins, "pin");
        expect_reported(before.nets, after.nets, changes.nets, "net");
        EXPECT_EQ(patched->version() == version, changes.leaves.empty() && changes.pins.empty() && changes.nets.empty());

        const auto fresh = FlatConnectivity::build(n.root, n.top).value();
        ASSERT_EQ(difference(*patched, *fresh), "") << "step " << step;
        ++patched_steps;
    }
    EXPECT_EQ(patched_steps, 300);
}

TEST(FlatConnectivityUpdate, RandomEditsMatchARebuild)
{
    Netlist n(200);
    random_edits_match_a_rebuild(n);
}

TEST(FlatConnectivityUpdate, RandomEditsInABlockMatchARebuild)
{
    Netlist n(200);
    n.place_in_a_chip();
    random_edits_match_a_rebuild(n);
}

// Joining nets changes how segments merge: an update says it can't be
// patched, or leaves what a rebuild gives.
TEST(FlatConnectivityUpdate, RandomJoinsRebuildOrMatchARebuild)
{
    Netlist n(60);
    n.joins = true;
    auto flat = FlatConnectivity::build(n.root, n.top).value();
    int patched = 0, rebuilt = 0;
    for (int step = 0; step < 400; ++step)
    {
        const std::uint64_t since = n.root.change_log().end_sequence();
        n.edit();
        auto fresh = FlatConnectivity::build(n.root, n.top).value();
        if (flat->update(n.root, n.root.change_log(), since))
        {
            ++patched;
            ASSERT_EQ(difference(*flat, *fresh), "") << "step " << step;
        }
        else
        {
            ++rebuilt;
            flat = fresh;
        }
    }
    EXPECT_GT(patched, 0);
    EXPECT_GT(rebuilt, 0);
}

TEST(FlatConnectivityUpdate, ChangesSinceAnOldVersionAreTheirUnion)
{
    Netlist n(20);
    auto flat = FlatConnectivity::build(n.root, n.top).value();
    const std::uint64_t start = flat->version();
    std::set<FlatIndex> pins;
    for (int step = 0; step < 5; ++step)
    {
        const std::uint64_t since = n.root.change_log().end_sequence();
        const std::uint64_t version = flat->version();
        n.add_instance();
        ASSERT_TRUE(flat->update(n.root, n.root.change_log(), since));
        for (FlatIndex pin : flat->changes_since(version).pins)
            pins.insert(pin);
    }
    const FlatConnectivity::Changes all = flat->changes_since(start);
    EXPECT_EQ(std::set<FlatIndex>(all.pins.begin(), all.pins.end()), pins);
    EXPECT_TRUE(flat->changes_since(flat->version()).pins.empty());
}

TEST(FlatConnectivityUpdate, ARebuildReportsEverythingToOlderVersions)
{
    Netlist n(10);
    auto old = FlatConnectivity::build(n.root, n.top).value();
    const std::uint64_t since = n.root.change_log().end_sequence();
    n.add_instance();
    ASSERT_TRUE(old->update(n.root, n.root.change_log(), since));
    auto rebuilt = FlatConnectivity::build(n.root, n.top).value();
    rebuilt->succeed(*old);
    EXPECT_GT(rebuilt->version(), old->version());
    EXPECT_TRUE(rebuilt->changes_since(old->version()).all);
    EXPECT_FALSE(rebuilt->changes_since(rebuilt->version()).all);
}

TEST(FlatConnectivityUpdate, EditsOutsideTheWalkedSchematicsChangeNothing)
{
    Netlist n(10);
    auto flat = FlatConnectivity::build(n.root, n.top).value();
    const std::uint64_t since = n.root.change_log().end_sequence();
    const DesignId other = n.root.create_design(DesignData{.library = n.library, .name = "OTHER"});
    const SchematicId other_s = n.root.create_schematic(SchematicData{.design = other});
    const NetId net = n.root.create_net(NetData{.schematic = other_s, .name = "x"});
    const InstanceId instance = n.root.create_instance(InstanceData{.schematic = other_s, .name = "u", .reference_design = n.cells[0]});
    n.root.create_pin(PinData{.instance = instance, .name = "A", .net = net});
    n.root.create_port(PortData{.schematic = other_s, .name = "p", .net = net});
    const std::uint64_t version = flat->version();
    ASSERT_TRUE(flat->update(n.root, n.root.change_log(), since));
    EXPECT_EQ(flat->version(), version);
}

TEST(FlatConnectivityUpdate, RefusesWhatChangesHowSegmentsMerge)
{
    const auto refuses = [](auto &&edit) {
        Netlist n(10);
        // MID: one cell between ports I and O; TOP places it once.
        const DesignId mid = n.root.create_design(DesignData{.library = n.library, .name = "MID"});
        const SchematicId mid_s = n.root.create_schematic(SchematicData{.design = mid});
        const NetId i = n.root.create_net(NetData{.schematic = mid_s, .name = "I"});
        n.root.create_port(PortData{.schematic = mid_s, .name = "I", .direction = SignalDirection::INPUT, .net = i});
        const InstanceId cell = n.root.create_instance(InstanceData{.schematic = mid_s, .name = "c", .reference_design = n.cells[0]});
        n.root.create_pin(PinData{.instance = cell, .name = "A", .net = i});
        const InstanceId u_mid = n.root.create_instance(InstanceData{.schematic = n.top_s, .name = "u_mid", .reference_design = mid});
        const PinId mid_pin = n.root.create_pin(PinData{.instance = u_mid, .name = "I", .net = n.nets[1]});
        auto flat = FlatConnectivity::build(n.root, n.top).value();
        const std::uint64_t since = n.root.change_log().end_sequence();
        edit(n, mid, mid_s, cell, u_mid, mid_pin);
        return !flat->update(n.root, n.root.change_log(), since);
    };
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId, InstanceId, PinId) {
        n.root.create_port(PortData{.schematic = n.top_s, .name = "out", .direction = SignalDirection::OUTPUT});
    }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId, InstanceId, PinId mid_pin) {
        n.root.update_pin(mid_pin, InstanceId{}, n.nets[2], std::nullopt, std::nullopt, std::nullopt);
    }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId mid, SchematicId, InstanceId, InstanceId, PinId) {
        n.root.create_instance(InstanceData{.schematic = n.top_s, .name = "u_mid2", .reference_design = mid});
    }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId cell, InstanceId, PinId) { n.delete_instance(cell); }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId, InstanceId, PinId) {
        // Merged with u_mid's net through its port.
        n.root.delete_net(n.nets[1]);
    }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId, InstanceId, PinId) {
        // A cell's Design gains a Schematic.
        n.root.create_schematic(SchematicData{.design = n.cells[0]});
    }));
    EXPECT_TRUE(refuses([](Netlist &n, DesignId, SchematicId, InstanceId, InstanceId, PinId) { n.root.saturate_change_log(); }));
    // A leaf inside MID is patched like one in the top.
    EXPECT_FALSE(refuses([](Netlist &n, DesignId, SchematicId mid_s, InstanceId, InstanceId, PinId) {
        n.root.create_instance(InstanceData{.schematic = mid_s, .name = "c2", .reference_design = n.cells[1]});
    }));
}

TEST(FlatConnectivityUpdate, ANetNamedLikeAPortWithoutANetIsRefused)
{
    Netlist n(4);
    n.root.create_port(PortData{.schematic = n.top_s, .name = "q", .direction = SignalDirection::OUTPUT});
    auto flat = FlatConnectivity::build(n.root, n.top).value();
    const std::uint64_t since = n.root.change_log().end_sequence();
    n.root.create_net(NetData{.schematic = n.top_s, .name = "q"});
    EXPECT_FALSE(flat->update(n.root, n.root.change_log(), since));
}
