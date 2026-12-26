#include "../database.hpp"
#include "../flat_connectivity.hpp"
#include <gtest/gtest.h>

#include <algorithm>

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
