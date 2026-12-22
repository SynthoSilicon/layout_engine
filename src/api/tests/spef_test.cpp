// read_spef and write_spef on a netlist with a net that crosses hierarchy:
// names, pins, ports, couplings, replacing, scales, a block below an
// instance, undo, and written files that read back the same. The SPEF
// texts are written for these tests.

#include "session_test.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <algorithm>
#include <fstream>
#include <gtest/gtest.h>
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

    // A file with one net of two coupled ones: the other keeps its network,
    // but its coupling named nodes that are gone.
    TEST_F(Spef, NetsNotInTheFileKeepTheirs)
    {
        const auto first = read_text(design);
        ASSERT_TRUE(first) << first.error();
        const auto second = read_text(header + "*D_NET n1 1\n*CONN\n*I u1:Z O\n*CAP\n1 u1:Z 1\n*END\n");
        ASSERT_TRUE(second) << second.error();
        EXPECT_EQ(second->updated, 1u);
        EXPECT_EQ(second->stale_couplings, 1u);
        EXPECT_EQ(count(first->corner), 5u);
        const le::NetParasiticsData n2 = data("n2", first->corner);
        EXPECT_EQ(n2.res_ohms.size(), 2u);
        EXPECT_TRUE(n2.cc_other.empty());
        ASSERT_EQ(n2.cap_farads.size(), 2u);
        expect_near(n2.cap_farads[1], 0.5 * fF);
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
        EXPECT_EQ(count(corner), 6u);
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
