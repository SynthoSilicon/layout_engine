#include "../../database/library_helpers.hpp"
#include "../sv_reader.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/syntax/SyntaxVisitor.h"

using namespace le;

namespace
{
    std::string fixture_path(const std::string &name)
    {
        return std::string(IO_TEST_FIXTURES_DIR) + "/" + name;
    }
}


// Milestone 3 spike (see the linked plan's own "Required spike" section):
// confirms slang's per-module diagnostic-location filtering design
// actually works before SVReader's real reader logic is built on top of
// it. rtl_invalid_body.sv has a module with a real parameter + generate-
// for loop + gate instantiations, plus a deliberately broken always_ff
// block in the same module (a missing right-hand-side expression).
TEST(SVReader, NetlistFlavorElaboratesGenerateInstancesDespiteBrokenAlwaysBlock)
{
    auto tree = slang::syntax::SyntaxTree::fromFile(fixture_path("rtl_invalid_body.sv"));
    ASSERT_TRUE(tree.has_value()) << "failed to open fixture";

    slang::ast::Compilation compilation;
    compilation.addSyntaxTree(tree.value());
    const auto &root = compilation.getRoot();

    // The broken always_ff block must actually have been flagged - a
    // test that didn't reproduce a diagnostic at all would prove nothing
    // about the filtering design.
    EXPECT_FALSE(compilation.getAllDiagnostics().empty());

    struct InstanceCountVisitor : public slang::ast::ASTVisitor<InstanceCountVisitor>
    {
        int bufx1_count = 0;
        void handle(const slang::ast::InstanceSymbol &symbol)
        {
            if (symbol.getDefinition().name == "BUFX1")
                ++bufx1_count;
            visitDefault(symbol);
        }
    };
    InstanceCountVisitor visitor;
    root.visit(visitor);

    // WIDTH defaults to 2 in the fixture - the generate-for loop must
    // still have elaborated both instances despite the broken always_ff
    // block elsewhere in the same module.
    EXPECT_EQ(visitor.bufx1_count, 2);
}

TEST(SVReader, RtlFlavorExtractsStructureAndConfinesDiagnosticsToTheBrokenBlock)
{
    auto tree = slang::syntax::SyntaxTree::fromFile(fixture_path("rtl_invalid_body.sv"));
    ASSERT_TRUE(tree.has_value()) << "failed to open fixture";

    const slang::syntax::ModuleDeclarationSyntax *spike_mixed_syntax = nullptr;
    const slang::syntax::HierarchyInstantiationSyntax *instantiation_syntax = nullptr;
    const slang::syntax::ProceduralBlockSyntax *always_syntax = nullptr;

    auto visitor = slang::syntax::makeSyntaxVisitor(
        [&](auto &self, const slang::syntax::ModuleDeclarationSyntax &node)
        {
            if (node.header->name.valueText() == "spike_mixed")
                spike_mixed_syntax = &node;
            self.visitDefault(node);
        },
        [&](auto &self, const slang::syntax::HierarchyInstantiationSyntax &node)
        {
            instantiation_syntax = &node;
            self.visitDefault(node);
        },
        [&](auto &self, const slang::syntax::ProceduralBlockSyntax &node)
        {
            always_syntax = &node;
            self.visitDefault(node);
        });
    tree.value()->root().visit(visitor);

    // The port list and the gate instantiation are exactly the kind of
    // structural content SVReader's own per-module fallback decision
    // (extract structured Port/Instance/Pin data vs. fall back to a
    // logic-cloud Instance) depends on - both must have parsed intact.
    ASSERT_NE(spike_mixed_syntax, nullptr);
    ASSERT_NE(spike_mixed_syntax->header->ports, nullptr);
    ASSERT_NE(instantiation_syntax, nullptr);
    EXPECT_EQ(instantiation_syntax->type.valueText(), "BUFX1");
    ASSERT_NE(always_syntax, nullptr);

    // The broken block must actually have been flagged.
    ASSERT_FALSE(tree.value()->diagnostics().empty());

    // Diagnostics from the broken always_ff block must not bleed into
    // the port list or the (structurally clean) gate instantiation.
    const auto port_list_range = spike_mixed_syntax->header->ports->sourceRange();
    const auto instantiation_range = instantiation_syntax->sourceRange();
    const auto always_range = always_syntax->sourceRange();

    bool any_diagnostic_in_always_block = false;
    for (const auto &diag : tree.value()->diagnostics())
    {
        EXPECT_FALSE(port_list_range.contains(diag.location)) << "diagnostic leaked into the port list";
        EXPECT_FALSE(instantiation_range.contains(diag.location)) << "diagnostic leaked into the gate instantiation";
        if (always_range.contains(diag.location))
            any_diagnostic_in_always_block = true;
    }
    EXPECT_TRUE(any_diagnostic_in_always_block);
}

// Milestone 4 (netlist flavor): gate_netlist_clean.v has a parameter-sized
// generate-for loop instantiating INV by name, plus AND2 instantiated
// once with named and once with positional connections, including a bus
// net (mid) connected via bit-select in every case.
TEST(SVReader, NetlistReadPopulatesPortsInstancesAndPins)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("gate_netlist_clean.v")}, root, "test_lib"), 0);

    const DesignId top_id = find_design_by_name(root, "top");
    ASSERT_TRUE(top_id.valid());
    const SchematicId schematic_id = root.get_design_schematic(top_id);
    ASSERT_TRUE(schematic_id.valid());

    ASSERT_TRUE(root.get_port_by_name(schematic_id, "clk").valid());
    // "in"/"out" are both [WIDTH-1:0] = [1:0] buses (WIDTH defaults to 2) -
    // no scalar "in"/"out" Port exists anymore, replaced by one Port per
    // bit plus a PortBus grouping (see schema.py's own PortBus comment).
    const PortBusId out_bus = root.get_port_bus_by_name(schematic_id, "out");
    ASSERT_TRUE(out_bus.valid());
    const PortBusData *out_bus_data = root.get_port_bus(out_bus);
    ASSERT_NE(out_bus_data, nullptr);
    EXPECT_EQ(out_bus_data->msb, 1);
    EXPECT_EQ(out_bus_data->lsb, 0);

    const PortId out0_port = root.get_port_by_name(schematic_id, "out[0]");
    ASSERT_TRUE(out0_port.valid());
    const PortData *out0_data = root.get_port(out0_port);
    ASSERT_NE(out0_data, nullptr);
    EXPECT_EQ(out0_data->bus, out_bus);
    ASSERT_TRUE(out0_data->bit_index.has_value());
    EXPECT_EQ(*out0_data->bit_index, 0);
    ASSERT_TRUE(root.get_port_by_name(schematic_id, "out[1]").valid());

    // WIDTH defaults to 2 - the generate-for loop must have elaborated
    // both INV instances, plus the two hand-written AND2 instances.
    const auto instance_ids = root.get_schematic_instances(schematic_id);
    ASSERT_EQ(instance_ids.size(), 4u);

    int inv_count = 0;
    int and2_count = 0;
    InstanceId first_inv_id;
    for (const auto id : instance_ids)
    {
        const InstanceData *data = root.get_instance(id);
        ASSERT_NE(data, nullptr);
        ASSERT_TRUE(data->reference_name.has_value());
        EXPECT_TRUE(data->reference_design.valid());
        if (*data->reference_name == "INV")
        {
            if (!first_inv_id.valid())
                first_inv_id = id;
            ++inv_count;
        }
        else if (*data->reference_name == "AND2")
        {
            ++and2_count;
        }
    }
    EXPECT_EQ(inv_count, 2);
    EXPECT_EQ(and2_count, 2);

    // The two generate-created INV instances must be distinguishable by
    // name (both share the bare name "u_inv" in source - see
    // qualified_instance_name's own comment in sv_reader.cpp).
    ASSERT_TRUE(first_inv_id.valid());
    EXPECT_EQ(root.get_instance(first_inv_id)->name, "gen_inv[0].u_inv");

    // The first INV's own "A" pin connects to in[0] - a bus bit-select,
    // so it must resolve directly to the per-bit Net "in[0]" (see
    // schema.py's own Net.bus/.bit_index comment - the specific bit is
    // encoded in which Net this points at, not a separate field on Pin).
    const auto pin_ids = root.get_instance_pins(first_inv_id);
    ASSERT_EQ(pin_ids.size(), 2u);
    bool found_a_pin = false;
    for (const auto pin_id : pin_ids)
    {
        const PinData *pin = root.get_pin(pin_id);
        ASSERT_NE(pin, nullptr);
        if (pin->name == "A")
        {
            found_a_pin = true;
            ASSERT_TRUE(pin->net.valid());
            EXPECT_EQ(root.get_net(pin->net)->name, "in[0]");
        }
    }
    EXPECT_TRUE(found_a_pin);
}

// PortConnection::getExpression() (slang's own PortSymbols.cpp) always
// binds an Out/InOut-direction port's own connection expression through
// bindExplicitConnection with ASTFlags::LValue set, wrapping the real
// connected signal in an AssignmentExpression rather than handing it
// back directly - populate_pin_from_expression must unwrap to its
// left-hand side before classifying, or every single-bit net connected
// *only* as an output (never read as an input anywhere else, so no
// *other* connection ever creates a matching Net either) silently falls
// through to raw_expression and never gets a real Net at all. Every
// other existing fixture's own output-driven nets (e.g.
// gate_netlist_clean.v's "mid" bus above) happen to also be read
// elsewhere, which creates the Net via that *other* connection
// regardless - masking this gap until a real gate-level netlist's own
// dangling (output-only) internal signals exposed it.
TEST(SVReader, OutputOnlyConnectionsStillResolveToRealNets)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("gate_netlist_output_only_net.v")}, root, "test_lib"), 0);

    const DesignId top_id = find_design_by_name(root, "top");
    ASSERT_TRUE(top_id.valid());
    const SchematicId schematic_id = root.get_design_schematic(top_id);
    ASSERT_TRUE(schematic_id.valid());

    const NetId dangling_net = root.get_net_by_name(schematic_id, "dangling");
    ASSERT_TRUE(dangling_net.valid());

    bool found_y_pin = false;
    for (const auto instance_id : root.get_schematic_instances(schematic_id))
    {
        const InstanceData *inst = root.get_instance(instance_id);
        ASSERT_NE(inst, nullptr);
        if (!inst->reference_name.has_value() || *inst->reference_name != "BUF1")
            continue;
        for (const auto pin_id : root.get_instance_pins(instance_id))
        {
            const PinData *pin = root.get_pin(pin_id);
            ASSERT_NE(pin, nullptr);
            if (pin->name != "Y")
                continue;
            found_y_pin = true;
            EXPECT_EQ(pin->net, dangling_net);
            EXPECT_FALSE(pin->raw_expression.has_value());
        }
    }
    EXPECT_TRUE(found_y_pin);

    // A whole-bus output-only connection (e.g. an SRAM-style wide
    // data-out port) must still decompose into one real per-bit Net,
    // the same as the whole-bus *input* case already does.
    for (int bit = 0; bit < 4; ++bit)
    {
        const std::string bit_name = "wide_dangling[" + std::to_string(bit) + "]";
        EXPECT_TRUE(root.get_net_by_name(schematic_id, bit_name).valid()) << bit_name;
    }
}

// Milestone 4/5: an instance referencing a module never defined in the
// file being read (the common case for a real gate-level netlist
// referencing standard cells) stays unresolved until
// link_unresolved_instances() is told about a matching Design - e.g.
// after a later read_lef supplies the leaf cell.
TEST(SVReader, UndefinedLeafCellStaysUnresolvedUntilLinked)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("gate_netlist_undefined_leaf.v")}, root, "test_lib"), 0);

    const DesignId top_id = find_design_by_name(root, "top");
    ASSERT_TRUE(top_id.valid());
    const SchematicId schematic_id = root.get_design_schematic(top_id);
    const auto instance_ids = root.get_schematic_instances(schematic_id);
    ASSERT_EQ(instance_ids.size(), 1u);

    const InstanceId instance_id = instance_ids[0];
    const InstanceData *instance = root.get_instance(instance_id);
    ASSERT_NE(instance, nullptr);
    ASSERT_TRUE(instance->reference_name.has_value());
    EXPECT_EQ(*instance->reference_name, "BUFX1");
    EXPECT_FALSE(instance->reference_design.valid());

    // No matching Design exists yet - linking finds nothing to resolve.
    EXPECT_EQ(SVReader::link_unresolved_instances(root), 0u);
    EXPECT_FALSE(root.get_instance(instance_id)->reference_design.valid());

    // Simulate a later read_lef supplying the leaf cell's own Design.
    const LibraryId library_id = root.get_library_by_name("test_lib");
    const DesignId bufx1_id = root.create_design(DesignData{.library = library_id, .name = "BUFX1"});

    EXPECT_EQ(SVReader::link_unresolved_instances(root), 1u);
    EXPECT_EQ(root.get_instance(instance_id)->reference_design, bufx1_id);
}

// A synthesizer-flattened unpacked-array element's connection uses a
// Verilog escaped identifier (`\name`, terminated by whitespace).
// classify_simple_connection_text (used for
// undefined leaf cells like BUFX1 here, same as real standard cells)
// must recognize the escaped form and produce the same bracketed Net
// name a plain bus bit-select would (see that function's own comment for
// why slang's own source-range trivia rules mean a *plain* escaped
// identifier's connection text carries no embedded whitespace at all,
// while one immediately followed by a real bit-select does).
TEST(SVReader, EscapedIdentifierConnectionsResolveToTheSameBracketedNetNameAsAPlainBitSelect)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("gate_netlist_escaped_identifiers.v")}, root, "test_lib"), 0);

    const DesignId top_id = find_design_by_name(root, "top");
    ASSERT_TRUE(top_id.valid());
    const SchematicId schematic_id = root.get_design_schematic(top_id);

    // A plain escaped identifier with no further bit-select - the whole
    // net name is exactly the escaped text, brackets included literally.
    const NetId rkey_net = root.get_net_by_name(schematic_id, "rkey[1]");
    ASSERT_TRUE(rkey_net.valid());

    // An escaped identifier (itself a real 32-bit vector) plus a real
    // bit-select on top - resolves to the fully bracketed per-bit name,
    // not left as raw_expression.
    const NetId block_reg_bit_net = root.get_net_by_name(schematic_id, "block_reg[0][31]");
    ASSERT_TRUE(block_reg_bit_net.valid());

    bool found_scalar_pin = false;
    bool found_vector_bit_pin = false;
    for (const auto instance_id : root.get_schematic_instances(schematic_id))
    {
        for (const auto pin_id : root.get_instance_pins(instance_id))
        {
            const PinData *pin = root.get_pin(pin_id);
            ASSERT_NE(pin, nullptr);
            if (pin->name != "Z")
                continue;
            if (pin->net == rkey_net)
                found_scalar_pin = true;
            else if (pin->net == block_reg_bit_net)
                found_vector_bit_pin = true;
        }
    }
    EXPECT_TRUE(found_scalar_pin);
    EXPECT_TRUE(found_vector_bit_pin);
}

// Milestone 6 (RTL flavor): gate_netlist_clean.v's two AND2 instances sit
// directly at module scope (not nested in the generate-for loop like the
// INV instances), so the RTL flavor - which only extracts a top-level
// instantiation, not one nested inside a generate construct - should
// still find them as real Instances/Pins, while the generate region and
// genvar declaration each become their own logic-cloud Instance.
TEST(SVReader, RtlReadExtractsTopLevelInstantiationsAndFallsBackForGenerateRegions)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_rtl({fixture_path("gate_netlist_clean.v")}, root, "test_lib"), 0);

    const DesignId top_id = find_design_by_name(root, "top");
    ASSERT_TRUE(top_id.valid());
    const SchematicId schematic_id = root.get_design_schematic(top_id);
    ASSERT_TRUE(root.get_port_by_name(schematic_id, "clk").valid());
    ASSERT_TRUE(root.get_port_by_name(schematic_id, "out").valid());

    int and2_count = 0;
    int logic_cloud_count = 0;
    InstanceId and2_with_bit_select;
    for (const auto id : root.get_schematic_instances(schematic_id))
    {
        const InstanceData *data = root.get_instance(id);
        ASSERT_NE(data, nullptr);
        if (data->rtl_text.has_value())
        {
            ++logic_cloud_count;
            continue;
        }
        ASSERT_TRUE(data->reference_name.has_value());
        EXPECT_EQ(*data->reference_name, "AND2");
        ++and2_count;
        if (!and2_with_bit_select.valid())
            and2_with_bit_select = id;
    }
    EXPECT_EQ(and2_count, 2);
    EXPECT_GE(logic_cloud_count, 1); // the generate region (and genvar decl).

    // AND2's own "A" pin connects to a bus bit-select (mid[0] or mid[1] -
    // RTL flavor classifies this from its own verbatim connection text,
    // not an elaborated expression).
    ASSERT_TRUE(and2_with_bit_select.valid());
    bool found_bit_select_pin = false;
    for (const auto pin_id : root.get_instance_pins(and2_with_bit_select))
    {
        const PinData *pin = root.get_pin(pin_id);
        ASSERT_NE(pin, nullptr);
        if (pin->name == "A" && pin->net.valid())
        {
            const std::string &net_name = root.get_net(pin->net)->name;
            if (net_name == "mid[0]" || net_name == "mid[1]")
                found_bit_select_pin = true;
        }
    }
    EXPECT_TRUE(found_bit_select_pin);
}

// Milestone 6: rtl_invalid_body.sv's BUFX1 has a clean, trivial header
// (real Ports, no body content at all); spike_mixed's own broken
// always_ff block must become a logic-cloud Instance carrying both the
// verbatim source text and a diagnostic summary, without disturbing
// BUFX1's own separate Design. RTL flavor doesn't evaluate bit widths
// (unlike read_netlist) - spike_mixed's own "out" port must come back
// scalar (no PortBus) despite being declared [WIDTH-1:0] in source.
TEST(SVReader, RtlReadCreatesLogicCloudForBrokenAlwaysBlockWithoutDisturbingOtherModules)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_rtl({fixture_path("rtl_invalid_body.sv")}, root, "test_lib"), 0);

    const DesignId bufx1_id = find_design_by_name(root, "BUFX1");
    ASSERT_TRUE(bufx1_id.valid());
    const SchematicId bufx1_schematic = root.get_design_schematic(bufx1_id);
    EXPECT_TRUE(root.get_port_by_name(bufx1_schematic, "A").valid());
    EXPECT_TRUE(root.get_port_by_name(bufx1_schematic, "Z").valid());
    EXPECT_TRUE(root.get_schematic_instances(bufx1_schematic).empty());

    const DesignId spike_id = find_design_by_name(root, "spike_mixed");
    ASSERT_TRUE(spike_id.valid());
    const SchematicId spike_schematic = root.get_design_schematic(spike_id);
    const PortId out_port = root.get_port_by_name(spike_schematic, "out");
    ASSERT_TRUE(out_port.valid());
    EXPECT_FALSE(root.get_port(out_port)->bus.valid());

    bool found_always_ff_logic_cloud = false;
    for (const auto id : root.get_schematic_instances(spike_schematic))
    {
        const InstanceData *data = root.get_instance(id);
        ASSERT_NE(data, nullptr);
        if (data->rtl_text.has_value() && data->rtl_text->find("always_ff") != std::string::npos)
        {
            found_always_ff_logic_cloud = true;
            EXPECT_TRUE(data->diagnostic_summary.has_value());
        }
    }
    EXPECT_TRUE(found_always_ff_logic_cloud);
}

// A netlist's leaf modules attach to same-named cells another library
// already has (e.g. from LEF) - every instance of a cell to the same one,
// even after the first gave it a Schematic.
TEST(SVReaderLibraries, LeafModulesAttachToAnotherLibrarysCellsOnce)
{
    for (const bool netlist : {true, false})
    {
        Root root;
        const LibraryId cells = root.create_library(LibraryData{.name = "cells"});
        const DesignId inv = root.create_design(DesignData{.library = cells, .name = "INV"});
        const DesignId and2 = root.create_design(DesignData{.library = cells, .name = "AND2"});
        root.create_abstract(AbstractData{.design = inv});
        root.create_abstract(AbstractData{.design = and2});

        SVReader reader;
        const std::vector<std::string> files{fixture_path("gate_netlist_clean.v")};
        ASSERT_EQ(netlist ? reader.read_netlist(files, root, "top_lib") : reader.read_rtl(files, root, "top_lib"), 0);

        EXPECT_EQ(root.get_design_size(), 3u) << (netlist ? "netlist" : "rtl");
        EXPECT_TRUE(root.get_design_schematic(inv).valid());
        const DesignId top = root.get_design_by_name(root.get_library_by_name("top_lib"), "top");
        ASSERT_TRUE(top.valid());
        size_t resolved = 0;
        for (const InstanceId instance : root.get_schematic_instances(root.get_design_schematic(top)))
        {
            const DesignId reference = root.get_instance(instance)->reference_design;
            if (!reference.valid())
                continue; // read_rtl's logic clouds reference nothing
            ++resolved;
            EXPECT_TRUE(reference == inv || reference == and2) << root.get_instance(instance)->name;
        }
        EXPECT_EQ(resolved, netlist ? 4u : 2u); // read_rtl leaves the generate loop unexpanded
    }
}

// A module elaborated with non-default parameters gets its own Design, named
// the Design Compiler way and linked to the module's by base_design.
TEST(SVReader, ParameterVariantsGetTheirOwnDesigns)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("param_variants.v")}, root, "test_lib"), 0);

    const DesignId fifo = find_design_by_name(root, "fifo");
    const DesignId w8 = find_design_by_name(root, "fifo_WIDTH8");
    const DesignId w16 = find_design_by_name(root, "fifo_WIDTH16_DEPTH4");
    ASSERT_TRUE(fifo.valid());
    ASSERT_TRUE(w8.valid());
    ASSERT_TRUE(w16.valid());
    EXPECT_FALSE(find_design_by_name(root, "fifo_WIDTH4").valid()) << "an explicit default value is the default body";
    EXPECT_FALSE(root.get_design(fifo)->base_design.valid());
    EXPECT_EQ(root.get_design(w8)->base_design, fifo);
    EXPECT_EQ(root.get_design(w16)->base_design, fifo);

    const auto bus_msb = [&](DesignId design)
    {
        const PortBusId bus = root.get_port_bus_by_name(root.get_design_schematic(design), "d");
        return bus.valid() ? root.get_port_bus(bus)->msb : -1;
    };
    EXPECT_EQ(bus_msb(fifo), 3);
    EXPECT_EQ(bus_msb(w8), 7);
    EXPECT_EQ(bus_msb(w16), 15);

    const SchematicId top = root.get_design_schematic(find_design_by_name(root, "top"));
    const auto reference = [&](const char *instance) -> std::pair<std::string, DesignId>
    {
        const InstanceData *data = root.get_instance(root.get_instance_by_name(top, instance));
        return data ? std::pair{data->reference_name.value_or(""), data->reference_design} : std::pair{std::string(), DesignId{}};
    };
    EXPECT_EQ(reference("u_default"), (std::pair{std::string("fifo"), fifo}));
    EXPECT_EQ(reference("u_explicit_default"), (std::pair{std::string("fifo"), fifo}));
    EXPECT_EQ(reference("u_w8"), (std::pair{std::string("fifo_WIDTH8"), w8}));
    EXPECT_EQ(reference("u_w8_again"), (std::pair{std::string("fifo_WIDTH8"), w8})) << "8'd8 is the same value as 8";
    EXPECT_EQ(reference("u_w16"), (std::pair{std::string("fifo_WIDTH16_DEPTH4"), w16}));

    // A string value can't go in a name: the variant is named by a hash.
    const auto [tag_name, tag_variant] = reference("u_tag");
    EXPECT_TRUE(tag_name.starts_with("tag_")) << tag_name;
    EXPECT_EQ(tag_name.size(), std::string("tag_").size() + 16) << tag_name;
    ASSERT_TRUE(tag_variant.valid());
    EXPECT_EQ(root.get_design(tag_variant)->base_design, find_design_by_name(root, "tag"));
}

TEST(SVReader, AParameterVariantNeverTakesADeclaredModulesName)
{
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("param_variant_name_clash.v")}, root, "test_lib"), 0);

    const SchematicId top = root.get_design_schematic(find_design_by_name(root, "top"));
    const InstanceData *variant = root.get_instance(root.get_instance_by_name(top, "u_w8"));
    const InstanceData *real = root.get_instance(root.get_instance_by_name(top, "u_real"));
    ASSERT_NE(variant, nullptr);
    ASSERT_NE(real, nullptr);
    EXPECT_EQ(variant->reference_name, "fifo_WIDTH8_1");
    EXPECT_EQ(real->reference_name, "fifo_WIDTH8");
    EXPECT_NE(variant->reference_design, real->reference_design);
    EXPECT_FALSE(root.get_design(real->reference_design)->base_design.valid());
}

// A variant whose Design already exists without a Schematic (e.g. its
// hardened macro, read from LEF) gets the Schematic there.
TEST(SVReader, AParameterVariantFillsInAnExistingDesignOfItsName)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "test_lib"});
    const DesignId macro = root.create_design(DesignData{.library = library, .name = "fifo_WIDTH8"});
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({fixture_path("param_variants.v")}, root, "test_lib"), 0);

    EXPECT_EQ(find_design_by_name(root, "fifo_WIDTH8"), macro);
    EXPECT_TRUE(root.get_design_schematic(macro).valid());
    EXPECT_EQ(root.get_design(macro)->base_design, find_design_by_name(root, "fifo"));
}

namespace
{
    std::optional<SignalUse> net_use(const Root &root, SchematicId schematic, const std::string &name)
    {
        const NetData *net = root.get_net(root.get_net_by_name(schematic, name));
        EXPECT_NE(net, nullptr) << name;
        return net ? net->use : std::nullopt;
    }

    std::optional<SignalUse> port_use(const Root &root, SchematicId schematic, const std::string &name)
    {
        const PortData *port = root.get_port(root.get_port_by_name(schematic, name));
        EXPECT_NE(port, nullptr) << name;
        return port ? port->use : std::nullopt;
    }
}

TEST(SVReader, NetlistSupplyNetsArePowerAndGroundAndTheirPortsFollow)
{
    Root root;
    ASSERT_EQ(SVReader().read_netlist({fixture_path("supply_nets.v")}, root, "test_lib"), 0);
    const SchematicId top = root.get_design_schematic(find_design_by_name(root, "top"));
    ASSERT_TRUE(top.valid());
    EXPECT_EQ(net_use(root, top, "VDD"), SignalUse::POWER);
    EXPECT_EQ(net_use(root, top, "VSS"), SignalUse::GROUND);
    EXPECT_EQ(net_use(root, top, "gnd_int"), SignalUse::GROUND);
    EXPECT_EQ(net_use(root, top, "vb[0]"), SignalUse::POWER);
    EXPECT_EQ(net_use(root, top, "vb[1]"), SignalUse::POWER);
    EXPECT_EQ(net_use(root, top, "n1"), std::nullopt);
    EXPECT_EQ(net_use(root, top, "a"), std::nullopt);
    EXPECT_EQ(port_use(root, top, "VDD"), SignalUse::POWER);
    EXPECT_EQ(port_use(root, top, "VSS"), SignalUse::GROUND);
    EXPECT_EQ(port_use(root, top, "a"), std::nullopt);
}

TEST(SVReader, RtlSupplyNetsArePowerAndGroundAndTheirPortsFollow)
{
    Root root;
    ASSERT_EQ(SVReader().read_rtl({fixture_path("supply_nets.v")}, root, "test_lib"), 0);
    const SchematicId top = root.get_design_schematic(find_design_by_name(root, "top"));
    ASSERT_TRUE(top.valid());
    EXPECT_EQ(net_use(root, top, "VDD"), SignalUse::POWER);
    EXPECT_EQ(net_use(root, top, "VSS"), SignalUse::GROUND);
    EXPECT_EQ(net_use(root, top, "gnd_int"), SignalUse::GROUND);
    EXPECT_EQ(net_use(root, top, "n1"), std::nullopt);
    EXPECT_EQ(port_use(root, top, "VDD"), SignalUse::POWER);
    EXPECT_EQ(port_use(root, top, "VSS"), SignalUse::GROUND);
    EXPECT_EQ(port_use(root, top, "y"), std::nullopt);
    // A supply declaration is read, not kept as a logic cloud.
    for (const InstanceId id : root.get_schematic_instances(top))
        if (const std::optional<std::string> &text = root.get_instance(id)->rtl_text)
            EXPECT_EQ(text->find("supply"), std::string::npos) << *text;
}

TEST(SVReader, ReportsTheFirstFewDiagnosticsOfAKindAndCountsTheRest)
{
    // Every instance leaves both supply pins unconnected: 60 warnings of
    // one kind.
    const std::string path = le::test::scratch_path("repeated_diagnostics.v");
    {
        std::ofstream out(path);
        out << "module CELL (input A, inout VDD, inout VSS);\nendmodule\n";
        out << "module top (input a);\n";
        for (int i = 0; i < 30; ++i)
            out << "  CELL u" << i << " (.A(a));\n";
        out << "endmodule\n";
    }
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_netlist({path}, root, "test_lib"), 0);
    size_t shown = 0, summaries = 0;
    for (const std::string &line : reader.messages())
    {
        if (line.find("warning:") != std::string::npos && line.find("unconnected-inout-port") != std::string::npos)
            ++shown;
        if (line.find("50 more") != std::string::npos)
            ++summaries;
    }
    EXPECT_EQ(shown, 10u);
    EXPECT_EQ(summaries, 1u);
    EXPECT_EQ(root.get_schematic_instances(root.get_design_schematic(find_design_by_name(root, "top"))).size(), 30u);
}

// A Pin's name is unique within its Instance: read_rtl keeps the first of
// two connections to one port.
TEST(SVReader, RtlReadKeepsTheFirstOfTwoConnectionsToOnePort)
{
    const std::string path = le::test::scratch_path("twice_connected.v");
    {
        std::ofstream out(path);
        out << "module top (input a, input b);\n  CELL u1 (.A(a), .A(b));\nendmodule\n";
    }
    Root root;
    SVReader reader;
    ASSERT_EQ(reader.read_rtl({path}, root, "test_lib"), 0);
    const SchematicId top = root.get_design_schematic(find_design_by_name(root, "top"));
    const InstanceId u1 = root.get_instance_by_name(top, "u1");
    ASSERT_TRUE(u1.valid());
    ASSERT_EQ(root.get_instance_pins(u1).size(), 1u);
    const PinData *pin = root.get_pin(root.get_instance_pins(u1).front());
    EXPECT_EQ(pin->name, "A");
    EXPECT_EQ(root.get_net(pin->net)->name, "a");
    std::filesystem::remove(path);
}
