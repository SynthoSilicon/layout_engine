// read_spef and write_spef on a netlist with a net that crosses hierarchy:
// names, pins, ports, couplings, replacing, scales, a block below an
// instance, undo, and written files that read back the same. The SPEF
// texts are written for these tests.

#include "session_test.hpp"
#include "../../test_support/scratch_dir.hpp"
#include "../edit_ops.hpp"

#include <algorithm>
#include <fmt/format.h>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    constexpr double fF = 1e-15;

    using Names = std::vector<std::string>;

    // TOP: Port in -> net in -> u1 (BUF) -> net n1 -> m1 (MID) -> net n2 ->
    // m2 (MID) -> net out -> Port out. MID: Port I -> net i -> b1 (BUF) ->
    // net w -> "b/2" (BUF) -> net o -> Port O. So n1 is also m1/i, and n2
    // m1/o and m2/i.
    struct Spef : le::test::SessionTest
    {
        le::SchematicId top;

        Spef()
        {
            le::WriteView view = write();
            const le::LibraryId library = view.create_library({.name = "lib"}).value();
            const le::DesignId buf = view.create_design({.library = library, .name = "BUF"}).value();
            const le::AbstractId abstract = view.create_abstract({.design = buf}).value();
            view.create_terminal({.abstract = abstract, .name = "A", .direction = le::SignalDirection::INPUT}).value();
            view.create_terminal({.abstract = abstract, .name = "Z", .direction = le::SignalDirection::OUTPUT}).value();
            const auto instance = [&](le::SchematicId in, const std::string &name, le::DesignId of, const std::string &from_pin, le::NetId from,
                                      const std::string &to_pin, le::NetId to) {
                const le::InstanceId id = view.create_instance({.schematic = in, .name = name, .reference_design = of}).value();
                view.create_pin({.instance = id, .name = from_pin, .net = from}).value();
                view.create_pin({.instance = id, .name = to_pin, .net = to}).value();
            };

            const le::DesignId mid = view.create_design({.library = library, .name = "MID"}).value();
            const le::SchematicId ms = view.create_schematic({.design = mid}).value();
            const auto i = view.create_net({.schematic = ms, .name = "i"}).value(), w = view.create_net({.schematic = ms, .name = "w"}).value(),
                       o = view.create_net({.schematic = ms, .name = "o"}).value();
            view.create_port({.schematic = ms, .name = "I", .direction = le::SignalDirection::INPUT, .net = i}).value();
            view.create_port({.schematic = ms, .name = "O", .direction = le::SignalDirection::OUTPUT, .net = o}).value();
            instance(ms, "b1", buf, "A", i, "Z", w);
            instance(ms, "b/2", buf, "A", w, "Z", o);

            const le::DesignId design = view.create_design({.library = library, .name = "TOP"}).value();
            top = view.create_schematic({.design = design}).value();
            const auto in = view.create_net({.schematic = top, .name = "in"}).value(), n1 = view.create_net({.schematic = top, .name = "n1"}).value(),
                       n2 = view.create_net({.schematic = top, .name = "n2"}).value(), out = view.create_net({.schematic = top, .name = "out"}).value();
            view.create_port({.schematic = top, .name = "in", .direction = le::SignalDirection::INPUT, .net = in}).value();
            view.create_port({.schematic = top, .name = "out", .direction = le::SignalDirection::OUTPUT, .net = out}).value();
            instance(top, "u1", buf, "A", in, "Z", n1);
            instance(top, "m1", mid, "I", n1, "O", n2);
            instance(top, "m2", mid, "I", n2, "O", out);
            view.set_current_schematic(top);
        }

        std::string file(const std::string &name, const std::string &text)
        {
            const std::string path = le::test::scratch_path(name);
            std::ofstream(path, std::ios::binary) << text;
            return path;
        }
        std::expected<le::SpefReport, std::string> read_text(const std::string &text, const le::SpefReadOptions &options = {})
        {
            return write().read_spef(file("in.spef", text), options);
        }
        std::string written(le::RcCornerId corner)
        {
            const std::string path = le::test::scratch_path("out.spef");
            const auto done = write().write_spef(path, corner);
            EXPECT_TRUE(done.has_value()) << done.error();
            std::stringstream text;
            text << std::ifstream(path, std::ios::binary).rdbuf();
            return text.str();
        }

        // The one object at `corner` for the net token names, or an invalid id.
        le::NetParasiticsId id(const std::string &net, le::RcCornerId corner)
        {
            const le::ReadView view = read();
            le::NetParasiticsId found;
            for (const le::NetParasiticsId candidate : view.root().get_rc_corner_net_parasitics(corner))
            {
                const auto &reference = view.root().get_net_parasitics(candidate)->net;
                if (view.format_token(reference.id, reference.occurrence) != "net:" + net)
                    continue;
                EXPECT_FALSE(found.valid()) << "two objects for " << net;
                found = candidate;
            }
            return found;
        }
        le::NetParasiticsData data(const std::string &net, le::RcCornerId corner)
        {
            const le::NetParasiticsId object = id(net, corner);
            const le::ReadView view = read();
            const le::NetParasiticsData *found = view.root().get_net_parasitics(object);
            EXPECT_NE(found, nullptr) << net;
            return found ? *found : le::NetParasiticsData{};
        }
        size_t count(le::RcCornerId corner) { return read().root().get_rc_corner_net_parasitics(corner).size(); }
        Names pin_tokens(const le::NetParasiticsData &object)
        {
            const le::ReadView view = read();
            Names tokens;
            for (const auto &pin : object.node_pins)
                tokens.push_back(view.format_token(pin.id, pin.occurrence));
            return tokens;
        }
    };

    const std::string header = "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"TOP\"\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n";

    // n2 by its segment in m2, with couplings to n1 on n1's side only.
    const std::string design = header + R"(*NAME_MAP
*1 n1
*2 m2/i
*D_NET in 1
*CONN
*P in I
*I u1:A I
*CAP
1 in 0.5
2 u1:A 0.5
*RES
1 in u1:A 3
*END
*D_NET *1 3
*CONN
*I u1:Z O *C 1 2
*I m1/b1:A I *C 3 4
*N *1:1 *C 5 6
*CAP
1 *1:1 1
2 m1/b1:A 2
3 *1:1 *2:1 0.25
4 *2:1 *1:1 0.25
*RES
1 u1:Z *1:1 10
2 *1:1 m1/b1:A 20
*END
*D_NET *2 1
*CONN
*I m1/b/2:Z O
*I m2/b1:A I
*CAP
1 *2:1 1
2 *2:1 *1:1 0.5
*RES
1 m1/b/2:Z *2:1 5
2 *2:1 m2/b1:A 6
*END
*D_NET m1/w 1
*CONN
*I m1/b1:Z O
*I m1/b\/2:A I
*CAP
1 m1/w:1 0.5
*RES
1 m1/b1:Z m1/w:1 1
2 m1/w:1 m1/b\/2:A 1
*END
*R_NET out 3
*DRIVER m2/b\/2:Z
*CELL BUF
*C2_R1_C1 2 50 1
*LOADS
*RC out 1.0
*END
)";

    void expect_near(double actual, double expected) { EXPECT_NEAR(actual, expected, std::abs(expected) * 1e-12); }

    void expect_same_values(const le::SharedArray<double> &a, const le::SharedArray<double> &b)
    {
        ASSERT_EQ(a.size(), b.size());
        for (size_t i = 0; i < a.size(); ++i)
            expect_near(a[i], b[i]);
    }

    // Everything but the source and the corner's own ids.
    void expect_same(const le::NetParasiticsData &a, const le::NetParasiticsData &b)
    {
        EXPECT_EQ(a.net, b.net);
        EXPECT_EQ(a.node_count, b.node_count);
        EXPECT_EQ(a.node_names, b.node_names);
        EXPECT_EQ(a.node_pins, b.node_pins);
        EXPECT_EQ(a.node_pin_index, b.node_pin_index);
        EXPECT_EQ(a.node_ports, b.node_ports);
        EXPECT_EQ(a.node_port_index, b.node_port_index);
        EXPECT_EQ(a.node_x, b.node_x);
        EXPECT_EQ(a.node_y, b.node_y);
        EXPECT_EQ(a.res_a, b.res_a);
        EXPECT_EQ(a.res_b, b.res_b);
        expect_same_values(a.res_ohms, b.res_ohms);
        EXPECT_EQ(a.cap_node, b.cap_node);
        expect_same_values(a.cap_farads, b.cap_farads);
        EXPECT_EQ(a.cc_node, b.cc_node);
        EXPECT_EQ(a.cc_other_node, b.cc_other_node);
        expect_same_values(a.cc_farads, b.cc_farads);
        ASSERT_EQ(a.c1.has_value(), b.c1.has_value());
        if (a.c1)
        {
            expect_near(*a.c1, *b.c1);
            expect_near(*a.r, *b.r);
            expect_near(*a.c2, *b.c2);
        }
    }

    const Names kNets{"in", "n1", "n2", "m1/w", "out"};

    TEST_F(Spef, ReadsNetsPinsPortsAndCouplings)
    {
        const auto report = read_text(design);
        ASSERT_TRUE(report) << report.error();
        EXPECT_EQ(report->created, 5u);
        EXPECT_EQ(report->updated, 0u);
        EXPECT_EQ(report->unknown_nets + report->unknown_pins + report->grounded_couplings + report->repeated_nets, 0u);
        EXPECT_EQ(read().root().get_rc_corner(report->corner)->name, "default");

        const le::NetParasiticsData n1 = data("n1", report->corner);
        EXPECT_EQ(n1.source, "spef:" + le::test::scratch_path("in.spef"));
        EXPECT_EQ(n1.node_names, (Names{"u1:Z", "m1/b1:A", "n1:1"}));
        EXPECT_EQ(pin_tokens(n1), (Names{"pin:u1/Z", "pin:m1/b1/A"}));
        EXPECT_EQ(n1.node_pin_index, (std::vector<unsigned int>{0, 1}));
        EXPECT_EQ(n1.res_ohms, (std::vector<double>{10, 20}));
        EXPECT_TRUE(n1.node_x.empty()); // no Technology gives dbu
        // Two capacitances between the same two nodes are one, added up.
        ASSERT_EQ(n1.cc_other.size(), 1u);
        EXPECT_EQ(n1.cc_other[0], id("n2", report->corner));
        EXPECT_EQ(n1.cc_other_node[0], 2u);
        expect_near(n1.cc_farads[0], 0.5 * fF);

        // Named by a lower segment; an instance name holding "/", written
        // with and without its escape.
        const le::NetParasiticsData n2 = data("n2", report->corner);
        EXPECT_EQ(n2.node_pins.size(), 2u);
        EXPECT_EQ(n2.cc_other, std::vector{id("n1", report->corner)});
        EXPECT_EQ(data("m1/w", report->corner).node_pins.size(), 2u);

        const le::NetParasiticsData in = data("in", report->corner);
        EXPECT_EQ(in.node_ports.size(), 1u);
        EXPECT_EQ(in.node_pins.size(), 1u);
        const le::NetParasiticsData out = data("out", report->corner);
        ASSERT_TRUE(out.c1 && out.r && out.c2);
        expect_near(*out.c1, 2 * fF); // near the driver, SPEF's C2
        expect_near(*out.r, 50);
        expect_near(*out.c2, 1 * fF);
        EXPECT_EQ(out.node_pins.size(), 1u);
    }

    TEST_F(Spef, LocationsNeedATechnologyAndEveryNode)
    {
        write().create_technology({.database_units_microns = 1000}).value();
        const auto report = read_text(design);
        ASSERT_TRUE(report) << report.error();
        const le::NetParasiticsData n1 = data("n1", report->corner);
        EXPECT_EQ(n1.node_x, (std::vector<int64_t>{1000, 3000, 5000}));
        EXPECT_EQ(n1.node_y, (std::vector<int64_t>{2000, 4000, 6000}));
        EXPECT_TRUE(data("n2", report->corner).node_x.empty());
        const auto again = read_text(written(report->corner), {.corner = "again"});
        ASSERT_TRUE(again) << again.error();
        expect_same(data("n1", again->corner), n1);
    }

    TEST_F(Spef, WhatIsNotInTheDesignIsCounted)
    {
        const auto report = read_text(header + R"(*D_NET n1 1
*CONN
*I u1:Z O
*I u9:A I
*I u1:A I
*P in I
*CAP
1 u1:Z nowhere:1 1
2 u1:Z n2:1 2
3 u1:Z u9:A 3
*INDUC
1 u1:Z u9:A 1
*END
*D_NET nowhere 1
*CAP
1 nowhere:1 1
*END
*D_NET m1/i 1
*END
)");
        ASSERT_TRUE(report) << report.error();
        EXPECT_EQ(report->created, 1u);
        EXPECT_EQ(report->unknown_nets, 1u);
        EXPECT_EQ(report->repeated_nets, 1u);
        EXPECT_EQ(report->unknown_pins, 3u); // no such pin, and a pin and a port of another net
        EXPECT_EQ(report->grounded_couplings, 3u);
        EXPECT_EQ(report->ignored_inductors, 1u);
        const le::NetParasiticsData n1 = data("n1", report->corner);
        EXPECT_EQ(n1.node_count, 4);
        EXPECT_EQ(n1.node_pins.size(), 1u);
        EXPECT_TRUE(n1.node_ports.empty());
        EXPECT_TRUE(n1.cc_other.empty());
        EXPECT_EQ(n1.cap_farads.size(), 3u);

        // Unmatched connections keep their place in a file written back.
        const auto again = read_text(written(report->corner), {.corner = "again"});
        ASSERT_TRUE(again) << again.error();
        expect_same(data("n1", again->corner), n1);
    }

    // *CONN is optional: elements name pins and ports by themselves.
    TEST_F(Spef, PinsAndPortsNeedNoConnSection)
    {
        const auto report = read_text(header + "*D_NET in 1\n*CAP\n1 in:1 1\n*RES\n1 in in:1 1\n2 in:1 u1:A 2\n3 in:1 u1:Z 3\n*END\n");
        ASSERT_TRUE(report) << report.error();
        const le::NetParasiticsData in = data("in", report->corner);
        EXPECT_EQ(in.node_names, (Names{"in", "in:1", "u1:A", "u1:Z"}));
        EXPECT_EQ(in.node_ports.size(), 1u);
        EXPECT_EQ(in.node_port_index, (std::vector<unsigned int>{0}));
        EXPECT_EQ(pin_tokens(in), Names{"pin:u1/A"}); // u1:Z is on another net
        EXPECT_EQ(in.node_pin_index, (std::vector<unsigned int>{2}));
    }

    // One pin spelled two ways is two nodes: the pin is on the first only,
    // and the other is reported.
    TEST_F(Spef, APinSpelledTwoWaysIsReported)
    {
        const auto report = read_text(header + "*D_NET m1/w 1\n*CONN\n*I m1/b/2:A I\n*RES\n1 m1/b\\/2:A m1/w:1 1\n*END\n");
        ASSERT_TRUE(report) << report.error();
        EXPECT_EQ(report->unknown_pins, 1u);
        const le::NetParasiticsData w = data("m1/w", report->corner);
        EXPECT_EQ(w.node_count, 3);
        EXPECT_EQ(w.node_pin_index, (std::vector<unsigned int>{0}));
    }

    TEST_F(Spef, ReadingAgainUpdatesInPlaceWithScales)
    {
        const auto first = read_text(design);
        ASSERT_TRUE(first) << first.error();
        const le::NetParasiticsId before = id("n1", first->corner);
        const auto again = read_text(design, {.scale_res = 2, .scale_cap = 3, .scale_coupling = 4});
        ASSERT_TRUE(again) << again.error();
        EXPECT_EQ(again->created, 0u);
        EXPECT_EQ(again->updated, 5u);
        EXPECT_EQ(again->corner, first->corner);
        EXPECT_EQ(id("n1", first->corner), before);
        const le::NetParasiticsData n1 = data("n1", first->corner);
        expect_near(n1.res_ohms[0], 20);
        expect_near(n1.cap_farads[0], 3 * fF);
        expect_near(n1.cc_farads[0], 2 * fF);
        const le::NetParasiticsData out = data("out", first->corner);
        expect_near(*out.c1, 6 * fF);
        expect_near(*out.r, 100);

        // A pi model gives way to a network.
        ASSERT_TRUE(read_text(header + "*D_NET out 1\n*CONN\n*P out O\n*CAP\n1 out 1\n*END\n"));
        EXPECT_FALSE(data("out", first->corner).c1);
    }

    // Reading is never incremental: nets the file doesn't have lose what
    // they had, whatever made it.
    TEST_F(Spef, NetsNotInTheFileAreCleared)
    {
        const auto first = read_text(design);
        ASSERT_TRUE(first) << first.error();
        const le::NetParasiticsId before = id("n1", first->corner);
        const le::NetParasiticsId in = id("in", first->corner);
        write().update_net_parasitics(in, {.source = "tool"}).value();
        const auto second = read_text(header + "*D_NET n1 1\n*CONN\n*I u1:Z O\n*CAP\n1 u1:Z 1\n2 u1:Z n2:1 1\n*END\n");
        ASSERT_TRUE(second) << second.error();
        EXPECT_EQ(second->updated, 1u);
        EXPECT_EQ(second->cleared, 4u);
        EXPECT_EQ(second->grounded_couplings, 1u); // n2 isn't in this file
        EXPECT_EQ(count(first->corner), 1u);
        EXPECT_EQ(id("n1", first->corner), before);

        // Another corner's are its own.
        ASSERT_TRUE(read_text(design, {.corner = "other"}));
        EXPECT_EQ(count(first->corner), 1u);
    }

    TEST_F(Spef, ABlocksFileReadsBelowAnInstance)
    {
        const std::string block = header + R"(*D_NET w 1
*CONN
*I b1:Z O
*I b\/2:A I
*CAP
1 w:1 1
2 w:1 o:1 0.5
*END
*D_NET o 1
*CONN
*I b\/2:Z O
*P O O
*RES
1 b\/2:Z o:1 1
2 o:1 O 1
*END
)";
        const auto m1 = read_text(block, {.instance = "m1"});
        ASSERT_TRUE(m1) << m1.error();
        const auto m2 = read_text(block, {.instance = "m2"});
        ASSERT_TRUE(m2) << m2.error();
        EXPECT_EQ(m1->created, 2u);
        EXPECT_EQ(m2->created, 2u);
        EXPECT_EQ(m1->unknown_pins, 0u); // the port is m1's own pin

        const le::NetParasiticsData w = data("m1/w", m1->corner);
        EXPECT_EQ(pin_tokens(w).at(0), "pin:m1/b1/Z");
        EXPECT_EQ(w.node_names, (Names{"m1/b1:Z", "m1/b\\/2:A", "m1/w:1"}));
        const le::NetParasiticsData o = data("n2", m1->corner);
        EXPECT_EQ(o.node_names, (Names{"m1/b\\/2:Z", "m1:O", "m1/o:1"}));
        EXPECT_EQ(o.node_pins.size(), 1u);
        EXPECT_EQ(w.cc_other, std::vector{id("n2", m1->corner)});

        // Both blocks' nodes are apart in one file.
        const auto again = read_text(written(m1->corner), {.corner = "again"});
        ASSERT_TRUE(again) << again.error();
        for (const std::string &net : Names{"m1/w", "m2/w", "n2", "out"})
        {
            SCOPED_TRACE(net);
            expect_same(data(net, again->corner), data(net, m1->corner));
        }

        EXPECT_FALSE(read_text(block, {.instance = "nope"}));
        EXPECT_FALSE(read_text(block, {.instance = "u1"}));
    }

    // The design's own level: every net stops at m1's and m2's pins.
    const std::string top_level = header + R"(*D_NET in 1
*CONN
*P in I
*I u1:A I
*RES
1 in u1:A 3
*END
*D_NET n1 1
*CONN
*I u1:Z O
*I m1:I I
*CAP
1 m1:I 1
2 n1:1 n2:1 0.5
*RES
1 u1:Z n1:1 10
2 n1:1 m1:I 20
*END
*D_NET n2 1
*CONN
*I m1:O O
*I m2:I I
*CAP
1 n2:1 n1:1 0.5
*RES
1 m1:O n2:1 30
2 n2:1 m2:I 40
*END
*D_NET out 1
*CONN
*I m2:O O
*P out O
*RES
1 m2:O out 50
*END
)";
    // MID's own file.
    const std::string mid_level = header + R"(*D_NET i 1
*CONN
*P I I
*I b1:A I
*CAP
1 I 2
2 i:1 w:1 0.25
*RES
1 I i:1 1
2 i:1 b1:A 2
*END
*D_NET w 1
*CONN
*I b1:Z O
*I b\/2:A I
*CAP
1 w:1 i:1 0.25
*RES
1 b1:Z w:1 3
2 w:1 b\/2:A 4
*END
*D_NET o 1
*CONN
*I b\/2:Z O
*P O O
*RES
1 b\/2:Z O 5
*END
)";

    // Every object at a corner, by its net, without the ids that differ.
    struct Snapshot
    {
        std::map<std::string, le::NetParasiticsData> nets;
        std::map<std::string, Names> coupled;
    };
    Snapshot snapshot(le::Session &session, le::RcCornerId corner)
    {
        const le::ReadView view = session.read();
        Snapshot out;
        const auto name = [&](le::NetParasiticsId id) {
            const auto &net = view.root().get_net_parasitics(id)->net;
            return view.format_token(net.id, net.occurrence);
        };
        for (const le::NetParasiticsId id : view.root().get_rc_corner_net_parasitics(corner))
        {
            const le::NetParasiticsData &data = *view.root().get_net_parasitics(id);
            EXPECT_TRUE(out.nets.emplace(name(id), data).second) << "two objects for " << name(id);
            EXPECT_EQ(le::edit::check_net_parasitics(view.root(), data), std::nullopt);
            for (const le::NetParasiticsId other : data.cc_other)
                out.coupled[name(id)].push_back(name(other));
        }
        return out;
    }
    // A net's network however its nodes are numbered: each pin, port and
    // element with its nodes' names.
    std::multiset<std::string> by_name(const Snapshot &all, const std::string &net)
    {
        const le::NetParasiticsData &d = all.nets.at(net);
        std::multiset<std::string> out;
        for (const std::string &name : d.node_names)
            out.insert("node " + name);
        for (size_t i = 0; i < d.node_pins.size(); ++i)
            out.insert(fmt::format("pin {} {}", d.node_pins[i].id.index, d.node_names[d.node_pin_index[i]]));
        for (size_t i = 0; i < d.node_ports.size(); ++i)
            out.insert(fmt::format("port {} {}", d.node_ports[i].id.index, d.node_names[d.node_port_index[i]]));
        for (size_t i = 0; i < d.res_a.size(); ++i)
            out.insert(fmt::format("r {} {} {:.9g}", d.node_names[d.res_a[i]], d.node_names[d.res_b[i]], d.res_ohms[i]));
        for (size_t i = 0; i < d.cap_node.size(); ++i)
            out.insert(fmt::format("c {} {:.9g}", d.node_names[d.cap_node[i]], d.cap_farads[i]));
        for (size_t i = 0; i < d.cc_node.size(); ++i)
        {
            const std::string &other = all.coupled.at(net)[i];
            out.insert(fmt::format("cc {} {} {} {:.9g}", d.node_names[d.cc_node[i]], other, all.nets.at(other).node_names[d.cc_other_node[i]], d.cc_farads[i]));
        }
        return out;
    }

    void expect_same(const Snapshot &a, const Snapshot &b)
    {
        ASSERT_EQ(a.nets.size(), b.nets.size());
        EXPECT_EQ(a.coupled, b.coupled);
        for (const auto &[net, data] : a.nets)
        {
            SCOPED_TRACE(net);
            ASSERT_TRUE(b.nets.contains(net));
            const le::NetParasiticsData &other = b.nets.at(net);
            expect_same(data, other);
            EXPECT_EQ(data.part_instances, other.part_instances);
            EXPECT_EQ(data.part_node_start, other.part_node_start);
            EXPECT_EQ(data.part_res_start, other.part_res_start);
            EXPECT_EQ(data.part_cap_start, other.part_cap_start);
            EXPECT_EQ(data.part_cc_start, other.part_cc_start);
        }
    }

    TEST_F(Spef, ABlocksFileJoinsTheOneAboveAtItsPins)
    {
        const auto top_first = read_text(top_level, {.corner = "a"});
        ASSERT_TRUE(top_first) << top_first.error();
        EXPECT_EQ(top_first->unknown_pins, 0u); // block pins
        EXPECT_EQ(top_first->open_nets, 3u);
        const auto m1 = read_text(mid_level, {.corner = "a", .instance = "m1"});
        ASSERT_TRUE(m1) << m1.error();
        EXPECT_EQ(m1->created, 1u);
        EXPECT_EQ(m1->updated, 2u);
        EXPECT_EQ(m1->cleared + m1->open_nets, 0u);
        ASSERT_TRUE(read_text(mid_level, {.corner = "a", .instance = "m2"}));

        // The design's part, then each block's; m1:O and m2:I are one node.
        const le::NetParasiticsData n2 = data("n2", m1->corner);
        EXPECT_EQ(n2.node_names, (Names{"m1:O", "m2:I", "n2:1", "m1/b\\/2:Z", "m2/b1:A", "m2/i:1"}));
        EXPECT_EQ(pin_tokens(n2), (Names{"pin:m1/b\\/2/Z", "pin:m2/b1/A"}));
        EXPECT_EQ(n2.res_a, (std::vector<unsigned int>{0, 2, 3, 1, 5}));
        EXPECT_EQ(n2.res_b, (std::vector<unsigned int>{2, 1, 0, 5, 4}));
        EXPECT_EQ(n2.part_instances.size(), 2u);
        EXPECT_EQ(n2.part_node_start, (std::vector<unsigned int>{3, 4}));
        EXPECT_EQ(n2.part_res_start, (std::vector<unsigned int>{2, 3}));
        // Both files give the pin a capacitance.
        EXPECT_EQ(data("n1", m1->corner).cap_farads.size(), 2u);

        // Any order gives the same.
        ASSERT_TRUE(read_text(mid_level, {.corner = "b", .instance = "m2"}));
        const auto below = read_text(mid_level, {.corner = "b", .instance = "m1"});
        ASSERT_TRUE(below) << below.error();
        EXPECT_EQ(below->open_nets, 2u);
        const auto above = read_text(top_level, {.corner = "b"});
        ASSERT_TRUE(above) << above.error();
        EXPECT_EQ(above->open_nets, 0u);
        const Snapshot joined = snapshot(session, m1->corner);
        expect_same(snapshot(session, above->corner), joined);
        // So does reading any file again.
        for (const std::string &block : Names{"m1", "", "m2"})
        {
            ASSERT_TRUE(read_text(block.empty() ? top_level : mid_level, {.corner = "b", .instance = block}));
            expect_same(snapshot(session, above->corner), joined);
        }
    }

    // One to neighbours that aren't known stays so when a block's file is
    // joined, while one that the file gives to a net it doesn't have is
    // grounded.
    TEST_F(Spef, AJoinKeepsUnknownNeighbours)
    {
        const auto above = read_text(top_level);
        ASSERT_TRUE(above) << above.error();
        const le::NetParasiticsId above_n1 = id("n1", above->corner);
        write().update_net_parasitics(above_n1, {.cc_other = std::vector<le::NetParasiticsId>{{}, {}},
                                                 .cc_node = std::vector<unsigned int>{2, 1},
                                                 .cc_other_node = std::vector<unsigned int>{0, 0},
                                                 .cc_farads = std::vector<double>{3 * fF, 4 * fF}})
            .value();
        const std::string block = header + "*D_NET i 1\n*CONN\n*P I I\n*I b1:A I\n*CAP\n1 I w:1 5\n*RES\n1 I b1:A 1\n*END\n";
        const auto joined = read_text(block, {.instance = "m1"});
        ASSERT_TRUE(joined) << joined.error();
        EXPECT_EQ(joined->grounded_couplings, 1u);
        const le::NetParasiticsData n1 = data("n1", above->corner);
        EXPECT_EQ(n1.part_instances.size(), 1u);
        EXPECT_EQ(n1.cc_other, (std::vector<le::NetParasiticsId>{{}, {}}));
        EXPECT_EQ(n1.cc_node, (std::vector<unsigned int>{2, 1}));
        EXPECT_EQ(n1.cc_farads, (std::vector<double>{3 * fF, 4 * fF}));
        expect_near(n1.cap_farads.back(), 5 * fF);
    }

    TEST_F(Spef, AReadClearsOnlyItsOwnLevel)
    {
        const auto top_read = read_text(top_level);
        ASSERT_TRUE(top_read) << top_read.error();
        const le::RcCornerId corner = top_read->corner;
        const Snapshot top_only = snapshot(session, corner);
        ASSERT_TRUE(read_text(mid_level, {.instance = "m2"}));
        const Snapshot with_m2 = snapshot(session, corner);
        ASSERT_TRUE(read_text(mid_level, {.instance = "m1"}));
        const Snapshot all = snapshot(session, corner);

        // An empty file takes m1's part away and nothing else, and undo
        // brings it back.
        const auto empty = read_text(header, {.instance = "m1"});
        ASSERT_TRUE(empty) << empty.error();
        EXPECT_EQ(empty->cleared, 1u); // m1/w; the others keep the design's part
        expect_same(snapshot(session, corner), with_m2);
        ASSERT_TRUE(write().undo().value());
        expect_same(snapshot(session, corner), all);
        ASSERT_TRUE(write().redo().value());
        expect_same(snapshot(session, corner), with_m2);
        ASSERT_TRUE(read_text(header, {.instance = "m2"}));
        expect_same(snapshot(session, corner), top_only);

        // The same for the design's own part.
        ASSERT_TRUE(read_text(mid_level, {.corner = "blocks", .instance = "m1"}));
        const le::RcCornerId blocks = read().root().get_rc_corner_by_name("blocks");
        const Snapshot m1_only = snapshot(session, blocks);
        ASSERT_TRUE(read_text(top_level, {.corner = "blocks"}));
        ASSERT_TRUE(read_text(header, {.corner = "blocks"}));
        const Snapshot after = snapshot(session, blocks);
        ASSERT_EQ(after.nets.size(), m1_only.nets.size());
        for (const auto &[net, data] : m1_only.nets)
        {
            SCOPED_TRACE(net);
            ASSERT_TRUE(after.nets.contains(net));
            EXPECT_EQ(by_name(after, net), by_name(m1_only, net));
        }
    }

    // RC extracted flat goes inside the blocks: with a block's own it would
    // count twice. Whichever comes second is refused, and changes nothing.
    TEST_F(Spef, FlatRcAndABlocksOwnAreAnError)
    {
        const auto flat_first = read_text(design, {.corner = "flat"});
        ASSERT_TRUE(flat_first) << flat_first.error();
        const Snapshot flat_only = snapshot(session, flat_first->corner);
        const auto block_second = read_text(mid_level, {.corner = "flat", .instance = "m1"});
        ASSERT_FALSE(block_second);
        EXPECT_NE(block_second.error().find("already goes inside m1"), std::string::npos) << block_second.error();
        expect_same(snapshot(session, flat_first->corner), flat_only);

        const auto block_first = read_text(mid_level, {.corner = "block", .instance = "m1"});
        ASSERT_TRUE(block_first) << block_first.error();
        const Snapshot block_only = snapshot(session, block_first->corner);
        EXPECT_FALSE(read_text(design, {.corner = "block"}));
        expect_same(snapshot(session, block_first->corner), block_only);

        // Even when no net has both.
        EXPECT_FALSE(read_text(header + "*D_NET w 1\n*CONN\n*I b1:Z O\n*END\n", {.corner = "flat", .instance = "m1"}));
        // Another tool's flat RC too, which has no part of its own to keep.
        const le::NetParasiticsId n2 = id("n2", flat_first->corner);
        write().update_net_parasitics(n2, {.source = "tool"}).value();
        EXPECT_FALSE(read_text(mid_level, {.corner = "flat", .instance = "m2"}));

        // A pi model has no pin to join at.
        const std::string reduced = header + "*R_NET n1 1\n*DRIVER u1:Z\n*C2_R1_C1 1 2 3\n*END\n";
        EXPECT_FALSE(read_text(reduced, {.corner = "block"}));
        expect_same(snapshot(session, block_first->corner), block_only);
        ASSERT_TRUE(read_text(reduced, {.corner = "reduced"}));
        EXPECT_FALSE(read_text(mid_level, {.corner = "reduced", .instance = "m1"}));
    }

    TEST_F(Spef, AFailedReadKeepsWhatWasThere)
    {
        ASSERT_TRUE(read_text(top_level));
        const auto m1 = read_text(mid_level, {.instance = "m1"});
        ASSERT_TRUE(m1) << m1.error();
        const Snapshot before = snapshot(session, m1->corner);
        // Good nets, then an error on the last line.
        for (const std::string &block : Names{"", "m1"})
        {
            EXPECT_FALSE(read_text((block.empty() ? top_level : mid_level) + "*D_NET x 1\n*RES\n1 x:1 x:2 oops\n*END\n", {.instance = block}));
            expect_same(snapshot(session, m1->corner), before);
        }
    }

    // m1 and m2 in a design of two more levels, and a net through a block:
    // in and back out by its own pins, so the level above has two nets.
    TEST_F(Spef, SeveralLevelsAndANetThroughABlock)
    {
        le::SchematicId chip;
        {
            le::WriteView view = write();
            const le::Root &root = view.root();
            const le::DesignId top_design = root.get_schematic(top)->design;
            const le::LibraryId library = root.get_design(top_design)->library;
            // WRAP: Ports A and B on one net, which also feeds t (TOP).
            const le::DesignId wrap = view.create_design({.library = library, .name = "WRAP"}).value();
            const le::SchematicId ws = view.create_schematic({.design = wrap}).value();
            const le::NetId f = view.create_net({.schematic = ws, .name = "f"}).value(), q = view.create_net({.schematic = ws, .name = "q"}).value();
            view.create_port({.schematic = ws, .name = "A", .direction = le::SignalDirection::INPUT, .net = f}).value();
            view.create_port({.schematic = ws, .name = "B", .direction = le::SignalDirection::OUTPUT, .net = f}).value();
            const le::InstanceId t = view.create_instance({.schematic = ws, .name = "t", .reference_design = top_design}).value();
            view.create_pin({.instance = t, .name = "in", .net = f}).value();
            view.create_pin({.instance = t, .name = "out", .net = q}).value();
            const le::DesignId design_id = view.create_design({.library = library, .name = "CHIP"}).value();
            chip = view.create_schematic({.design = design_id}).value();
            const le::NetId a = view.create_net({.schematic = chip, .name = "a"}).value(), b = view.create_net({.schematic = chip, .name = "b"}).value();
            view.create_port({.schematic = chip, .name = "a", .direction = le::SignalDirection::INPUT, .net = a}).value();
            view.create_port({.schematic = chip, .name = "b", .direction = le::SignalDirection::OUTPUT, .net = b}).value();
            const le::InstanceId x = view.create_instance({.schematic = chip, .name = "x", .reference_design = wrap}).value();
            view.create_pin({.instance = x, .name = "A", .net = a}).value();
            view.create_pin({.instance = x, .name = "B", .net = b}).value();
            view.set_current_schematic(chip);
        }
        struct File
        {
            std::string text, block;
        };
        const std::vector<File> files{
            {header + "*D_NET a 1\n*CONN\n*P a I\n*I x:A I\n*CAP\n1 a b:1 0.5\n*RES\n1 a x:A 1\n*END\n"
                      "*D_NET b 1\n*CONN\n*I x:B O\n*P b O\n*RES\n1 x:B b:1 2\n2 b:1 b 3\n*END\n",
             ""},
            {header + "*D_NET f 1\n*CONN\n*P A I\n*P B O\n*I t:in I\n*RES\n1 A f:1 4\n2 f:1 B 5\n3 f:1 t:in 6\n*END\n", "x"},
            {top_level, "x/t"},
            {mid_level, "x/t/m1"},
            {mid_level, "x/t/m2"},
        };
        std::optional<Snapshot> expected;
        for (const std::vector<size_t> &order : std::vector<std::vector<size_t>>{{0, 1, 2, 3, 4}, {4, 3, 2, 1, 0}, {2, 0, 4, 1, 3}, {1, 3, 0, 2, 4}})
        {
            const std::string corner = fmt::format("c{}{}{}", order[0], order[1], order[2]);
            for (const size_t i : order)
            {
                const auto report = read_text(files[i].text, {.corner = corner, .instance = files[i].block});
                ASSERT_TRUE(report) << report.error();
                EXPECT_EQ(report->unknown_nets + report->unknown_pins + report->repeated_nets, 0u);
                if (i == order.back())
                {
                    EXPECT_EQ(report->open_nets, 0u);
                }
            }
            const le::RcCornerId id = read().root().get_rc_corner_by_name(corner);
            const Snapshot now = snapshot(session, id);
            if (!expected)
                expected = now;
            expect_same(now, *expected);
        }
        // a, b, x/f and x/t/in are one net, with every file's resistors.
        const le::NetParasiticsData &through = expected->nets.at("net:a");
        EXPECT_EQ(through.node_ports.size(), 2u);
        EXPECT_EQ(through.node_pins.size(), 1u);
        EXPECT_EQ(through.res_ohms, (std::vector<double>{1, 2, 3, 4, 5, 6, 3}));
        const std::set<unsigned int> joined{through.res_b[0], through.res_a[1]};
        EXPECT_TRUE(joined.contains(through.res_a[3]) && joined.contains(through.res_b[4])); // x:A and x:B

        // Written, it is one flat file.
        const le::RcCornerId corner = read().root().get_rc_corner_by_name("c012");
        const auto back = read_text(written(corner), {.corner = "back"});
        ASSERT_TRUE(back) << back.error();
        EXPECT_EQ(back->unknown_pins, 0u);
        const Snapshot flat = snapshot(session, back->corner);
        ASSERT_EQ(flat.nets.size(), expected->nets.size());
        for (const auto &[net, data] : flat.nets)
        {
            SCOPED_TRACE(net);
            const le::NetParasiticsData &was = expected->nets.at(net);
            EXPECT_TRUE(data.part_instances.empty());
            EXPECT_EQ(data.res_ohms, was.res_ohms);
            EXPECT_EQ(by_name(flat, net), by_name(*expected, net));
        }
    }

    // Another tool that replaces a joined network leaves no parts behind to
    // be taken for the blocks'.
    TEST_F(Spef, AnotherToolsNetworkHasNoParts)
    {
        ASSERT_TRUE(read_text(top_level));
        const auto m1 = read_text(mid_level, {.instance = "m1"});
        ASSERT_TRUE(m1) << m1.error();
        const le::NetParasiticsId n1 = id("n1", m1->corner);
        write().update_net_parasitics(n1, {.source = "tool", .res_a = std::vector<unsigned int>{}, .res_b = std::vector<unsigned int>{},
                                                             .res_ohms = std::vector<double>{}}).value();
        const auto again = read_text(top_level);
        ASSERT_TRUE(again) << again.error();
        EXPECT_EQ(data("n1", m1->corner).res_ohms, (std::vector<double>{10, 20}));
        EXPECT_TRUE(data("n1", m1->corner).part_instances.empty());
        EXPECT_FALSE(data("n2", m1->corner).part_instances.empty());
    }

    TEST_F(Spef, WrittenFilesReadBackTheSame)
    {
        // Written names are escaped as SPEF needs, whatever the file read had.
        std::string escaped = design;
        for (size_t at = 0; (at = escaped.find("b/2", at)) != std::string::npos;)
            escaped.replace(at, 3, "b\\/2");
        const auto first = read_text(escaped, {.corner = "a"});
        ASSERT_TRUE(first) << first.error();
        const std::string text = written(first->corner);
        const auto second = read_text(text, {.corner = "b"});
        ASSERT_TRUE(second) << second.error() << "\n" << text;
        EXPECT_EQ(second->created, 5u);
        for (const std::string &net : kNets)
        {
            SCOPED_TRACE(net);
            const le::NetParasiticsData a = data(net, first->corner), b = data(net, second->corner);
            expect_same(a, b);
            ASSERT_EQ(a.cc_other.size(), b.cc_other.size());
            const le::ReadView view = read();
            for (size_t i = 0; i < a.cc_other.size(); ++i)
                EXPECT_EQ(view.root().get_net_parasitics(a.cc_other[i])->net, view.root().get_net_parasitics(b.cc_other[i])->net);
        }
        EXPECT_EQ(written(second->corner), text);
    }

    // Objects another tool made: no names, two pins on one node, a coupling
    // to a net of another corner.
    TEST_F(Spef, WritesOtherToolsObjects)
    {
        const auto file = read_text(design);
        ASSERT_TRUE(file) << file.error();
        const le::NetParasiticsData n1 = data("n1", file->corner);
        le::RcCornerId corner;
        {
            le::WriteView view = write();
            corner = view.create_rc_corner({.name = "tool"}).value();
            le::NetParasiticsData made{.rc_corner = corner, .net = n1.net, .source = "tool", .node_count = 2};
            made.node_pins = n1.node_pins;
            made.node_pin_index = {0, 0};
            made.node_names = {"x", "a name"};
            made.res_a = {0};
            made.res_b = {1};
            made.res_ohms = {7.0};
            made.cc_node = {1};
            made.cc_other = {view.root().get_rc_corner_net_parasitics(file->corner).front()};
            made.cc_other_node = {0};
            made.cc_farads = {2 * fF};
            view.create_net_parasitics(made).value();
        }
        const auto read_back = read_text(written(corner), {.corner = "back"});
        ASSERT_TRUE(read_back) << read_back.error();
        const le::NetParasiticsData back = data("n1", read_back->corner);
        EXPECT_EQ(back.node_names, (Names{"u1:Z", "m1/b1:A", "n1:2"}));
        EXPECT_EQ(back.node_pin_index, (std::vector<unsigned int>{0, 1}));
        EXPECT_EQ(back.res_ohms, (std::vector<double>{7, 0}));
        ASSERT_EQ(back.cap_farads.size(), 1u);
        expect_near(back.cap_farads[0], 2 * fF);
    }

    // Coupling to neighbours that aren't known, as an estimate gives: SPEF
    // can't say it, so it's written as capacitance to ground.
    TEST_F(Spef, WritesUnknownNeighboursAsGround)
    {
        const auto file = read_text(design);
        ASSERT_TRUE(file) << file.error();
        const le::NetParasiticsId n1 = id("n1", file->corner);
        write().update_net_parasitics(n1, {.cc_other = std::vector<le::NetParasiticsId>{{}, {}},
                                           .cc_node = std::vector<unsigned int>{0, 1}, .cc_other_node = std::vector<unsigned int>{0, 0}, .cc_farads = std::vector<double>{3 * fF, 4 * fF}})
            .value();
        const le::NetParasiticsData before = data("n1", file->corner);
        const auto back = read_text(written(file->corner), {.corner = "back"});
        ASSERT_TRUE(back) << back.error();
        const le::NetParasiticsData after = data("n1", back->corner);
        const auto sum = [](const le::SharedArray<double> &farads) { return std::accumulate(farads.begin(), farads.end(), 0.0); };
        // n2 names n1 too, on its own side.
        expect_near(sum(after.cap_farads), sum(before.cap_farads) + 7 * fF);
    }

    // A node named by a lower segment of its net, with nothing on it but a
    // coupling, and a port whose name looks like a number.
    TEST_F(Spef, WrittenCouplingsReadBack)
    {
        {
            le::WriteView view = write();
            const le::NetId five = view.create_net({.schematic = top, .name = "5"}).value();
            view.create_port({.schematic = top, .name = "5", .direction = le::SignalDirection::INPUT, .net = five}).value();
        }
        const auto first = read_text(header + "*D_NET m1/i 1\n*CONN\n*I u1:Z O\n*CAP\n1 m1/i:3 \\5 2\n*END\n*D_NET \\5 1\n*CONN\n*P 5 I\n*END\n",
                                     {.corner = "a"});
        ASSERT_TRUE(first) << first.error();
        ASSERT_EQ(data("n1", first->corner).cc_farads.size(), 1u);
        const std::string text = written(first->corner);
        const auto second = read_text(text, {.corner = "b"});
        ASSERT_TRUE(second) << second.error() << "\n" << text;
        const le::NetParasiticsData n1 = data("n1", second->corner);
        ASSERT_EQ(n1.cc_farads.size(), 1u) << text;
        expect_near(n1.cc_farads[0], 2 * fF);
        EXPECT_EQ(n1.cc_other[0], id("5", second->corner));
        EXPECT_TRUE(n1.cap_farads.empty());
    }

    // A pi model alone has no nodes, and still has none read back.
    TEST_F(Spef, APiModelAloneReadsBackTheSame)
    {
        const auto file = read_text(design);
        ASSERT_TRUE(file) << file.error();
        le::RcCornerId corner;
        le::NetParasiticsData made{.net = data("n1", file->corner).net, .source = "tool", .c1 = 1 * fF, .r = 20.0, .c2 = 3 * fF};
        {
            le::WriteView view = write();
            corner = view.create_rc_corner({.name = "tool"}).value();
            made.rc_corner = corner;
            view.create_net_parasitics(made).value();
            // A name the header can't hold as it is.
            ASSERT_TRUE(view.update_design(view.root().get_schematic(top)->design, {.name = "TO\"P"}));
        }
        const std::string text = written(corner);
        const auto back = read_text(text, {.corner = "back"});
        ASSERT_TRUE(back) << back.error() << "\n" << text;
        EXPECT_EQ(back->unknown_pins, 0u);
        expect_same(data("n1", back->corner), made);
    }

    // Parasitics aren't saved; a reloaded design takes them from the file.
    TEST_F(Spef, ReadsIntoAReloadedDesign)
    {
        ASSERT_TRUE(read_text(design));
        const std::string path = le::test::scratch_path("reload.led");
        ASSERT_TRUE(write().write_db(path));
        le::Session other;
        le::WriteView view = other.write();
        ASSERT_TRUE(view.read_db(path));
        EXPECT_TRUE(view.root().get_rc_corner_ids().empty());
        for (const le::SchematicId id : view.root().get_schematic_ids())
            if (view.root().get_design(view.root().get_schematic(id)->design)->name == "TOP")
                view.set_current_schematic(id);
        const auto report = view.read_spef(le::test::scratch_path("in.spef"));
        ASSERT_TRUE(report) << report.error();
        EXPECT_EQ(report->created, 5u);
        EXPECT_EQ(report->unknown_pins + report->grounded_couplings, 0u);
    }

    TEST_F(Spef, OneUndoStep)
    {
        ASSERT_TRUE(read_text(design));
        ASSERT_TRUE(write().undo().value());
        EXPECT_TRUE(read().root().get_rc_corner_ids().empty());
        EXPECT_EQ(read().root().get_net_parasitics_size(), 0u);
        ASSERT_TRUE(write().redo().value());
        const le::RcCornerId corner = read().root().get_rc_corner_by_name("default");
        ASSERT_EQ(count(corner), 5u);
        EXPECT_EQ(data("n1", corner).cc_other, std::vector{id("n2", corner)});

        const le::NetParasiticsData before = data("n2", corner);
        ASSERT_TRUE(read_text(header + "*D_NET n1 1\n*CONN\n*I u1:Z O\n*END\n*D_NET m2/w 1\n*END\n"));
        EXPECT_EQ(count(corner), 2u);
        ASSERT_TRUE(write().undo().value());
        EXPECT_EQ(count(corner), 5u);
        EXPECT_EQ(data("n1", corner).node_count, 3);
        expect_same(data("n2", corner), before);
        EXPECT_EQ(data("n2", corner).cc_other, before.cc_other);
    }

    TEST_F(Spef, AnErrorMakesNothing)
    {
        const auto bad = read_text(design + "*D_NET n9 oops\n*END\n");
        ASSERT_FALSE(bad);
        EXPECT_NE(bad.error().find("in.spef:"), std::string::npos) << bad.error();
        EXPECT_TRUE(read().root().get_rc_corner_ids().empty());
        EXPECT_FALSE(write().read_spef(le::test::scratch_path("missing.spef")));
        EXPECT_FALSE(write().read_spef("/")); // a directory
        EXPECT_FALSE(read_text(design, {.scale_res = -1}));
        EXPECT_FALSE(read_text(design, {.corner = ""}));
        EXPECT_FALSE(read().can_undo());

        EXPECT_FALSE(write().write_spef(le::test::scratch_path("none.spef")));
        ASSERT_TRUE(read_text(design, {.corner = "a"}));
        ASSERT_TRUE(write().write_spef(le::test::scratch_path("only.spef")));
        ASSERT_TRUE(read_text(design, {.corner = "b"}));
        EXPECT_FALSE(write().write_spef(le::test::scratch_path("two.spef")));

        le::Session empty; // no current Schematic
        EXPECT_FALSE(empty.write().read_spef(le::test::scratch_path("in.spef")));
    }
}

// Either name of a net joined to another, as an assign joins them, reads to
// the one net, which is written by its port's name.
TEST_F(Spef, EitherNameOfJoinedNetsReadsToTheOneNet)
{
    {
        le::WriteView view = write();
        const le::NetId out = view.root().get_net_by_name(top, "out");
        const le::NetId before = view.create_net({.schematic = top, .name = "before", .joined_to = out}).value();
        ASSERT_TRUE(before.valid());
    }
    const std::string header = "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"TOP\"\n*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n"
                               "*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n";
    for (const std::string name : {"before", "out"})
    {
        const auto report = read_text(header + "*D_NET " + name + " 3\n*CAP\n1 " + name + ":1 3\n*END\n");
        ASSERT_TRUE(report.has_value()) << name << ": " << report.error();
        const le::RcCornerId corner = read().root().get_rc_corner_ids().front();
        EXPECT_TRUE(id("out", corner).valid()) << name;
        EXPECT_FALSE(id("before", corner).valid()) << name;
        EXPECT_NE(written(corner).find("out"), std::string::npos);
    }
}
