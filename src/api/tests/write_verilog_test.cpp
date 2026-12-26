// write_verilog through the session: after edits, undo, and a save and
// reload, the file written is the netlist as it then is.

#include "session_test.hpp"
#include "../le_handle.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <string>

namespace
{
    namespace fs = std::filesystem;
    using namespace le;

    const char *const kLef = "VERSION 5.8 ;\nUNITS DATABASE MICRONS 1000 ; END UNITS\n"
                             "MACRO INV\n  CLASS CORE ;\n  SIZE 1 BY 1 ;\n  PIN A DIRECTION INPUT ; END A\n  PIN Y DIRECTION OUTPUT ; END Y\n"
                             "  PIN VDD DIRECTION INOUT ; USE POWER ; END VDD\nEND INV\n"
                             "MACRO INV4\n  CLASS CORE ;\n  SIZE 1 BY 1 ;\n  PIN A DIRECTION INPUT ; END A\n  PIN Y DIRECTION OUTPUT ; END Y\nEND INV4\n"
                             "MACRO RAM\n  CLASS BLOCK ;\n  SIZE 1 BY 1 ;\n  PIN D[0] DIRECTION INPUT ; END D[0]\n  PIN D[1] DIRECTION INPUT ; END D[1]\nEND RAM\n"
                             "END LIBRARY\n";
    const char *const kNetlist = "module top (input a, input [1:0] d, output y);\n  wire n;\n  INV u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n"
                                 "  RAM r (.D({d[0], n}));\nendmodule\n";
    const char *const kHead = "module top (a, d, y);\n  input a;\n  input [1:0] d;\n  output y;\n";

    struct WriteVerilog : test::SessionTest
    {
        fs::path dir;

        void SetUp() override
        {
            dir = test::scratch_path("le_write_verilog");
            fs::create_directories(dir);
            std::ofstream(dir / "cells.lef") << kLef;
            ASSERT_TRUE(typed("read_lef", [&] { return write().read_lef((dir / "cells.lef").string(), "lib").has_value(); }));
            ASSERT_TRUE(read_netlist(kNetlist));
            open_top();
        }
        void TearDown() override { fs::remove_all(dir); }

        void open_top()
        {
            const DesignId top = design_named("top");
            WriteView view = write();
            ASSERT_TRUE(view.set_current_schematic(view.root().get_design_schematic(top)));
        }
        bool typed(const std::string &label, const std::function<bool()> &run)
        {
            write().begin_command(label);
            const bool ok = run();
            write().end_command(ok);
            return ok;
        }
        bool read_netlist(const std::string &text)
        {
            std::ofstream(dir / "in.v") << text;
            const std::string paths[] = {(dir / "in.v").string()};
            return typed("read_verilog", [&] { return write().read_verilog(paths, true, "lib").has_value(); });
        }
        static std::string contents(const fs::path &path)
        {
            std::ifstream in(path);
            return {std::istreambuf_iterator<char>(in), {}};
        }
        std::string written()
        {
            const auto done = write().write_verilog((dir / "out.v").string());
            return done ? contents(dir / "out.v") : "error: " + done.error();
        }
        SchematicId top() { return read().current_schematic(); }
        NetId net(const std::string &name) { const SchematicId id = top(); return read().root().get_net_by_name(id, name); }
        InstanceId instance(const std::string &name) { const SchematicId id = top(); return read().root().get_instance_by_name(id, name); }
        PinId pin(const std::string &of, const std::string &name) { const InstanceId id = instance(of); return read().root().get_pin_by_name(id, name); }
    };
}

// The cells' stub modules and unconnected supply pins aren't written.
TEST_F(WriteVerilog, ANetlistOfLefCells)
{
    EXPECT_EQ(written(), std::string(kHead) + "  wire n;\n  INV u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n  RAM r (.D({d[0], n}));\nendmodule\n\n");
}

TEST_F(WriteVerilog, FollowsEditsAndUndo)
{
    const std::string before = written();
    const auto edit = [&](const char *label, const std::function<bool(WriteView &)> &change, const std::string &expected)
    {
        ASSERT_TRUE(typed(label, [&] { WriteView view = write(); return change(view); })) << label;
        EXPECT_EQ(written(), expected) << label;
        ASSERT_TRUE(write().undo()) << label;
        EXPECT_EQ(written(), before) << label;
        ASSERT_TRUE(write().redo()) << label;
        EXPECT_EQ(written(), expected) << label;
        ASSERT_TRUE(write().undo()) << label;
    };
    const std::string tail = "  RAM r (.D({d[0], n}));\nendmodule\n\n";
    const SchematicId schematic = top();
    const DesignId inv4 = design_named("INV4");
    const PinId v_a = pin("v", "A");
    const InstanceId u = instance("u"), r = instance("r");
    const NetId n = net("n"), a = net("a"), y = net("y");

    edit("buffer", [&](WriteView &view)
         {
             const NetId b = view.create_net({.schematic = schematic, .name = "b"}).value();
             const InstanceId buffer = view.create_instance({.schematic = schematic, .name = "eco/1", .reference_name = "INV4", .reference_design = inv4}).value();
             return view.create_pin({.instance = buffer, .name = "A", .net = n}) && view.create_pin({.instance = buffer, .name = "Y", .net = b}) &&
                    view.update_pin(v_a, {.net = b}).has_value();
         },
         std::string(kHead) + "  wire n;\n  wire b;\n  INV u (.A(a), .Y(n));\n  INV v (.A(b), .Y(y));\n  RAM r (.D({d[0], n}));\n  INV4 \\eco/1  (.A(n), .Y(b));\nendmodule\n\n");
    edit("swap", [&](WriteView &view)
         {
             return view.delete_pin(view.root().get_pin_by_name(u, "VDD")) &&
                    view.update_instance(u, {.reference_design = inv4, .reference_name = "INV4"}).has_value();
         },
         std::string(kHead) + "  wire n;\n  INV4 u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n" + tail);
    edit("rename", [&](WriteView &view) { return view.update_net(n, {.name = "n[0]"}) && view.update_instance(u, {.name = "always"}).has_value(); },
         std::string(kHead) + "  wire \\n[0] ;\n  INV \\always  (.A(a), .Y(\\n[0] ));\n  INV v (.A(\\n[0] ), .Y(y));\n  RAM r (.D({d[0], \\n[0] }));\nendmodule\n\n");
    edit("tie", [&](WriteView &view) { return view.update_net(n, {.constant = LogicValue::ONE}).has_value(); },
         std::string(kHead) + "  wire n;\n  assign n = 1'b1;\n  INV u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n" + tail);
    // Assigning to an input isn't allowed, and a join has no direction.
    edit("join", [&](WriteView &view) { return view.update_net(a, {.joined_to = y}).has_value(); },
         std::string(kHead) + "  wire n;\n  assign y = a;\n  INV u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n" + tail);
    edit("parameters", [&](WriteView &view) { return view.update_instance(r, {.parameters = CompactVector<std::string>{"W=8", "M=\"a\""}}).has_value(); },
         std::string(kHead) + "  wire n;\n  INV u (.A(a), .Y(n));\n  INV v (.A(n), .Y(y));\n  RAM #(.W(8), .M(\"a\")) r (.D({d[0], n}));\nendmodule\n\n");
}

TEST_F(WriteVerilog, TheSameAfterSaveAndReload)
{
    const NetId n = net("n");
    const InstanceId r = instance("r");
    ASSERT_TRUE(write().update_net(n, {.constant = LogicValue::Z}));
    ASSERT_TRUE(write().update_instance(r, {.parameters = CompactVector<std::string>{"W=8"}}));
    const std::string before = written();
    EXPECT_NE(before.find("assign n = 1'bz;"), std::string::npos) << before;
    EXPECT_NE(before.find("RAM #(.W(8)) r "), std::string::npos) << before;
    ASSERT_TRUE(write().write_db((dir / "saved.led").string()));

    test::SessionHelpers fresh;
    ASSERT_TRUE(fresh.write().read_db((dir / "saved.led").string()));
    const DesignId top = fresh.design_named("top");
    const SchematicId schematic = fresh.read().root().get_design_schematic(top);
    ASSERT_TRUE(fresh.write().set_current_schematic(schematic));
    ASSERT_TRUE(fresh.write().write_verilog((dir / "fresh.v").string()));
    EXPECT_EQ(contents(dir / "fresh.v"), before);
}

TEST_F(WriteVerilog, AnErrorLeavesTheFileAsItWas)
{
    const std::string before = written();
    const SchematicId schematic = top();
    ASSERT_TRUE(write().create_net({.schematic = schematic, .name = "u"}));
    const std::string failed = written();
    EXPECT_NE(failed.find("error: "), std::string::npos);
    EXPECT_NE(failed.find("instance u has the name of a net"), std::string::npos) << failed;
    EXPECT_EQ(contents(dir / "out.v"), before);
    EXPECT_FALSE(fs::exists(dir / "out.v.tmp"));
    EXPECT_FALSE(write().write_verilog((dir / "none" / "out.v").string()));
}

// Something that isn't a file is written to, never replaced.
TEST_F(WriteVerilog, ADeviceIsWrittenToInPlace)
{
    EXPECT_TRUE(write().write_verilog("/dev/null"));
    EXPECT_TRUE(fs::is_character_file("/dev/null"));
    const auto full = write().write_verilog("/dev/full");
    ASSERT_FALSE(full);
    EXPECT_EQ(full.error(), "writing /dev/full failed");
    EXPECT_TRUE(fs::is_character_file("/dev/full"));
}

TEST_F(WriteVerilog, ALinkedFileStaysALink)
{
    std::ofstream(dir / "real.v") << "old";
    fs::create_symlink(dir / "real.v", dir / "out.v");
    EXPECT_NE(written().find("module top"), std::string::npos);
    EXPECT_TRUE(fs::is_symlink(dir / "out.v"));
    EXPECT_NE(contents(dir / "real.v").find("module top"), std::string::npos);
}

TEST_F(WriteVerilog, NeedsASchematic)
{
    test::SessionHelpers fresh;
    EXPECT_EQ(fresh.write().write_verilog((dir / "out.v").string()).error(), "no Schematic given and no current Schematic set");
    EXPECT_EQ(fresh.write().write_verilog((dir / "out.v").string(), SchematicId{99, 1}).error(), "the schematic given does not exist");
}

TEST_F(WriteVerilog, BadParametersAreRefused)
{
    const InstanceId u = instance("u");
    for (const CompactVector<std::string> &bad : {CompactVector<std::string>{"W"}, CompactVector<std::string>{"=1"}, CompactVector<std::string>{"W="}, CompactVector<std::string>{"W=1", "W=2"}})
        EXPECT_FALSE(write().update_instance(u, {.parameters = bad}));
}
