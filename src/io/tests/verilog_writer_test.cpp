// write_verilog: what a netlist read keeps is written so that reading it
// again gives the same objects, and what can't be written is an error.
#include "../../database/library_helpers.hpp"
#include "../../test_support/scratch_dir.hpp"
#include "../sv_reader.hpp"
#include "../verilog_writer.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

using namespace le;

namespace
{
    const std::string kCells = "module INV (input A, output Y); endmodule\n"
                               "module ADD (input [1:0] A, output [0:1] S, inout [3:2] P); endmodule\n"
                               "module PWR (input A, output Y, inout supply1 VDD, inout supply0 VSS); endmodule\n"
                               "module RAM (input A, output Q); parameter W = 1; parameter string M = \"a\"; endmodule\n";

    struct Netlist
    {
        Root root;
        SVReader reader;
        int result = -1;

        // Reads `text` with the cells above.
        explicit Netlist(const std::string &text, const std::string &cells = kCells)
        {
            const std::string cell_path = le::test::scratch_path("writer_cells.v"), path = le::test::scratch_path("writer_source.v");
            std::ofstream(cell_path) << cells;
            std::ofstream(path) << text;
            result = reader.read_netlist({cell_path, path}, root, "lib");
            std::filesystem::remove(cell_path);
            std::filesystem::remove(path);
        }

        std::string messages() const
        {
            std::string text;
            for (const std::string &message : reader.messages())
                text += message + "\n";
            return text;
        }

        SchematicId schematic(const std::string &design = "top") const { return root.get_design_schematic(find_design_by_name(root, design)); }
        NetId net(const std::string &name) const { return root.get_net_by_name(schematic(), name); }
        InstanceId instance(const std::string &name) const { return root.get_instance_by_name(schematic(), name); }

        std::string net_name(NetId id) const
        {
            const NetData *data = root.get_net(id);
            return data ? data->name : "-";
        }

        // Everything a netlist read makes of each module that isn't a cell.
        std::string dump() const
        {
            std::map<std::string, std::string> modules;
            root.for_each_design_id([&](DesignId design)
                                    {
                const SchematicId id = root.get_design_schematic(design);
                if (!id.valid())
                    return;
                std::string text;
                for (const PortId port_id : root.get_schematic_ports(id))
                {
                    const PortData *port = root.get_port(port_id);
                    const PortBusData *bus = root.get_port_bus(port->bus);
                    text += "  port " + port->name + " " + std::to_string(static_cast<int>(port->direction)) + " on " + net_name(port->net) +
                            (bus ? " of " + bus->name + range(bus->msb, bus->lsb) : "") + use(port->use) + "\n";
                }
                std::set<std::string> nets;
                bool contents = false;
                for (const NetId net_id : root.get_schematic_nets(id))
                {
                    const NetData *net = root.get_net(net_id);
                    const NetBusData *bus = root.get_net_bus(net->bus);
                    contents = contents || net->constant || net->joined_to.valid();
                    nets.insert("  net " + net->name + (bus ? " of " + bus->name + range(bus->msb, bus->lsb) : "") + use(net->use) +
                                (net->constant ? " =" + std::to_string(static_cast<int>(*net->constant)) : "") +
                                (net->joined_to.valid() ? " to " + net_name(net->joined_to) : "") + "\n");
                }
                for (const std::string &net : nets)
                    text += net;
                for (const InstanceId instance_id : root.get_schematic_instances(id))
                {
                    const InstanceData *instance = root.get_instance(instance_id);
                    contents = true;
                    text += "  " + *instance->reference_name + " " + instance->name;
                    for (const std::string &parameter : instance->parameters)
                        text += " #" + parameter;
                    for (const PinId pin_id : root.get_instance_pins(instance_id))
                    {
                        const PinData *pin = root.get_pin(pin_id);
                        text += " " + pin->name + "=" + pin->raw_expression.value_or(net_name(pin->net));
                    }
                    text += "\n";
                }
                if (contents)
                    modules[root.get_design(design)->name] = text; });
            std::string text;
            for (const auto &[name, module] : modules)
                text += name + "\n" + module;
            return text;
        }

        std::expected<std::string, std::string> write(const VerilogWriteOptions &options = {}) const
        {
            std::ostringstream out;
            const auto report = write_verilog(out, root, schematic(), options);
            if (!report)
                return std::unexpected(report.error());
            return out.str();
        }

    private:
        static std::string range(int msb, int lsb) { return "[" + std::to_string(msb) + ":" + std::to_string(lsb) + "]"; }
        static std::string use(std::optional<SignalUse> use) { return use ? " use " + std::to_string(static_cast<int>(*use)) : ""; }
    };

    std::string top(const std::string &body) { return "module top (input a, b, input [3:0] d, output y, output [1:0] q);\n" + body + "\nendmodule\n"; }

    // Expects `netlist`, written, to read back the same and to be written
    // the same again. Returns what was written.
    std::string expect_same(const Netlist &netlist, const std::string &what, const std::string &cells = kCells)
    {
        const auto text = netlist.write();
        if (!text)
        {
            ADD_FAILURE() << what << "\n" << text.error();
            return {};
        }
        const Netlist again(*text, cells);
        EXPECT_EQ(again.result, 0) << what << "\n" << *text << again.messages();
        EXPECT_EQ(again.messages().find("redefin"), std::string::npos) << what << "\n" << *text << again.messages();
        EXPECT_EQ(again.dump(), netlist.dump()) << what << "\n" << *text;
        EXPECT_EQ(again.write(), text) << what;
        return *text;
    }
}

TEST(VerilogWriter, WhatANetlistReadKeepsIsWrittenBack)
{
    const std::string bodies[] = {
        "INV u (.A(a), .Y(y));",
        "wire n; INV u (.A(a), .Y(n)); INV v (.A(n), .Y(y));",
        "INV u (.A(a), .Y());",
        "wire [3:0] w; INV u (.A(w[3]), .Y(w[1]));",
        "wire [0:3] w; ADD u (.A(w[1:2]), .S(w[0:1]), .P(w[2:3]));",
        "ADD u (.A(d[2:1]), .S(q), .P());",
        "ADD u (.A({a, b}), .S({y, q[0]}), .P(d[3:2]));",
        "ADD u (.A({d[1], d[2]}), .S({q[0], q[1]}), .P({a, a}));",
        "ADD u (.A({1'b1, a})); ADD v (.A(2'b0x)); ADD w (.A(2'bz1));",
        "INV u (.A(1'b0), .Y(y)); INV v (.A(1'h1)); INV w (.A('1));",
        "parameter P = 1'b1; INV u (.A(P), .Y(y));",
        "wire \\w[3] ; INV u (.A(\\w[3] ), .Y(y));",
        "wire \\a/b ; wire \\x.y ; INV \\u/1 (.A(\\a/b ), .Y(\\x.y ));",
        "wire \\wire , \\endmodule , \\logic ; INV \\module (.A(\\wire ), .Y(\\logic )); INV u (.A(\\endmodule ));",
        "wire [1:0] \\r[0] ; INV u (.A(\\r[0] [1]), .Y(\\r[0] [0])); ADD v (.A(\\r[0] ));",
        "wire [-1:-2] w; ADD u (.A(w)); INV v (.A(w[-1]));",
        "wire [0:0] w; INV u (.A(w[0]), .Y(y));",
        "wire [1:0][1:0] w; INV u (.A(w[0][1]), .Y(w[1][0]));",
        "wire n; INV u (.A(a), .Y(n)); assign y = n; assign q = {a, n};",
        "wire n, m; INV u (.A(a), .Y(n)); assign y = m; assign m = n;",
        "INV u (.A(a), .Y(y)); assign q = 2'b01;",
        "wire n; INV u (.A(n), .Y(y)); assign n = 1'bz;",
        "supply0 g; supply1 [1:0] v; PWR u (.A(a), .Y(y), .VDD(v[0]), .VSS(g)); PWR w (.VDD(v[1]));",
        "genvar i; for (i = 0; i < 2; i = i + 1) begin : g wire w; INV u (.A(d[i]), .Y(w)); INV v (.A(w), .Y(q[i])); end",
        "INV u [1:0] (.A(d[1:0]), .Y(q));",
        "NONE u (.P(a), .Q(1'b0), .R(), .S(4'h3)); NONE v (a, , y); NONE w (.\\p[1] (a)); NONE #(8, \"x\") k (a); NONE #(.W(3)) j (.P(a));",
        "RAM #(.W(8)) u (.A(a), .Q(y)); RAM v (.A(a)); RAM #(.M(\"b c\")) w (.A(a)); RAM #(.W(8), .M(\"z\")) x (.A(b));",
    };
    for (const std::string &body : bodies)
    {
        const Netlist netlist(top(body));
        ASSERT_EQ(netlist.result, 0) << body << "\n" << netlist.messages();
        expect_same(netlist, body);
    }
}

TEST(VerilogWriter, HierarchyAndPorts)
{
    const std::string sources[] = {
        // A module used twice is written once, before both that use it.
        "module sub (input [1:0] A, output Y); INV u (.A(A[0]), .Y(Y)); endmodule\n"
        "module mid (input A, output Y); sub s (.A({A, A}), .Y(Y)); endmodule\n"
        "module top (input a, output y, z); mid m (.A(a), .Y(y)); sub s (.A({a, 1'b0}), .Y(z)); endmodule\n",
        // Ports on nets of other names, two ports on one net, and part of a bus.
        "module sub (.p(n), .q({w[0], m}), r, .s(r)); input n; output [1:0] w; output m; output r; INV u (.A(n), .Y(r)); endmodule\n"
        "module top (input a, output [1:0] y, output z); sub s (.p(a), .q(y), .r(z)); endmodule\n",
        "module top (.p(d[2:1])); input [3:0] d; INV u (.A(d[2]), .Y()); INV v (.A(d[0])); endmodule\n",
        // Port order and ranges.
        "module top (z, a, m); input [0:2] a; output z; inout [5:4] m; ADD u (.A(a[0:1]), .P(m)); INV v (.A(a[2]), .Y(z)); endmodule\n",
        "module top (input a, output y, inout supply1 VDD, inout supply0 VSS); PWR u (.A(a), .Y(y), .VDD(VDD), .VSS(VSS)); endmodule\n",
        // A module of assigns only, and one of a constant.
        "module through (input A, output Y); assign Y = A; endmodule\nmodule tie (output Y); assign Y = 1'b1; endmodule\n"
        "module top (input a, output y, z); through t (.A(a), .Y(y)); tie u (.Y(z)); endmodule\n",
        // One module per set of parameter values.
        "module sub (A, Y); parameter W = 1; input [W-1:0] A; output Y; INV u (.A(A[W-1]), .Y(Y)); endmodule\n"
        "module top (input [2:0] a, output y, z); sub #(.W(3)) s (.A(a), .Y(y)); sub t (.A(a[0]), .Y(z)); endmodule\n",
    };
    for (const std::string &source : sources)
    {
        const Netlist netlist(source);
        ASSERT_EQ(netlist.result, 0) << source << "\n" << netlist.messages();
        const auto text = netlist.write();
        ASSERT_TRUE(text) << source << text.error();
        if (source.find("#(") == std::string::npos)
            expect_same(netlist, source);
    }

    const Netlist variants(sources[6]);
    EXPECT_EQ(*variants.write(), "module sub_W3 (A, Y);\n  input [2:0] A;\n  output Y;\n  INV u (.A(A[2]), .Y(Y));\nendmodule\n\n"
                                 "module sub (A, Y);\n  input [0:0] A;\n  output Y;\n  INV u (.A(A), .Y(Y));\nendmodule\n\n"
                                 "module top (a, y, z);\n  input [2:0] a;\n  output y;\n  output z;\n"
                                 "  sub_W3 s (.A(a), .Y(y));\n  sub t (.A(a[0]), .Y(z));\nendmodule\n\n");
}

TEST(VerilogWriter, WritesAPlainNetlist)
{
    const Netlist netlist(top("wire [3:0] w; wire n; INV u (.A(d[3]), .Y(w[0])); ADD v (.A(w[1:0]), .S({q[0], y}), .P({n, 1'b0})); assign w[1] = n;"));
    EXPECT_EQ(*netlist.write(), "module top (a, b, d, y, q);\n  input a;\n  input b;\n  input [3:0] d;\n  output y;\n  output [1:0] q;\n"
                                "  wire [3:0] w;\n  wire n;\n  assign w[1] = n;\n"
                                "  INV u (.A(d[3]), .Y(w[0]));\n  ADD v (.A(w[1:0]), .S({q[0], y}), .P({n, 1'b0}));\nendmodule\n\n");
}

// A module's logic isn't kept, so what is left of it isn't the module.
TEST(VerilogWriter, AModuleThatLeftLogicOutIsAnError)
{
    for (const char *body : {"INV u (.A(a), .Y()); assign y = a & b;", "INV u (.A(a), .Y()); and g (y, a, b);", "INV u (.A(a), .Y()); reg r; always @(a) r = b;",
                             "INV u (.A(a), .Y()); wand w;"})
    {
        const auto text = Netlist(top(body)).write();
        ASSERT_FALSE(text) << body;
        EXPECT_NE(text.error().find("module top: what was read had more than connections"), std::string::npos) << text.error();
    }
    const auto logic = Netlist(top("assign y = a & b;")).write();
    ASSERT_FALSE(logic);
    EXPECT_NE(logic.error().find("module top has no instances or joined nets to write. The read left out: 1 assign(s) of logic: y = a & b"), std::string::npos)
        << logic.error();
}

TEST(VerilogWriter, RtlIsAnError)
{
    const std::string path = le::test::scratch_path("writer_rtl.v");
    std::ofstream(path) << "module top (input [3:0] a); INV u (.A(b)); endmodule\n";
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_rtl({path}, root, "lib"), 0);
    std::filesystem::remove(path);
    std::ostringstream out;
    const auto report = write_verilog(out, root, root.get_design_schematic(find_design_by_name(root, "top")));
    ASSERT_FALSE(report);
    EXPECT_NE(report.error().find("read with -rtl"), std::string::npos) << report.error();
}

TEST(VerilogWriter, CellsAreLeftOutAndNamed)
{
    const std::string source = "module empty (input A); endmodule\nmodule model (input A, output Y); assign Y = ~A; endmodule\n" +
                               top("INV u (.A(a)); empty e (.A(b)); empty f (.A(b)); model m (.A(a), .Y(y)); RAM #(.W(2)) r (.A(a));");
    const Netlist netlist(source);
    std::ostringstream out;
    const auto report = write_verilog(out, netlist.root, netlist.schematic());
    ASSERT_TRUE(report) << report.error();
    EXPECT_EQ(report->modules, 1u);
    EXPECT_EQ(report->instances, 5u);
    EXPECT_EQ(report->left_out, (std::vector<std::string>{"INV", "empty", "model", "RAM"}));

    // The ones with nothing in them, on request; a model's logic is still missing.
    std::ostringstream all;
    const auto with_empty = write_verilog(all, netlist.root, netlist.schematic(), {.empty_modules = true});
    ASSERT_TRUE(with_empty) << with_empty.error();
    EXPECT_EQ(with_empty->left_out, std::vector<std::string>{"model"});
    EXPECT_NE(all.str().find("module empty (A);\n  input A;\nendmodule\n"), std::string::npos) << all.str();
}

TEST(VerilogWriter, AnUnconnectedBitOfABusGetsAWire)
{
    Netlist netlist(top("wire unconnected_1; ADD u (.A({a, b}), .S(q)); INV v (.A(unconnected_1), .Y(y));"));
    netlist.root.get_pin(netlist.root.get_pin_by_name(netlist.instance("u"), "A[1]"))->net = NetId{};
    netlist.root.delete_pin(netlist.root.get_pin_by_name(netlist.instance("u"), "S[0]"));
    const auto text = netlist.write();
    ASSERT_TRUE(text) << text.error();
    EXPECT_NE(text->find("  wire unconnected_2;\n  wire unconnected_3;\n  ADD u (.A({unconnected_2, b}), .S({unconnected_3, q[0]}), .P());\n"), std::string::npos) << *text;
    EXPECT_EQ(Netlist(*text).result, 0);
}

// Objects made or changed after the read can be what Verilog has no way to say.
TEST(VerilogWriter, WhatVerilogCantSayIsAnError)
{
    const struct
    {
        void (*edit)(Netlist &);
        const char *error;
    } cases[] = {
        {[](Netlist &n) { n.root.create_pin({.instance = n.instance("u"), .name = "Z"}); }, "instance u has a pin Z, but INV has no such port"},
        {[](Netlist &n) { n.root.create_net({.schematic = n.schematic(), .name = "u"}); }, "instance u has the name of a net"},
        {[](Netlist &n) { n.root.create_net({.schematic = n.schematic(), .name = "q"}); }, "a net and a bus are both named q"},
        {[](Netlist &n) { n.root.create_net({.schematic = n.schematic(), .name = "x y"}); }, "the name 'x y' can't be written"},
        {[](Netlist &n) { n.root.create_instance({.schematic = n.schematic(), .name = "i"}); }, "instance i has no reference design or name"},
        {[](Netlist &n) { n.root.create_instance({.schematic = n.schematic(), .name = "i", .rtl_text = "x"}); }, "instance i stands for source code"},
        {[](Netlist &n) { n.root.get_pin(n.root.get_pin_by_name(n.instance("u"), "Y"))->net = NetId{};
                          n.root.get_pin(n.root.get_pin_by_name(n.instance("u"), "Y"))->raw_expression = "{a, b}"; }, "is connected to '{a, b}'"},
        {[](Netlist &n) { n.root.delete_port(n.root.get_port_by_name(n.schematic(), "d[1]")); }, "port bus d has bits missing"},
        {[](Netlist &n) { n.root.get_port(n.root.get_port_by_name(n.schematic(), "y"))->net = n.net("a"); }, "net a is on ports of different directions"},
        {[](Netlist &n) { n.root.get_port(n.root.get_port_by_name(n.schematic(), "y"))->net = NetId{}; }, "port y is on no net, but there is a net of its name"},
        {[](Netlist &n) { n.root.get_instance(n.instance("u"))->parameters.push_back("W=2"); }, ""},
        {[](Netlist &n)
         {
             const LibraryId other = n.root.create_library({.name = "other"});
             const DesignId inv = n.root.create_design({.library = other, .name = "INV"});
             n.root.create_instance({.schematic = n.schematic(), .name = "i", .reference_name = "INV", .reference_design = inv});
         },
         "two libraries have a design INV"},
    };
    for (const auto &[edit, error] : cases)
    {
        Netlist netlist(top("INV u (.A(a), .Y(y)); ADD v (.S(q)); ADD w (.A(d[1:0]), .P(d[3:2]));"));
        ASSERT_EQ(netlist.result, 0) << netlist.messages();
        edit(netlist);
        const auto text = netlist.write();
        EXPECT_EQ(text.has_value(), std::string_view(error).empty()) << error;
        if (!text)
            EXPECT_NE(text.error().find(error), std::string::npos) << text.error();
    }
}

// A name decides whether a net is a bus's bit: that is how it reads back.
TEST(VerilogWriter, RenamedAndDeletedBits)
{
    Netlist netlist(top("wire [2:0] w; INV u (.A(w[2]), .Y(w[1])); INV v (.A(w[0]), .Y(y));"));
    netlist.root.update_net(netlist.net("w[1]"), SchematicId{}, std::nullopt, std::nullopt, std::nullopt, std::optional<std::string>("n"), std::nullopt, std::nullopt,
                            std::nullopt, std::nullopt);
    netlist.root.delete_port(netlist.root.get_port_by_name(netlist.schematic(), "d[3]"));
    const auto text = netlist.write();
    ASSERT_TRUE(text) << text.error();
    EXPECT_NE(text->find("INV u (.A(w[2]), .Y(n));"), std::string::npos) << *text;
    EXPECT_NE(text->find(".d(d[2:0])"), std::string::npos) << *text;
    EXPECT_EQ(Netlist(*text).result, 0);
}

// The cells of a LEF library have ports from its pins, and their supply
// pins are left out when nothing connects to them.
TEST(VerilogWriter, CellsFromLef)
{
    Root root;
    const LibraryId library = root.create_library({.name = "lib"});
    const DesignId cell = root.create_design({.library = library, .name = "RAM2"});
    const AbstractId abstract = root.create_abstract({.design = cell});
    for (const char *name : {"D[0]", "D[1]"})
        root.create_terminal({.abstract = abstract, .name = name, .direction = SignalDirection::INPUT});
    root.create_terminal({.abstract = abstract, .name = "VDD", .direction = SignalDirection::INOUT, .use = SignalUse::POWER});
    const DesignId design = root.create_design({.library = library, .name = "top"});
    const SchematicId schematic = root.create_schematic({.design = design});
    const NetId a = root.create_net({.schematic = schematic, .name = "a"}), b = root.create_net({.schematic = schematic, .name = "b"});
    const InstanceId instance = root.create_instance({.schematic = schematic, .name = "u", .reference_name = "RAM2", .reference_design = cell});
    root.create_pin({.instance = instance, .name = "D[0]", .net = a});
    root.create_pin({.instance = instance, .name = "D[1]", .net = b});
    root.create_pin({.instance = instance, .name = "VDD"});
    std::ostringstream out;
    const auto report = write_verilog(out, root, schematic);
    ASSERT_TRUE(report) << report.error();
    EXPECT_EQ(out.str(), "module top ();\n  wire a;\n  wire b;\n  RAM2 u (.D({b, a}));\nendmodule\n\n");
    EXPECT_TRUE(report->left_out.empty());
}
