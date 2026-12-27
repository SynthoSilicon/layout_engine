#include "../database.hpp"
#include "../flat_connectivity.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <set>

using namespace le;

namespace
{
    // INV: a cell (Abstract only) with terminals A (INPUT), Z (OUTPUT),
    //   VDD (POWER), VSS (GROUND).
    // MID: ports IN, OUT; u1 INV A->in Z->n_mid; u2 INV A->n_mid Z->out.
    // FT: ports I and O both on net t (a feedthrough); u_buf INV A->t.
    // STUB: a Schematic with a port and no Instances.
    // TOP: ports a (INPUT), y (OUTPUT), vdd (POWER);
    //   u_mid1 MID IN->a OUT->w3; u_mid2 MID IN->w3 OUT->y;
    //   u_inv INV A->y Z->z VDD->vdd; u_ft FT I->x O->b;
    //   u_stub STUB P->b; p0 (placeholder) X->a.
    struct Fixture
    {
        Root root;
        LibraryId library;
        DesignId inv, mid, ft, stub, top;
        SchematicId mid_s, ft_s, stub_s, top_s;
        InstanceId u1, u2, u_buf, u_mid1, u_mid2, u_inv, u_ft, u_stub, p0;
        NetId in, n_mid, out, t, a, w3, y, z, vdd, x, b;
        PortId port_a, port_y, port_vdd;

        Fixture()
        {
            library = root.create_library(LibraryData{.name = "lib"});
            inv = design("INV");
            const AbstractId inv_abstract = root.create_abstract(AbstractData{.design = inv});
            root.create_terminal(TerminalData{.abstract = inv_abstract, .name = "A", .direction = SignalDirection::INPUT});
            root.create_terminal(TerminalData{.abstract = inv_abstract, .name = "Z", .direction = SignalDirection::OUTPUT});
            root.create_terminal(TerminalData{.abstract = inv_abstract, .name = "VDD", .direction = SignalDirection::INOUT, .use = SignalUse::POWER});
            root.create_terminal(TerminalData{.abstract = inv_abstract, .name = "VSS", .direction = SignalDirection::INOUT, .use = SignalUse::GROUND});

            mid = design("MID");
            mid_s = root.create_schematic(SchematicData{.design = mid});
            in = net(mid_s, "in");
            n_mid = net(mid_s, "n_mid");
            out = net(mid_s, "out");
            port(mid_s, "IN", SignalDirection::INPUT, in);
            port(mid_s, "OUT", SignalDirection::OUTPUT, out);
            u1 = instance(mid_s, "u1", inv, {{"A", in}, {"Z", n_mid}});
            u2 = instance(mid_s, "u2", inv, {{"A", n_mid}, {"Z", out}});

            ft = design("FT");
            ft_s = root.create_schematic(SchematicData{.design = ft});
            t = net(ft_s, "t");
            port(ft_s, "I", SignalDirection::INPUT, t);
            port(ft_s, "O", SignalDirection::OUTPUT, t);
            u_buf = instance(ft_s, "u_buf", inv, {{"A", t}});

            stub = design("STUB");
            stub_s = root.create_schematic(SchematicData{.design = stub});
            port(stub_s, "P", SignalDirection::INPUT, net(stub_s, "P"));

            top = design("TOP");
            top_s = root.create_schematic(SchematicData{.design = top});
            a = net(top_s, "a");
            w3 = net(top_s, "w3");
            y = net(top_s, "y");
            z = net(top_s, "z");
            vdd = net(top_s, "vdd");
            x = net(top_s, "x");
            b = net(top_s, "b");
            port_a = port(top_s, "a", SignalDirection::INPUT, a);
            port_y = port(top_s, "y", SignalDirection::OUTPUT, y);
            port_vdd = root.create_port(PortData{.schematic = top_s, .name = "vdd", .direction = SignalDirection::INOUT, .use = SignalUse::POWER, .net = vdd});
            u_mid1 = instance(top_s, "u_mid1", mid, {{"IN", a}, {"OUT", w3}});
            u_mid2 = instance(top_s, "u_mid2", mid, {{"IN", w3}, {"OUT", y}});
            u_inv = instance(top_s, "u_inv", inv, {{"A", y}, {"Z", z}, {"VDD", vdd}});
            u_ft = instance(top_s, "u_ft", ft, {{"I", x}, {"O", b}});
            u_stub = instance(top_s, "u_stub", stub, {{"P", b}});
            p0 = instance(top_s, "p0", DesignId{}, {{"X", a}});
        }

        DesignId design(const std::string &name) { return root.create_design(DesignData{.library = library, .name = name}); }
        NetId net(SchematicId schematic, const std::string &name) { return root.create_net(NetData{.schematic = schematic, .name = name}); }
        PortId port(SchematicId schematic, const std::string &name, SignalDirection direction, NetId on)
        {
            return root.create_port(PortData{.schematic = schematic, .name = name, .direction = direction, .net = on});
        }
        InstanceId instance(SchematicId schematic, const std::string &name, DesignId design, std::vector<std::pair<std::string, NetId>> pins)
        {
            const InstanceId id = root.create_instance(InstanceData{.schematic = schematic, .name = name, .reference_design = design});
            for (const auto &[pin, on] : pins)
                root.create_pin(PinData{.instance = id, .name = pin, .net = on});
            return id;
        }
        PinId pin(InstanceId instance, const std::string &name) const { return root.get_pin_by_name(instance, name); }

        std::shared_ptr<const FlatConnectivity> build(const ConnectivityOptions &options = {}) const
        {
            auto built = FlatConnectivity::build(root, top, options);
            EXPECT_TRUE(built.has_value()) << (built ? "" : built.error());
            return built ? *built : nullptr;
        }
    };

    using FlatIndex = FlatConnectivity::Index;
    constexpr FlatIndex none = FlatConnectivity::none;

    // The leaf pins of `net` as their occurrences.
    std::vector<OccurrenceOf<PinId>> net_pins(const FlatConnectivity &flat, FlatIndex net)
    {
        std::vector<OccurrenceOf<PinId>> pins;
        for (FlatIndex pin : flat.net_pins(net))
            pins.push_back(flat.pin_occurrence(pin));
        std::ranges::sort(pins);
        return pins;
    }

    std::vector<OccurrenceOf<NetId>> net_segments(const FlatConnectivity &flat, FlatIndex net)
    {
        std::vector<OccurrenceOf<NetId>> segments;
        for (const FlatConnectivity::Segment &segment : flat.segments(net))
            segments.push_back(flat.segment_occurrence(segment));
        return segments;
    }

    template <typename IdT>
    OccurrenceOf<IdT> at(IdT id, std::vector<InstanceId> path = {})
    {
        return {.id = id, .occurrence = {.path = std::move(path)}};
    }
}

TEST(FlatConnectivity, WalksIntoSchematicsWithInstancesAndStopsAtLeaves)
{
    Fixture f;
    const auto flat = f.build();
    // Top, u_mid1, u_mid2, u_ft; STUB has no Instances, so u_stub is a leaf.
    ASSERT_EQ(flat->hiers().size(), 4u);
    EXPECT_EQ(flat->hiers()[0].schematic, f.top_s);
    EXPECT_EQ(flat->hier({.path = {f.u_mid2}}), 2u);
    EXPECT_EQ(flat->hiers()[2].depth, 1u);
    EXPECT_EQ(flat->path(2), Occurrence{.path = {f.u_mid2}});
    EXPECT_EQ(flat->hier({.path = {f.u_inv}}), none);

    // u_mid1/u1, u_mid1/u2, u_mid2/u1, u_mid2/u2, u_inv, u_stub, p0, u_ft/u_buf.
    EXPECT_EQ(flat->leaves().size(), 8u);
    for (const OccurrenceOf<InstanceId> &leaf : {at(f.u1, {f.u_mid1}), at(f.u1, {f.u_mid2}), at(f.u_inv), at(f.u_stub), at(f.p0), at(f.u_buf, {f.u_ft})})
    {
        const FlatIndex index = flat->leaf(leaf);
        ASSERT_NE(index, none);
        EXPECT_EQ(flat->leaf_occurrence(index), leaf);
    }
    EXPECT_EQ(flat->leaf(at(f.u_mid1)), none);
    EXPECT_FALSE(flat->leaves()[flat->leaf(at(f.p0))].design.valid());
}

TEST(FlatConnectivity, MergesNetsThroughHierarchicalPinsAndPorts)
{
    Fixture f;
    const auto flat = f.build();
    const FlatIndex w3 = flat->net(at(f.w3));
    ASSERT_NE(w3, none);
    EXPECT_EQ(flat->net(at(f.out, {f.u_mid1})), w3);
    EXPECT_EQ(flat->net(at(f.in, {f.u_mid2})), w3);
    EXPECT_EQ(net_segments(*flat, w3), (std::vector{at(f.w3), at(f.out, {f.u_mid1}), at(f.in, {f.u_mid2})}));
    EXPECT_EQ(net_pins(*flat, w3), (std::vector{at(f.pin(f.u1, "A"), {f.u_mid2}), at(f.pin(f.u2, "Z"), {f.u_mid1})}));
    EXPECT_TRUE(flat->net_ports(w3).empty());

    // Each occurrence of MID has its own n_mid.
    const FlatIndex n_mid1 = flat->net(at(f.n_mid, {f.u_mid1})), n_mid2 = flat->net(at(f.n_mid, {f.u_mid2}));
    EXPECT_NE(n_mid1, n_mid2);
    EXPECT_EQ(net_pins(*flat, n_mid2), (std::vector{at(f.pin(f.u1, "Z"), {f.u_mid2}), at(f.pin(f.u2, "A"), {f.u_mid2})}));
    EXPECT_EQ(flat->net_occurrence(n_mid2), at(f.n_mid, {f.u_mid2}));
}

TEST(FlatConnectivity, CanonicalSegmentIsTheHighestThenTheFirstByName)
{
    Fixture f;
    const auto flat = f.build();
    // FT's I and O share t, joining the top's x and b; b sorts first.
    const FlatIndex joined = flat->net(at(f.x));
    EXPECT_EQ(flat->net(at(f.b)), joined);
    EXPECT_EQ(flat->net(at(f.t, {f.u_ft})), joined);
    EXPECT_EQ(flat->net_occurrence(joined), at(f.b));
    EXPECT_EQ(flat->segments(joined).front().net, f.b);
    EXPECT_EQ(flat->segments(joined).size(), 3u);
    // u_buf/A and the STUB leaf's P.
    EXPECT_EQ(net_pins(*flat, joined).size(), 2u);
}

TEST(FlatConnectivity, JoinedNetsAreOneNetNamedByItsPort)
{
    Fixture f;
    const NetId first = f.net(f.top_s, "a0"), last = f.net(f.top_s, "zz");
    const auto join = [&](NetId net, NetId to) { f.root.update_net(net, SchematicId{}, std::nullopt, to, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt); };
    join(f.z, last); // neither is a port's: the first by name
    join(f.y, first);
    join(f.n_mid, f.in); // inside MID, so in both of its placements
    const auto flat = f.build();
    EXPECT_EQ(flat->net(at(f.z)), flat->net(at(last)));
    EXPECT_EQ(flat->net_occurrence(flat->net(at(f.z))), at(f.z));
    // a0 sorts first, but y is a port's net.
    EXPECT_EQ(flat->net(at(first)), flat->net(at(f.y)));
    EXPECT_EQ(flat->net_occurrence(flat->net(at(first))), at(f.y));
    EXPECT_EQ(flat->net(at(f.n_mid, {f.u_mid1})), flat->net(at(f.a)));
    EXPECT_EQ(flat->net(at(f.n_mid, {f.u_mid2})), flat->net(at(f.w3)));
    EXPECT_NE(flat->net(at(f.a)), flat->net(at(f.w3)));

    // A loop of joins, and one to a deleted net.
    join(last, f.z);
    f.root.delete_net(first);
    const auto after = f.build();
    EXPECT_EQ(after->net(at(f.z)), after->net(at(last)));
    EXPECT_EQ(after->segments(after->net(at(f.y))).size(), 2u); // with u_mid2's out
}

TEST(FlatConnectivity, TopPortsAndPlaceholderPinsAreOnTheirNets)
{
    Fixture f;
    const auto flat = f.build();
    const FlatIndex a = flat->net(at(f.a));
    ASSERT_EQ(flat->net_ports(a).size(), 1u);
    EXPECT_EQ(flat->ports()[flat->net_ports(a).front()].port, f.port_a);
    EXPECT_EQ(flat->port(f.port_a), flat->net_ports(a).front());
    EXPECT_EQ(flat->ports()[flat->port(f.port_a)].direction, SignalDirection::INPUT);
    EXPECT_EQ(net_pins(*flat, a), (std::vector{at(f.pin(f.u1, "A"), {f.u_mid1}), at(f.pin(f.p0, "X"))}));
}

TEST(FlatConnectivity, LeafPinDirectionIsThePinsElseItsCellsTerminalElseItsPort)
{
    Fixture f;
    const InstanceId u_dir = f.root.create_instance(InstanceData{.schematic = f.top_s, .name = "u_dir", .reference_design = f.inv});
    f.root.create_pin(PinData{.instance = u_dir, .name = "Z", .direction = SignalDirection::OUTPUT, .net = f.z});
    const auto flat = f.build();
    const FlatIndex z = flat->pin(at(f.pin(u_dir, "Z")));
    ASSERT_NE(z, none);
    EXPECT_EQ(flat->pins()[z].direction, SignalDirection::OUTPUT);
    EXPECT_EQ(flat->pins()[z].net, flat->net(at(f.z)));
    // The STUB leaf has a Schematic: its Port says.
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(f.u_stub, "P")))].direction, SignalDirection::INPUT);
    // A cell has no Schematic: INV's LEF Terminals say.
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(f.u_inv, "A")))].direction, SignalDirection::INPUT);
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(f.u_inv, "Z")))].direction, SignalDirection::OUTPUT);
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(f.u_inv, "VDD")))].use, SignalUse::POWER);
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(f.p0, "X")))].direction, SignalDirection::NONE);
    // A hierarchical Instance's Pin isn't a leaf pin.
    EXPECT_EQ(flat->pin(at(f.pin(f.u_mid1, "IN"))), none);
    EXPECT_EQ(flat->pin(at(f.pin(f.u1, "A"), {f.u_ft})), none);
}

TEST(FlatConnectivity, ASupplyPortMakesItsNetASupply)
{
    Fixture f;
    const auto flat = f.build();
    EXPECT_TRUE(flat->nets()[flat->net(at(f.vdd))].supply);
    EXPECT_FALSE(flat->nets()[flat->net(at(f.w3))].supply);
}

TEST(FlatConnectivity, ALeafPinsUseMakesItsNetASupply)
{
    Fixture f;
    // A cell netlist stub: its Schematic's VSS Port is a ground.
    const DesignId tap = f.design("TAP");
    const SchematicId tap_s = f.root.create_schematic(SchematicData{.design = tap});
    f.root.create_port(PortData{.schematic = tap_s, .name = "VSS", .direction = SignalDirection::INOUT, .use = SignalUse::GROUND,
                                .net = f.net(tap_s, "VSS")});
    const NetId gnd = f.net(f.top_s, "gnd");
    const InstanceId u_tap = f.instance(f.top_s, "u_tap", tap, {{"VSS", gnd}});
    // So is INV's VSS Terminal.
    const NetId lef_gnd = f.net(f.top_s, "lef_gnd");
    f.root.create_pin(PinData{.instance = f.u_inv, .name = "VSS", .net = lef_gnd});
    const auto flat = f.build();
    EXPECT_EQ(flat->pins()[flat->pin(at(f.pin(u_tap, "VSS")))].use, SignalUse::GROUND);
    EXPECT_TRUE(flat->nets()[flat->net(at(gnd))].supply);
    EXPECT_TRUE(flat->nets()[flat->net(at(lef_gnd))].supply);
}

TEST(FlatConnectivity, LeafDesignsAreNotWalkedInto)
{
    Fixture f;
    const auto flat = f.build({.leaf_designs = {f.mid}});
    EXPECT_EQ(flat->hier({.path = {f.u_mid1}}), none);
    const FlatIndex leaf = flat->leaf(at(f.u_mid1));
    ASSERT_NE(leaf, none);
    EXPECT_EQ(flat->leaves()[leaf].design, f.mid);
    // Its pins take their direction from MID's Ports.
    const FlatIndex out = flat->pin(at(f.pin(f.u_mid1, "OUT")));
    EXPECT_EQ(flat->pins()[out].direction, SignalDirection::OUTPUT);
    EXPECT_EQ(net_pins(*flat, flat->net(at(f.w3))), (std::vector{at(f.pin(f.u_mid1, "OUT")), at(f.pin(f.u_mid2, "IN"))}));
}

TEST(FlatConnectivity, RejectsADesignWithoutSchematicOrInsideItself)
{
    Fixture f;
    EXPECT_FALSE(FlatConnectivity::build(f.root, f.inv).has_value());
    f.instance(f.mid_s, "loop", f.mid, {});
    const auto built = FlatConnectivity::build(f.root, f.top);
    ASSERT_FALSE(built.has_value());
    EXPECT_NE(built.error().find("MID"), std::string::npos);
}

TEST(FlatConnectivity, StaleOccurrencesAreNotFound)
{
    Fixture f;
    const auto flat = f.build();
    EXPECT_EQ(flat->net(at(f.n_mid)), none);
    EXPECT_EQ(flat->net(at(f.w3, {f.u_mid1})), none);
    EXPECT_EQ(flat->leaf(at(f.u1, {f.u_inv})), none);
    EXPECT_EQ(flat->port(PortId{}), none);
}

namespace
{
    // Random Designs in levels, each with Instances of the cells and of the
    // Designs a level below it: ports with and without a Net, two on one,
    // Nets joined by joined_to, pins on no Net, on a deleted one or in another
    // order, placeholders, and new objects in deleted ones' places.
    struct RandomHierarchy
    {
        Root root;
        std::mt19937 rng;
        LibraryId library;
        std::vector<DesignId> cells;
        std::vector<std::vector<DesignId>> levels;
        DesignId top;

        std::size_t below(std::size_t end) { return std::uniform_int_distribution<std::size_t>(0, end - 1)(rng); }
        bool chance(double p) { return std::uniform_real_distribution<>(0, 1)(rng) < p; }

        RandomHierarchy(unsigned seed, int instances, int top_instances) : rng(seed)
        {
            library = root.create_library(LibraryData{.name = "lib"});
            // Pins known by Terminals, by Ports, by both (which differ), by neither.
            for (int kind = 0; kind < 4; ++kind)
            {
                cells.push_back(root.create_design(DesignData{.library = library, .name = "CELL" + std::to_string(kind)}));
                const AbstractId abstract = kind % 2 ? root.create_abstract(AbstractData{.design = cells.back()}) : AbstractId{};
                const SchematicId schematic = kind >= 2 ? root.create_schematic(SchematicData{.design = cells.back()}) : SchematicId{};
                for (int pin = 0; pin < 4; ++pin)
                {
                    const std::string name = "P" + std::to_string(pin);
                    if (abstract.valid() && pin != 3)
                        root.create_terminal(TerminalData{.abstract = abstract,
                                                          .name = name,
                                                          .direction = pin == 0 ? SignalDirection::OUTPUT : SignalDirection::INPUT,
                                                          .use = pin == 2 ? std::optional(SignalUse::POWER) : std::nullopt});
                    if (schematic.valid())
                        root.create_port(PortData{.schematic = schematic, .name = name, .direction = SignalDirection::INOUT});
                }
            }
            for (const int designs : {3, 3, 1})
            {
                std::vector<DesignId> level;
                for (int at = 0; at < designs; ++at)
                    level.push_back(design("L" + std::to_string(levels.size()) + "_" + std::to_string(at), levels.size() == 2 ? top_instances : instances));
                levels.push_back(level);
            }
            top = levels.back().front();
        }

        DesignId design(const std::string &name, int instances)
        {
            const DesignId id = root.create_design(DesignData{.library = library, .name = name});
            const SchematicId schematic = root.create_schematic(SchematicData{.design = id});
            std::vector<NetId> nets;
            const auto add_net = [&](const std::string &net) {
                nets.push_back(root.create_net(NetData{.schematic = schematic, .name = net, .use = chance(0.02) ? std::optional(SignalUse::GROUND) : std::nullopt}));
            };
            for (int at = 0; at < instances; ++at)
                add_net("n" + std::to_string(below(1'000'000)) + "_" + std::to_string(at));
            for (int port = 0; port < 4; ++port)
            {
                const std::string port_name = "P" + std::to_string(port);
                if (chance(0.5))
                    add_net(port_name);
                root.create_port(PortData{.schematic = schematic, .name = port_name, .net = chance(0.7) ? nets[below(nets.size())] : NetId{}});
            }
            for (int at = 0; at < instances; ++at)
            {
                const std::size_t kind = below(std::max(20, instances / 25));
                const DesignId of = kind == 0                      ? DesignId{}
                                    : kind < 3 && !levels.empty() ? levels.back()[below(levels.back().size())]
                                                                  : cells[below(cells.size())];
                const InstanceId instance = root.create_instance(InstanceData{.schematic = schematic, .name = "u" + std::to_string(at), .reference_design = of});
                std::vector<int> pins{0, 1, 2, 3, 4};
                if (chance(0.2))
                    std::ranges::shuffle(pins, rng);
                pins.resize(below(pins.size() + 1));
                for (const int pin : pins)
                    root.create_pin(PinData{.instance = instance,
                                            .name = "P" + std::to_string(pin),
                                            .direction = chance(0.1) ? std::optional(SignalDirection::INOUT) : std::nullopt,
                                            .net = chance(0.1) ? NetId{} : nets[below(nets.size())]});
            }
            for (const NetId net : nets)
                if (const NetId other = nets[below(nets.size())]; chance(0.05) && other != net)
                    root.update_net(net, SchematicId{}, std::nullopt, other, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
            for (int at = 0; at < instances / 10; ++at)
                if (const NetId net = nets[below(nets.size())]; root.get_net(net))
                    root.delete_net(net);
            for (int at = 0; at < instances / 20; ++at)
                add_net("late" + std::to_string(at));
            return id;
        }
    };

    // The same connectivity, worked out object by object from what the header
    // says, with sets of occurrences.
    struct Expected
    {
        const Root &root;
        std::map<OccurrenceOf<NetId>, OccurrenceOf<NetId>> parent;
        std::map<OccurrenceOf<PinId>, InstanceId> pins;
        std::size_t leaves = 0;

        Expected(const Root &r, DesignId top) : root(r) { walk(root.get_design_schematic(top), {}); }

        OccurrenceOf<NetId> find(OccurrenceOf<NetId> net)
        {
            OccurrenceOf<NetId> &above = parent.at(net);
            return above == net ? net : above = find(above);
        }
        NetId port_net(SchematicId schematic, const std::string &name) const
        {
            const PortData *port = root.get_port(root.get_port_by_name(schematic, name));
            return !port ? NetId{} : root.get_net(port->net) ? port->net : root.get_net_by_name(schematic, name);
        }
        void walk(SchematicId schematic, std::vector<InstanceId> path)
        {
            for (const NetId net : root.get_schematic_nets(schematic))
                parent.emplace(at(net, path), at(net, path));
            for (const NetId net : root.get_schematic_nets(schematic))
                if (const NetId other = root.get_net(net)->joined_to; root.get_net(other))
                    parent[find(at(net, path))] = find(at(other, path));
            for (const InstanceId instance : root.get_schematic_instances(schematic))
            {
                const DesignId design = root.get_instance(instance)->reference_design;
                const SchematicId inner = design.valid() ? root.get_design_schematic(design) : SchematicId{};
                if (!inner.valid() || root.get_schematic_instances(inner).empty())
                {
                    ++leaves;
                    for (const PinId pin : root.get_instance_pins(instance))
                        pins.emplace(at(pin, path), instance);
                    continue;
                }
                std::vector<InstanceId> inner_path = path;
                inner_path.push_back(instance);
                walk(inner, inner_path);
                for (const PinId id : root.get_instance_pins(instance))
                {
                    const PinData *pin = root.get_pin(id);
                    const NetId port = port_net(inner, pin->name);
                    if (root.get_net(pin->net) && port.valid())
                        parent[find(at(pin->net, path))] = find(at(port, inner_path));
                }
            }
        }
    };

    void expect_matches(const RandomHierarchy &design)
    {
        const Root &root = design.root;
        const auto flat = *FlatConnectivity::build(root, design.top);
        Expected expected(root, design.top);
        ASSERT_EQ(flat->leaves().size(), expected.leaves);
        ASSERT_EQ(flat->pins().size(), expected.pins.size());
        for (FlatIndex leaf = 0; leaf < flat->leaves().size(); ++leaf)
            ASSERT_EQ(flat->leaf(flat->leaf_occurrence(leaf)), leaf);

        // An occurrence's leaves and children are consecutive, in the order of
        // its Schematic's Instances.
        FlatIndex leaf = 0, child = 1;
        for (FlatIndex hier = 0; hier < flat->hiers().size(); ++hier)
            for (const InstanceId instance : root.get_schematic_instances(flat->hiers()[hier].schematic))
                if (child < flat->hiers().size() && flat->hiers()[child].instance == instance && flat->hiers()[child].parent == hier)
                    ++child;
                else
                {
                    ASSERT_LT(leaf, flat->leaves().size());
                    ASSERT_EQ(flat->leaves()[leaf].instance, instance);
                    ASSERT_EQ(flat->leaves()[leaf++].hier, hier);
                }

        // A net's segments are exactly one set, each found by its occurrence.
        std::map<OccurrenceOf<NetId>, FlatIndex> net_of_set;
        std::vector<std::size_t> segments(flat->nets().size(), 0);
        std::vector<char> supply(flat->nets().size(), 0);
        const auto is_supply = [](std::optional<SignalUse> use) { return use == SignalUse::POWER || use == SignalUse::GROUND; };
        for (const auto &[net, unused] : expected.parent)
        {
            const FlatIndex found = flat->net(net);
            ASSERT_NE(found, none);
            ASSERT_EQ(net_of_set.try_emplace(expected.find(net), found).first->second, found);
            ++segments[found];
            supply[found] |= is_supply(root.get_net(net.id)->use);
        }
        ASSERT_EQ(net_of_set.size(), flat->nets().size());

        std::vector<std::size_t> pins(flat->nets().size(), 0);
        for (const auto &[occurrence, instance] : expected.pins)
        {
            const FlatIndex found = flat->pin(occurrence);
            ASSERT_NE(found, none);
            const FlatConnectivity::Pin &pin = flat->pins()[found];
            const PinData *data = root.get_pin(occurrence.id);
            const OccurrenceOf<InstanceId> leaf{.id = instance, .occurrence = occurrence.occurrence};
            ASSERT_EQ(pin.leaf, flat->leaf(leaf));
            ASSERT_EQ(flat->pin_occurrence(found), occurrence);
            const FlatIndex net = root.get_net(data->net) ? flat->net({.id = data->net, .occurrence = occurrence.occurrence}) : none;
            ASSERT_EQ(pin.net, net);

            const DesignId cell = root.get_instance(instance)->reference_design;
            const TerminalData *terminal = nullptr;
            const PortData *port = nullptr;
            if (cell.valid())
            {
                if (const AbstractId abstract = root.get_design_abstract(cell); abstract.valid())
                    terminal = root.get_terminal(root.get_terminal_by_name(abstract, data->name));
                if (const SchematicId schematic = root.get_design_schematic(cell); schematic.valid())
                    port = root.get_port(root.get_port_by_name(schematic, data->name));
            }
            ASSERT_EQ(pin.direction, data->direction ? *data->direction : terminal ? terminal->direction : port ? port->direction : SignalDirection::NONE);
            ASSERT_EQ(pin.use, terminal ? terminal->use.value_or(SignalUse::SIGNAL) : port ? port->use.value_or(SignalUse::SIGNAL) : SignalUse::SIGNAL);
            if (net != none)
            {
                ++pins[net];
                supply[net] |= is_supply(pin.use);
            }
        }
        for (FlatIndex net = 0; net < flat->nets().size(); ++net)
        {
            ASSERT_EQ(flat->segments(net).size(), segments[net]);
            ASSERT_EQ(flat->segments(net).front(), flat->nets()[net].canonical);
            ASSERT_EQ(flat->net_pins(net).size(), pins[net]);
            ASSERT_EQ(flat->nets()[net].supply, supply[net] != 0);
            for (const FlatIndex pin : flat->net_pins(net))
                ASSERT_EQ(flat->pins()[pin].net, net);
            for (const FlatConnectivity::Segment &segment : flat->segments(net))
                ASSERT_EQ(flat->net(segment.hier, segment.net), net);
            for (const FlatConnectivity::Segment &segment : flat->segments(net))
                ASSERT_LE(flat->hiers()[flat->nets()[net].canonical.hier].depth, flat->hiers()[segment.hier].depth);
        }

        // An object of one Schematic isn't in an occurrence of another.
        for (FlatIndex hier = 0; hier < std::min<std::size_t>(flat->hiers().size(), 8); ++hier)
            for (const FlatConnectivity::Hier &other : flat->hiers().first(std::min<std::size_t>(flat->hiers().size(), 8)))
                if (other.schematic != flat->hiers()[hier].schematic)
                {
                    const Occurrence path = flat->path(hier);
                    for (const NetId net : root.get_schematic_nets(other.schematic))
                    {
                        ASSERT_EQ(flat->net({.id = net, .occurrence = path}), none);
                        ASSERT_EQ(flat->net(hier, net), none);
                    }
                    for (const InstanceId instance : root.get_schematic_instances(other.schematic))
                    {
                        ASSERT_EQ(flat->leaf({.id = instance, .occurrence = path}), none);
                        for (const PinId pin : root.get_instance_pins(instance))
                            ASSERT_EQ(flat->pin({.id = pin, .occurrence = path}), none);
                    }
                }
    }
}

// same_net() says of any two segments what a snapshot does, with a leaf set too.
TEST(FlatConnectivity, SameNetAgreesWithTheSnapshot)
{
    std::size_t same = 0, apart = 0;
    for (unsigned seed = 0; seed < 40; ++seed)
    {
        SCOPED_TRACE(seed);
        const RandomHierarchy design(seed, 25, 25);
        const DesignId leaf = design.levels[0][0];
        for (const bool with_leaf : {false, true})
        {
            const auto flat = *FlatConnectivity::build(design.root, design.top, {.leaf_designs = with_leaf ? std::vector{leaf} : std::vector<DesignId>{}});
            const std::function<bool(DesignId)> is_leaf = [&](DesignId id) { return id == leaf; };
            std::mt19937 rng(seed);
            std::vector<FlatConnectivity::Segment> segments;
            for (FlatIndex net = 0; net < flat->nets().size(); ++net)
                segments.insert(segments.end(), flat->segments(net).begin(), flat->segments(net).end());
            for (int tries = 0; tries < 300; ++tries)
            {
                // Half of them near each other, so most of those are one net.
                const std::size_t a = rng() % segments.size();
                const std::size_t b = tries % 2 ? std::min(a + rng() % 4, segments.size() - 1) : rng() % segments.size();
                const bool expected = flat->net(segments[a].hier, segments[a].net) == flat->net(segments[b].hier, segments[b].net);
                ASSERT_EQ(same_net(design.root, flat->segment_occurrence(segments[a]), flat->segment_occurrence(segments[b]),
                                   with_leaf ? is_leaf : std::function<bool(DesignId)>{}),
                          expected);
                ++(expected ? same : apart);
            }
        }
    }
    EXPECT_GT(same, 1000u);
    EXPECT_GT(apart, 1000u);
}

TEST(FlatConnectivity, SameNetOfNoNetIsFalse)
{
    Fixture f;
    EXPECT_FALSE(same_net(f.root, at(f.a), at(NetId{})));
    EXPECT_FALSE(same_net(f.root, at(NetId{}), at(NetId{})));
    EXPECT_TRUE(same_net(f.root, at(f.x), at(f.b)));
    EXPECT_FALSE(same_net(f.root, at(f.x), at(f.b), [&](DesignId design) { return design == f.ft; }));
}

TEST(FlatConnectivity, RandomHierarchiesMatchTheirDefinition)
{
    for (unsigned seed = 0; seed < 40; ++seed)
    {
        SCOPED_TRACE(seed);
        expect_matches(RandomHierarchy(seed, 25, 25));
        if (HasFatalFailure())
            return;
    }
}

// Large enough that the build's parts run in parallel.
TEST(FlatConnectivity, ALargeHierarchyMatchesItsDefinition)
{
    expect_matches(RandomHierarchy(1, 60, 6000));
}
