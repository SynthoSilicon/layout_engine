#include "../../database/library_helpers.hpp"
#include "../../test_support/scratch_dir.hpp"
#include "../leaf_instances.hpp"
#include "../sv_reader.hpp"
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>

#include "slang/syntax/AllSyntax.h"
#include "slang/text/SourceManager.h"

using namespace le;

namespace
{
    // How many instances are taken from `source`.
    size_t taken(const std::string &source, size_t shown_per_kind = 0)
    {
        slang::SourceManager source_manager;
        const std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> trees{slang::syntax::SyntaxTree::fromText(source, source_manager)};
        size_t count = 0;
        for (const auto &[module, leaves] : take_leaf_instances(trees, shown_per_kind))
            count += leaves.instances.size();
        return count;
    }

    // Everything a read makes and says, in order.
    std::string read_everything(const std::string &source)
    {
        const std::string path = le::test::scratch_path("leaf_instances.v");
        std::ofstream(path) << source;
        Root root;
        SVReader reader;
        const int result = reader.read_netlist({path}, root, "lib");
        std::filesystem::remove(path);

        std::string text = fmt::format("result {}\n", result);
        const auto net_name = [&](NetId id)
        {
            const NetData *net = root.get_net(id);
            return net ? net->name : std::string("-");
        };
        for (const DesignId design : root.get_design_ids())
        {
            const SchematicId schematic = root.get_design_schematic(design);
            text += fmt::format("design {} {}\n", design.index, root.get_design(design)->name);
            for (const PortId id : root.get_schematic_ports(schematic))
                text += fmt::format("  port {} {} {}\n", root.get_port(id)->name, int(root.get_port(id)->direction), net_name(root.get_port(id)->net));
            for (const NetId id : root.get_schematic_nets(schematic))
                text += fmt::format("  net {} {} joined {}\n", id.index, net_name(id), net_name(root.get_net(id)->joined_to));
            for (const InstanceId id : root.get_schematic_instances(schematic))
            {
                const InstanceData &instance = *root.get_instance(id);
                text += fmt::format("  instance {} {} {} {}\n", id.index, instance.name, instance.reference_name.value_or("-"), instance.reference_design.index);
                for (const PinId pin_id : root.get_instance_pins(id))
                {
                    const PinData &pin = *root.get_pin(pin_id);
                    text += fmt::format("    pin {} {} {} {} {}\n", pin_id.index, pin.name, pin.direction ? int(*pin.direction) : -1, net_name(pin.net),
                                        pin.raw_expression.value_or("-"));
                }
            }
        }
        for (const std::string &message : reader.messages())
            text += message + "\n";
        return text;
    }

    // `body` in a module with some nets, and leaf cells BUF and AND. An
    // attribute after a cell's module keeps its instances for slang.
    std::string netlist(const std::string &body, bool leaves = true)
    {
        const std::string keep = leaves ? "" : "(* keep *) ";
        return keep + "module BUF (A, Z, VDD);\n  input A;\n  output Z;\n  inout VDD;\nendmodule\n" +
               keep + "module AND (A, B, Z);\n  input A, B;\n  output Z;\nendmodule\n" +
               "module block (i, o);\n  input i;\n  output o;\n  AND g (.A(i), .B(i), .Z(o));\nendmodule\n"
               "module top (a, b, d, y, q);\n"
               "  input a, b;\n  input [3:0] d;\n  output y;\n  output [0:1] q;\n"
               "  wire y;\n  wire n1, n2, \\esc[7] , \\x/y ;\n  wire [7:4] w;\n  supply1 VDD;\n  wire signed s;\n  tri t;\n  reg v;\n" +
               body + "\nendmodule\n";
    }
}

TEST(LeafInstances, SimpleConnectionsAreTakenAndReadAsSlangReadsThem)
{
    const char *const bodies[] = {
        "AND u (.A(a), .B(b), .Z(y));",
        "AND u (.Z(n1), .B(n2), .A(n1));",
        "AND u (.A(d[3]), .B(w[4]), .Z(q[1]));",
        "AND u (.A(\\esc[7] ), .B(\\x/y ), .Z(w[7]));",
        "AND \\u/v[3]  (.A(a), .B(b), .Z(y));",
        "AND u (.A(1'b0), .B(1'b1), .Z(y));",
        "AND u (.A( 1 'b 0 ), .B(1'B1), .Z(y));",
        "AND u (.A(), .B(b), .Z());",
        "AND u (.A(a));",
        "AND u ();",
        "BUF u (.A(a), .Z(y));",
        "BUF u (.A(a), .Z(y), .VDD(n1));",
        "AND u (.A(implicit), .B(\\x/z ), .Z(y));",     // undeclared nets
        "AND u (.A(implicit), .B(implicit), .Z());",
    };
    for (const std::string body : bodies)
    {
        EXPECT_EQ(taken(netlist(body)), 2u) << body; // and block's
        EXPECT_EQ(taken(netlist(body, false)), 0u) << body;
        EXPECT_EQ(read_everything(netlist(body)), read_everything(netlist(body, false))) << body;
    }
}

TEST(LeafInstances, AnythingElseIsLeftForSlang)
{
    const char *const bodies[] = {
        "AND u (a, b, y);",                              // by position
        "AND u (.*);",                                   // by wildcard
        "AND u (.A(a), .B(b), .Z(y), .C(a));",           // no such port
        "AND u (.A(a), .A(b), .Z(y));",                  // connected twice
        "wire A; AND u (.A, .B(b), .Z(y));",             // implicit name
        "AND u (.A(d), .B(b), .Z(y));",                  // too wide
        "AND u (.A(d[4]), .B(b), .Z(y));",               // out of range
        "AND u (.A(a[0]), .B(b), .Z(y));",               // a select of a scalar
        "AND u (.A(d[1:1]), .B(b), .Z(y));",             // a range
        "AND u (.A({a}), .B(b), .Z(y));",                // a concatenation
        "AND u (.A(~a), .B(b), .Z(y));",                 // logic
        "AND u (.A(2'b01), .B(b), .Z(y));",              // a wide constant
        "AND u (.A(1'bx), .B(b), .Z(y));",               // not 0 or 1
        "AND u (.A(1), .B(b), .Z(y));",                  // no width
        "AND u (.A(a), .B(b), .Z(1'b0));",               // an output tied
        "AND u (.A(a), .B(b), .Z(a));",                  // an output on an input
        "AND u (.A(i), .B(b), .Z(y));",                  // undeclared, and named elsewhere
        "AND u (.A(implicit), .B(b), .Z(y)); assign n1 = implicit;",
        "AND u (.A(a), .B(b), .Z(implicit)); wire implicit_too = implicit;",
        "AND u (.A(implicit), .B(b), .Z(y)); parameter implicit = 1;",
        "AND u (.A(implicit), .B(b), .Z(y)); function implicit; input f; implicit = f; endfunction",
        "AND u (.A(implicit), .B(b), .Z(y)); block implicit (.i(a), .o(n1));",
        "AND u (.A(implicit[0]), .B(b), .Z(y));",
        "AND u (.A(\\w[4] ), .B(b), .Z(y));",             // clashes with a bit of w
        "AND u (.A(u), .B(b), .Z(y));",                  // the instance itself
        "BUF u (.A(a), .Z(y), .VDD(VDD));",              // a supply net
        "AND u (.A(s), .B(t), .Z(y));",                  // signed; tri
        "wire vectored [1:0] e; AND u (.A(e[0]), .B(b), .Z(y));",
        "AND u (.A(a), .B(b), .Z(v));",                  // a variable
        "AND #(1) u (.A(a), .B(b), .Z(y));",             // a parameter
        "AND u [1:0] (.A(a), .B(b), .Z(w[5:4]));",       // an array
        "AND (.A(a), .B(b), .Z(y));",                    // no name
        "(* keep *) AND u (.A(a), .B(b), .Z(y));",       // an attribute
        "AND u (.A(a), .B(b), .Z(y)), u2 (.A(a), .B(b), .Z(n1));",
        "if (1) begin : gen AND u (.A(a), .B(b), .Z(y)); end",
        "CELL u (.A(a), .B(b), .Z(y));",                 // no module
        "block u (.i(a), .o(y));",                       // not a leaf
        "AND n1 (.A(a), .B(b), .Z(y));",                 // a net's name
        "AND u (.A(a), .B(b), .Z(y)); AND u (.A(a), .B(b), .Z(n1));",
        "AND u (.A(a), .B(b), .Z(y)); assign n1 = u.A;", // named elsewhere
        "AND u (.A(a), .B(b), .Z(y)); block u (.i(a), .o(n1));",
    };
    for (const std::string body : bodies)
    {
        EXPECT_EQ(taken(netlist(body)), 1u) << body; // only block's
        EXPECT_EQ(read_everything(netlist(body)), read_everything(netlist(body, false))) << body;
    }
}

// Undeclared nets that instances share, and those that keep instances for slang.
TEST(LeafInstances, UndeclaredNetsAreScalarWires)
{
    const auto same = [](const std::string &body, size_t count)
    {
        EXPECT_EQ(taken(netlist(body)), count) << body;
        EXPECT_EQ(read_everything(netlist(body)), read_everything(netlist(body, false))) << body;
    };
    same("BUF u1 (.A(a), .Z(e1)); BUF u2 (.A(e1), .Z(e2)); BUF u3 (.A(e2), .Z(y));", 4);
    // One left for slang is on the same net as one that isn't.
    same("BUF u1 (.A(a), .Z(e1)); BUF u2 (.A(e1), .Z(e2)); BUF u3 (e2, y, n1);", 2);
    same("BUF u1 (.A(a), .Z(e1)); BUF u2 (.A(e1), .Z(e2)); BUF u3 (.A(e2), .Z(y)); assign n1 = e1;", 2);
    // A net named like an instance, before it and after.
    same("BUF u1 (.A(a), .Z(u2)); BUF u2 (.A(b), .Z(y));", 1);
    same("BUF u2 (.A(b), .Z(y)); BUF u1 (.A(a), .Z(u2));", 1);
    // Another module's net of that name is declared, or is not.
    const std::string other = "module other (p); input p; BUF u9 (.A(p), .Z(e1)); endmodule\n";
    const std::string body = "BUF u1 (.A(a), .Z(e1)); BUF u2 (.A(e1), .Z(y));";
    EXPECT_EQ(taken(netlist(body) + other), 4u);
    EXPECT_EQ(read_everything(netlist(body) + other), read_everything(netlist(body, false) + other));
    const std::string declared = "module other (p); input p; wire e1; BUF u9 (.A(p), .Z(e1)); endmodule\n";
    EXPECT_EQ(taken(netlist(body) + declared), 2u);
    EXPECT_EQ(read_everything(netlist(body) + declared), read_everything(netlist(body, false) + declared));
    // Declared outside any module, or in a package.
    EXPECT_EQ(taken("wire e1;\n" + netlist(body)), 1u);
    EXPECT_EQ(read_everything("wire e1;\n" + netlist(body)), read_everything("wire e1;\n" + netlist(body, false)));
}

TEST(LeafInstances, DirectivesAndConstructsThatReachIntoInstancesLeaveThemAll)
{
    const std::string body = "AND u (.A(a), .B(b), .Z(y));";
    for (const std::string source : {"`default_nettype none\n" + netlist(body), "`unconnected_drive pull1\n" + netlist(body),
                                     netlist(body) + "module other; defparam top.u.P = 1; endmodule\n",
                                     netlist(body) + "module chk; endmodule\nmodule other; bind AND chk c (); endmodule\n",
                                     netlist(body) + "module AND (A, B, Z); input A, B; output Z; endmodule\n",
                                     netlist(body) + "primitive AND (Z, A, B); output Z; input A, B; table 0 0 : 0; endtable endprimitive\n"})
        EXPECT_EQ(taken(source), 0u) << source;
}

TEST(LeafInstances, OnlyAModuleOfScalarPortsIsALeaf)
{
    const std::string top = "module top (a, y); input a; output y; wire y; CELL u (.A(a), .Y(y)); endmodule\n";
    EXPECT_EQ(taken("module CELL (A, Y); input A; output Y; endmodule\n" + top), 1u);
    for (const std::string cell : {"module CELL (A, Y, B); input A; output Y; input [1:0] B; endmodule\n",
                                   "module CELL (A, Y, B); input A; output Y; endmodule\n",
                                   "module CELL (A, Y, A); input A; output Y; endmodule\n",
                                   "module CELL (A, Y); input A; output reg Y; endmodule\n",
                                   "module CELL (A, Y); input A; output Y; parameter P = 1; endmodule\n",
                                   "module CELL (A, Y); input A; output Y; assign Y = A; endmodule\n",
                                   "module CELL (A, .Y(z)); input A; output z; endmodule\n",
                                   "module CELL #(parameter P = 1) (A, Y); input A; output Y; endmodule\n",
                                   "module CELL (input A, output Y); endmodule\n"})
        EXPECT_EQ(taken(cell + top), 0u) << cell;
}

TEST(LeafInstances, AnsiPortsOfTheParentAreNets)
{
    const std::string cell = "module BUF (A, Z); input A; output Z; endmodule\n";
    const auto body = [](const std::string &a, const std::string &z)
    { return "module top (input a, b, input [3:0] d, e, output wire y, output logic l, output [1:0] q);\n  BUF u (.A(" + a + "), .Z(" + z + "));\nendmodule\n"; };
    for (const auto &[a, z] : {std::pair{"a", "y"}, {"b", "q[0]"}, {"d[3]", "y"}, {"e[0]", "q[1]"}})
    {
        EXPECT_EQ(taken(cell + body(a, z)), 1u) << a << " " << z;
        EXPECT_EQ(read_everything(cell + body(a, z)), read_everything("(* keep *) " + cell + body(a, z))) << a << " " << z;
    }
    for (const auto &[a, z] : {std::pair{"e", "y"}, {"a", "l"}, {"a", "b"}})
        EXPECT_EQ(taken(cell + body(a, z)), 0u) << a << " " << z;
}

TEST(LeafInstances, InstancesKeepTheirOrderAndWarningsTheirCount)
{
    // Two kinds of warning, past what is shown, among instances of both sorts.
    std::string body;
    for (int i = 0; i < 40; ++i)
        body += i % 7 == 3   ? fmt::format("block u{} (.i(a), .o(n1));\n", i)
                : i % 7 == 5 ? fmt::format("AND u{} (.A(a), .B({{b}}), .Z());\n", i)
                : i % 2      ? fmt::format("BUF u{} (.A(a), .Z());\n", i)
                             : fmt::format("AND u{} (.A(d[{}]), .B(b), .Z(w[5]));\n", i, i % 4);
    EXPECT_GT(taken(netlist(body), 10), 15u);
    const std::string text = read_everything(netlist(body));
    EXPECT_NE(text.find("more"), std::string::npos);
    EXPECT_EQ(text, read_everything(netlist(body, false)));
}

TEST(LeafInstances, InstancesFromAMacroKeepTheirPlace)
{
    const std::string body = "`define SUB(n) block n (.i(a), .o(n1));\n`define LEAF(n) AND n (.A(a), .B(b), .Z(n2));\n"
                             "`SUB(u1) AND u2 (.A(a), .B(b), .Z(y));\n`LEAF(u3) block u4 (.i(a), .o(n1));\nAND u5 (.A(a), .B(b), .Z(y));\n`SUB(u6)";
    EXPECT_EQ(taken(netlist(body)), 4u);
    EXPECT_EQ(read_everything(netlist(body)), read_everything(netlist(body, false)));
}

TEST(LeafInstances, EveryBodyOfAModuleWithParametersGetsThem)
{
    const std::string source = "module BUF (A, Z); input A; output Z; endmodule\n"
                               "module block (i, o); parameter W = 1; input [W-1:0] i; output o; wire n;\n"
                               "  BUF u1 (.A(n), .Z(o)); BUF u2 (.A(i[0]), .Z(n)); BUF u3 (.A(n)); endmodule\n"
                               "module top (a, d, x, y); input a; input [1:0] d; output x, y;\n"
                               "  block b1 (.i(a), .o(x)); block #(2) b2 (.i(d), .o(y)); endmodule\n";
    EXPECT_EQ(taken(source), 2u); // u2's net needs W
    EXPECT_EQ(read_everything(source), read_everything("(* keep *) " + source));
}

TEST(LeafInstances, AnUninstantiatedLeafIsStillRead)
{
    const std::string source = netlist("AND u (.A(a), .B(b), .Z(y));");
    EXPECT_NE(read_everything(source).find("port VDD"), std::string::npos); // BUF's
}
