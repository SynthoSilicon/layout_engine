#include "../../database/flat_connectivity.hpp"
#include "../../database/library_helpers.hpp"
#include "../sv_reader.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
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

namespace
{
    // One read of a source given as text, and what connects to what in it.
    struct SourceRead
    {
        Root root;
        SVReader reader;
        int result = -1;

        explicit SourceRead(const std::string &source, bool netlist = true)
        {
            const std::string path = le::test::scratch_path("source_read.v");
            std::ofstream(path) << source;
            result = netlist ? reader.read_netlist({path}, root, "test_lib") : reader.read_rtl({path}, root, "test_lib");
            std::filesystem::remove(path);
        }

        std::string messages() const
        {
            std::string text;
            for (const std::string &message : reader.messages())
                text += message + "\n";
            return text;
        }

        SchematicId schematic(const std::string &design) const { return root.get_design_schematic(find_design_by_name(root, design)); }

        std::string net_name(NetId id) const
        {
            const NetData *net = root.get_net(id);
            return net ? net->name : "-";
        }

        // Every Pin of `instance` in `design`, in order: "A[1]=a A[0]=1'b0",
        // with "-" for one that is unconnected.
        std::string pins(const std::string &instance, const std::string &design = "top") const
        {
            std::string text;
            for (const PinId id : root.get_instance_pins(root.get_instance_by_name(schematic(design), instance)))
            {
                const PinData *pin = root.get_pin(id);
                text += (text.empty() ? "" : " ") + pin->name + "=" + pin->raw_expression.value_or(net_name(pin->net));
                if (pin->raw_expression && pin->net.valid())
                    text += "(and a net)";
            }
            return text;
        }

        // Every Port of `design` and the Net inside it.
        std::string ports(const std::string &design) const
        {
            std::string text;
            for (const PortId id : root.get_schematic_ports(schematic(design)))
                text += (text.empty() ? "" : " ") + root.get_port(id)->name + "=" + net_name(root.get_port(id)->net);
            return text;
        }
    };

    // `body` in a module with a few nets to connect, instantiating `sub`,
    // with a 2-bit input A and output Y, and others of other shapes.
    std::string connection_source(const std::string &body)
    {
        return "module sub (input [1:0] A, output [1:0] Y); endmodule\n"
               "module up (input [0:1] A); endmodule\n"
               "module wide (input [3:0] A, output [3:0] Y); endmodule\n"
               "module one (input A, output Y); endmodule\n"
               "module one_vector (input [0:0] A); endmodule\n"
               "module io (inout [1:0] P); endmodule\n"
               "module top (input a, b, input [3:0] d, input [0:3] r, output x, y, output [1:0] q);\n"
               "  parameter [1:0] P = 2'b10;\n"
               "  wire [1:0] w; wire [0:0] single; wire signed [1:0] s;\n"
               "  wire [1:0][1:0] two; wire [1:0] arr [0:1]; wire \\esc[7] ; wire \\e.v ;\n"
               "  wire [1:0] \\vec.x ;\n" +
               body + "\nendmodule\n";
    }
}

TEST(SVReaderConnections, EachBitOfABusPortGetsItsNet)
{
    const struct
    {
        const char *instantiation;
        const char *pins;
    } cases[] = {
        {"sub u (.A(w), .Y(q));", "A[1]=w[1] A[0]=w[0] Y[1]=q[1] Y[0]=q[0]"},
        {"sub u (.A({a, b}), .Y({x, y}));", "A[1]=a A[0]=b Y[1]=x Y[0]=y"},
        {"sub u ({a, b}, {x, y});", "A[1]=a A[0]=b Y[1]=x Y[0]=y"},
        {"sub u (.A(d[2:1]), .Y(d[1:0]));", "A[1]=d[2] A[0]=d[1] Y[1]=d[1] Y[0]=d[0]"},
        {"sub u (.A({d[0], 1'b0}), .Y());", "A[1]=d[0] A[0]=1'b0 Y[1]=- Y[0]=-"},
        {"sub u (.A(2'b0x));", "A[1]=1'b0 A[0]=1'bx Y[1]=- Y[0]=-"},
        {"sub u (.A({1'bz, a}));", "A[1]=1'bz A[0]=a Y[1]=- Y[0]=-"},
        {"sub u (.A(P));", "A[1]=1'b1 A[0]=1'b0 Y[1]=- Y[0]=-"},
        {"sub u (.A({P[1], a}));", "A[1]=1'b1 A[0]=a Y[1]=- Y[0]=-"},
        {"sub u (.A('1));", "A[1]=1'b1 A[0]=1'b1 Y[1]=- Y[0]=-"},
        {"sub u (.A({2{a}}));", "A[1]=a A[0]=a Y[1]=- Y[0]=-"},
        {"sub u (.A({{0{b}}, a, b}));", "A[1]=a A[0]=b Y[1]=- Y[0]=-"},
        {"sub u (.A(w[P[1]:0]));", "A[1]=w[1] A[0]=w[0] Y[1]=- Y[0]=-"},
        // Nested, with buses and part-selects inside.
        {"wide u (.A({{a, w}, b}), .Y({d[3:2], {x, y}}));", "A[3]=a A[2]=w[1] A[1]=w[0] A[0]=b Y[3]=d[3] Y[2]=d[2] Y[1]=x Y[0]=y"},
        {"wide u (.A({2{a, b}}));", "A[3]=a A[2]=b A[1]=a A[0]=b Y[3]=- Y[2]=- Y[1]=- Y[0]=-"},
        {"wide u (.A({r[1:2], d[1 +: 2]}));", "A[3]=r[1] A[2]=r[2] A[1]=d[2] A[0]=d[1] Y[3]=- Y[2]=- Y[1]=- Y[0]=-"},
        {"wide u (.A({r[1 +: 2], d[2 -: 2]}));", "A[3]=r[1] A[2]=r[2] A[1]=d[2] A[0]=d[1] Y[3]=- Y[2]=- Y[1]=- Y[0]=-"},
        // A port numbered upwards takes the leftmost bit first too.
        {"up u (.A({a, b}));", "A[0]=a A[1]=b"},
        {"up u (.A(d[3:2]));", "A[0]=d[3] A[1]=d[2]"},
        // One bit.
        {"one u (.A({a}), .Y({x}));", "A=a Y=x"},
        {"one u (.A(d[1:1]), .Y(d[3]));", "A=d[1] Y=d[3]"},
        {"one u (.A(single));", "A=single[0] Y=-"},
        {"one u (.A(1'b1));", "A=1'b1 Y=-"},
        {"one_vector u (.A(a));", "A[0]=a"},
        {"one_vector u (.A(single));", "A[0]=single[0]"},
        {"io u (.P({x, w[0]}));", "P[1]=x P[0]=w[0]"},
        // Narrower and wider than the port: aligned at the last bit.
        {"wide u (.A(w), .Y(q));", "A[3]=1'b0 A[2]=1'b0 A[1]=w[1] A[0]=w[0] Y[3]=- Y[2]=- Y[1]=q[1] Y[0]=q[0]"},
        {"wide u (.A(s));", "A[3]=s[1] A[2]=s[1] A[1]=s[1] A[0]=s[0] Y[3]=- Y[2]=- Y[1]=- Y[0]=-"},
        {"sub u (.A(d), .Y(d));", "A[1]=d[1] A[0]=d[0] Y[1]=d[1] Y[0]=d[0]"},
        {"sub u (.A({a, b, d[3]}), .Y({x, y, q[0]}));", "A[1]=b A[0]=d[3] Y[1]=y Y[0]=q[0]"},
        // Arrays, and escaped names.
        {"sub u (.A(two[1]), .Y(arr[0]));", "A[1]=two[1][1] A[0]=two[1][0] Y[1]=arr[0][1] Y[0]=arr[0][0]"},
        {"wide u (.A(two));", "A[3]=two[1][1] A[2]=two[1][0] A[1]=two[0][1] A[0]=two[0][0] Y[3]=- Y[2]=- Y[1]=- Y[0]=-"},
        {"sub u (.A(two[0][1:0]));", "A[1]=two[0][1] A[0]=two[0][0] Y[1]=- Y[0]=-"},
        {"sub u (.A({\\esc[7] , \\e.v }), .Y(\\vec.x ));", "A[1]=esc[7] A[0]=e.v Y[1]=vec.x[1] Y[0]=vec.x[0]"},
        // Errors to slang, which still say what connects to what.
        {"io u (.P(2'b10));", "P[1]=1'b1 P[0]=1'b0"},
        {"reg [1:0] v; io u (.P(v));", "P[1]=v[1] P[0]=v[0]"},
        {"reg v; io u (.P({v, a}));", "P[1]=v P[0]=a"},
    };
    for (const auto &[instantiation, pins] : cases)
    {
        const SourceRead read(connection_source(instantiation));
        EXPECT_EQ(read.result, 0) << instantiation << "\n" << read.messages();
        EXPECT_EQ(read.pins("u"), pins) << instantiation;
    }
}

TEST(SVReaderConnections, ANetlistConnectionThatCantBeReadIsAnError)
{
    const struct
    {
        const char *instantiation;
        const char *port;
        const char *reason;
    } cases[] = {
        {"sub u (.A({a & b, a}));", "A", "a & b"},
        {"sub u (.A(~w));", "A", "~w"},
        {"one u (.A(d[w]));", "A", "d[w]"},
        {"sub u (.A({a, d[w]}));", "A", "d[w]"},
        {"one u (.A(d[4]));", "A", "doesn't exist"},
        {"sub u (.A(d[4:3]));", "A", "d[4:3]"},
        {"sub u (.A({<<{w}}));", "A", "{<<{w}}"},
        {"one other (); one u (.A(other.A));", "A", "other.A"},
        {"CELL u (.B({a, b}));", "B", "2 bits"},
        {"CELL u (.B(w));", "B", "2 bits"},
        {"CELL u (.B(a & b));", "B", "a & b"},
        {"CELL u (.*);", ".*", "CELL"},
    };
    for (const auto &[instantiation, port, reason] : cases)
    {
        const SourceRead read(connection_source(instantiation));
        EXPECT_NE(read.result, 0) << instantiation;
        EXPECT_NE(read.messages().find("ERROR: "), std::string::npos) << instantiation;
        for (const std::string text : {std::string("instance u: "), std::string(port), std::string(reason)})
            EXPECT_NE(read.messages().find(text), std::string::npos) << instantiation << "\n" << read.messages();
        EXPECT_EQ(read.root.get_design_size(), 0u) << instantiation; // rolled back
    }
}

TEST(SVReaderConnections, UnreadableConnectionsAreCountedPastTheFirstFew)
{
    std::string body;
    for (int i = 0; i < 14; ++i)
        body += "  one u" + std::to_string(i) + " (.A(~a));\n";
    const SourceRead read(connection_source(body));
    EXPECT_NE(read.result, 0);
    EXPECT_NE(read.messages().find("instance u9:"), std::string::npos);
    EXPECT_EQ(read.messages().find("instance u10:"), std::string::npos);
    EXPECT_NE(read.messages().find("4 more"), std::string::npos) << read.messages();
}

// With no module or LEF cell only one-bit connections are certain.
TEST(SVReaderConnections, OneBitConnectionsOfAnUndefinedCell)
{
    const struct
    {
        const char *instantiation;
        const char *pins;
    } cases[] = {
        {"CELL u (.B(a), .C(d[1]), .D(\\esc[7] ), .E(\\vec.x [1]));", "B=a C=d[1] D=esc[7] E=vec.x[1]"},
        {"CELL u (.B({a}), .C(d[2:2]), .D(single), .E(two[1][0]));", "B=a C=d[2] D=single[0] E=two[1][0]"},
        {"CELL u (.B(1'b0), .C(), .D(0), .E(P));", "B=1'b0 C=- D=0 E=2'b10"},
        {"CELL u (.a, .B(implicit_net));", "a=a B=implicit_net"},
        {"CELL u (a, (b));", "$pos0=a $pos1=b"},
    };
    for (const auto &[instantiation, pins] : cases)
    {
        const SourceRead read(connection_source(instantiation));
        EXPECT_EQ(read.result, 0) << instantiation << "\n" << read.messages();
        EXPECT_EQ(read.pins("u"), pins) << instantiation;
    }
}

// Generate loops select by genvar, inside concatenations too.
TEST(SVReaderConnections, GenvarSelectsInAConcatenation)
{
    const SourceRead read(connection_source("genvar i; generate for (i = 0; i < 2; i = i + 1) begin : g\n"
                                            "  sub u (.A({d[i], d[2*i+1:2*i]}), .Y({w[i], q[i]}));\nend endgenerate"));
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(read.pins("g[0].u"), "A[1]=d[1] A[0]=d[0] Y[1]=w[0] Y[0]=q[0]");
    EXPECT_EQ(read.pins("g[1].u"), "A[1]=d[3] A[0]=d[2] Y[1]=w[1] Y[0]=q[1]");
}

TEST(SVReaderConnections, PortsThatRenameOrJoinInternalNets)
{
    const SourceRead read("module joined (.Q({q1, q0}), A, .S(v[2:1]));\n"
                          "  output q1, q0; input A; input [3:0] v;\n  wire A;\nendmodule\n"
                          "module ansi (input .X({p, n}), output .Z(z[1])); wire p, n; wire [1:0] z; endmodule\n"
                          "module matrix (input [1:0][0:1] M); endmodule\n"
                          "module top (input a, b, output x, y);\n"
                          "  wire [3:0] m;\n"
                          "  joined u (.Q({x, y}), .A(a), .S({a, b}));\n"
                          "  joined p (m[1:0], b, m[3:2]);\n"
                          "  joined e (.A(a));\n"
                          "  joined n (.Q({m[2:1]}), .A(a), .S({a, m[3]}));\n"
                          "  matrix k (.M(m));\n"
                          "endmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(read.ports("joined"), "Q[1]=q1 Q[0]=q0 A=A S[2]=v[2] S[1]=v[1]");
    EXPECT_EQ(read.pins("u"), "Q[0]=y Q[1]=x A=a S[2]=a S[1]=b");
    EXPECT_EQ(read.pins("p"), "Q[0]=m[0] Q[1]=m[1] A=b S[2]=m[3] S[1]=m[2]");
    EXPECT_EQ(read.pins("n"), "Q[0]=m[1] Q[1]=m[2] A=a S[2]=a S[1]=m[3]");
    EXPECT_EQ(read.pins("e"), "Q[1]=- Q[0]=- A=a S[2]=- S[1]=-");
    EXPECT_EQ(read.ports("ansi"), "X[1]=p X[0]=n Z=z[1]");
    EXPECT_EQ(read.ports("matrix"), "M[1][0]=M[1][0] M[1][1]=M[1][1] M[0][0]=M[0][0] M[0][1]=M[0][1]");
    EXPECT_EQ(read.pins("k"), "M[1][0]=m[3] M[1][1]=m[2] M[0][0]=m[1] M[0][1]=m[0]");

    const PortBusId bus = read.root.get_port_bus_by_name(read.schematic("joined"), "Q");
    ASSERT_TRUE(bus.valid());
    EXPECT_EQ(read.root.get_port_bus(bus)->msb, 1);
    const PortId q1 = read.root.get_port_by_name(read.schematic("joined"), "Q[1]");
    EXPECT_EQ(read.root.get_port(q1)->bus, bus);
    EXPECT_EQ(read.root.get_port(q1)->direction, SignalDirection::OUTPUT);
}

// Nets join through the hierarchy at pins and ports of one name, so a
// concatenation carries each net to its bit inside.
TEST(SVReaderConnections, AConcatenationJoinsNetsAcrossTheHierarchy)
{
    const SourceRead read("module leaf (input A); endmodule\n"
                          "module sub (input [1:0] A, input [0:0] B); leaf l1 (.A(A[1])); leaf l0 (.A(A[0])); leaf lb (.A(B)); endmodule\n"
                          "module top (input a, b, c); sub u (.A({a, b}), .B(c)); endmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    const auto connectivity = FlatConnectivity::build(read.root, find_design_by_name(read.root, "top"));
    ASSERT_TRUE(connectivity.has_value());
    const FlatConnectivity &flat = **connectivity;
    std::map<std::string, std::string> net_of_leaf;
    for (const FlatConnectivity::Pin &pin : flat.pins())
        net_of_leaf[read.root.get_instance(flat.leaves()[pin.leaf].instance)->name] =
            pin.net == FlatConnectivity::none ? "-" : read.net_name(flat.nets()[pin.net].canonical.net);
    EXPECT_EQ(net_of_leaf, (std::map<std::string, std::string>{{"l1", "a"}, {"l0", "b"}, {"lb", "c"}}));
}

// A net may be connected above its declaration, whatever its width.
TEST(SVReaderConnections, ANetDeclaredAfterItsUseIsConnected)
{
    const SourceRead read(connection_source("one u (.A(late), .Y(x)); sub v (.A(late_bus), .Y({late, y})); one k (.A(a), .Y); wire late, Y; wire [1:0] late_bus;"));
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(read.pins("u"), "A=late Y=x");
    EXPECT_EQ(read.pins("v"), "A[1]=late_bus[1] A[0]=late_bus[0] Y[1]=late Y[0]=y");
    EXPECT_EQ(read.pins("k"), "A=a Y=Y");
    EXPECT_EQ(read.messages().find("used before"), std::string::npos) << read.messages();
}

TEST(SVReaderConnections, AnUndeclaredNameIsAnError)
{
    const SourceRead read("`default_nettype none\nmodule one (input wire A); endmodule\nmodule top (input wire a); one u (.A(nope)); endmodule\n");
    EXPECT_NE(read.result, 0);
    EXPECT_NE(read.messages().find("instance u: port A can't be connected: its expression has the error reported above"), std::string::npos) << read.messages();
}

TEST(SVReaderConnections, AnUnreadableConnectionToAJoinedPortNamesThePort)
{
    const SourceRead read("module joined (.Q({q1, q0})); input q1, q0; endmodule\n"
                          "module top (input [1:0] d); joined u (.Q(d & 2'b01)); endmodule\n");
    EXPECT_NE(read.result, 0);
    EXPECT_NE(read.messages().find("instance u: port Q can't be connected"), std::string::npos) << read.messages();
}

TEST(SVReaderConnections, APortWithNoNameIsAnError)
{
    const SourceRead read("module unnamed ({a, b}); input a, b; endmodule\nmodule top (input [1:0] d); unnamed u (d); endmodule\n");
    EXPECT_NE(read.result, 0);
    EXPECT_NE(read.messages().find("module unnamed: port with no name"), std::string::npos) << read.messages();
}

// -rtl knows no widths, so it can't split a connection, and says so.
TEST(SVReaderConnections, RtlWarnsOfTheConnectionsItLeavesAsText)
{
    const SourceRead read(connection_source("sub u (.A({a, b}), .Y(w)); one v (.A(1'b0), .Y(x)); one n (.a); one k (.*);"), false);
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(read.pins("u"), "A={a, b} Y=w");
    EXPECT_EQ(read.pins("n"), "a=a");
    EXPECT_NE(read.messages().find("WARNING: read_verilog: 2 connection(s) left without a net by -rtl"), std::string::npos) << read.messages();
    EXPECT_NE(read.messages().find("u.A({a, b}), k(.*)"), std::string::npos) << read.messages();

    EXPECT_EQ(SourceRead(connection_source("one v (.A(1'b0), .Y(x));"), false).messages().find("WARNING"), std::string::npos);
}

namespace
{
    // Every net of `design` joined to another, by name: "x=a y=a".
    std::string joins(const SourceRead &read, const std::string &design = "top")
    {
        std::set<std::string> found;
        for (const NetId id : read.root.get_schematic_nets(read.schematic(design)))
            if (const NetData *net = read.root.get_net(id); net->joined_to.valid())
                found.insert(net->name + "=" + read.net_name(net->joined_to));
        std::string text;
        for (const std::string &join : found)
            text += (text.empty() ? "" : " ") + join;
        return text;
    }

    // `body` in a module with an instance, so it isn't a cell.
    std::string assign_source(const std::string &body)
    {
        return "module buffer (input A, output Y); endmodule\n"
               "module top (input a, b, input [3:0] d, output x, y, output [1:0] q);\n"
               "  wire n; wire [1:0] w; wire [3:0] f;\n  buffer u (.A(a), .Y(n));\n" +
               body + "\nendmodule\n";
    }
}

TEST(SVReaderAssigns, EachBitIsJoinedToTheNetThatDrivesIt)
{
    const std::pair<const char *, const char *> cases[] = {
        {"assign x = n;", "x=n"},
        {"assign x = n, y = n;", "x=n y=n"}, // two ports on one net
        {"assign {x, y} = d[2:1];", "x=d[2] y=d[1]"},
        {"assign q = {a, b};", "q[0]=b q[1]=a"},
        {"assign w[1] = d[3];", "w[1]=d[3]"},
        {"assign f = {2{w}};", "f[0]=w[0] f[1]=w[1] f[2]=w[0] f[3]=w[1]"},
        {"assign q = d;", "q[0]=d[0] q[1]=d[1]"},          // the low bits
        {"wire m = a;", "m=a"},                            // declared with its value
        {"wire [1:0] m = {b, n}, k = m;", "k[0]=m[0] k[1]=m[1] m[0]=n m[1]=b"},
        {"assign x = later; wire later;", "x=later"},
        {"assign x = x;", ""},
        {"wire i, j; assign i = j; assign j = i;", "i=j"}, // no loop
        {"wire i; assign i = a; assign i = b;", "a=b i=a"}, // two drivers: all one signal
        {"wire [2:0] c; assign c[1] = c[0]; assign c[2] = c[1]; assign c[0] = c[2]; assign c[0] = a; assign c[2] = a;", "c[0]=a c[1]=c[0] c[2]=c[1]"},
        {"if (1) begin assign x = a; end", "x=a"},
        {"if (0) begin assign x = a; end", ""},
        {"genvar i; for (i = 0; i < 2; i = i + 1) begin : g assign q[i] = d[i + 2]; end", "q[0]=d[2] q[1]=d[3]"},
    };
    for (const auto &[body, expected] : cases)
    {
        const SourceRead read(assign_source(body));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(joins(read), expected) << body;
        EXPECT_EQ(read.messages().find("WARNING"), std::string::npos) << body << "\n" << read.messages();
    }
}

namespace
{
    // Every net of `design` tied to a constant, by name: "k=0 t=1".
    std::string constants(const SourceRead &read, const std::string &design = "top")
    {
        std::set<std::string> found;
        for (const NetId id : read.root.get_schematic_nets(read.schematic(design)))
            if (const NetData *net = read.root.get_net(id); net->constant)
                found.insert(net->name + "=" + "01xz"[static_cast<int>(*net->constant)]);
        std::string text;
        for (const std::string &constant : found)
            text += (text.empty() ? "" : " ") + constant;
        return text;
    }

    std::string left_out(const SourceRead &read, const std::string &design = "top")
    {
        return read.root.get_schematic(read.schematic(design))->left_out.value_or("");
    }
}

TEST(SVReaderAssigns, AConstantTiesTheNet)
{
    const std::pair<const char *, const char *> cases[] = {
        {"assign x = 1'b0;", "x=0"},
        {"assign {x, y} = {1'b1, a};", "x=1"},
        {"assign q = 2'b10;", "q[0]=0 q[1]=1"},
        {"assign q = 2'bxz;", "q[0]=z q[1]=x"},
        {"wire t = 1'b1;", "t=1"},
        {"parameter P = 2; assign q = P;", "q[0]=0 q[1]=1"},
        {"supply0 g; supply1 [1:0] v; buffer i (.A(g), .Y(v[0]));", "g=0 v[0]=1 v[1]=1"},
        {"assign x = n;", ""},
    };
    for (const auto &[body, expected] : cases)
    {
        const SourceRead read(assign_source(body));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(constants(read), expected) << body;
        EXPECT_EQ(read.messages().find("WARNING"), std::string::npos) << body << "\n" << read.messages();
        EXPECT_EQ(left_out(read), "") << body;
    }
    EXPECT_EQ(joins(SourceRead(assign_source("assign {x, y} = {1'b1, a};"))), "y=a");

    const SourceRead rtl("module top (input supply0 G); supply1 v; endmodule\n", false);
    EXPECT_EQ(constants(rtl), "G=0 v=1");
    EXPECT_EQ(left_out(rtl), "widths, parameters and all but instances (read with -rtl)");
}

TEST(SVReaderAssigns, WhatIsNotConnectivityIsLeftOutWithAWarning)
{
    const SourceRead logic(assign_source("assign x = a & b; assign y = a; wire t = ~a;"));
    ASSERT_EQ(logic.result, 0) << logic.messages();
    EXPECT_EQ(joins(logic), "y=a");
    EXPECT_NE(logic.messages().find("WARNING: read_verilog: 2 assign(s) of logic left out"), std::string::npos) << logic.messages();
    EXPECT_NE(logic.messages().find("top: x = a & b, top: t = ~a"), std::string::npos) << logic.messages();
    EXPECT_EQ(left_out(logic), "2 assign(s) of logic: x = a & b, t = ~a");

    const std::pair<const char *, const char *> cases[] = {
        {"reg r; always @(a) r = b;", "1 always or initial block(s) or alias(es): always on line 5"},
        {"reg r; initial r = 0;", "1 always or initial block(s) or alias(es): initial on line 5"},
        {"wire r; alias r = n;", "1 always or initial block(s) or alias(es): alias on line 5"},
        {"reg r = a;", "1 assign(s) of logic: r = a"},
        {"wand r; assign r = a; assign r = b;", "1 net(s) of a kind other than wire: wand r"},
        {"tri1 r;", "1 net(s) of a kind other than wire: tri1 r"},
        {"not i (x, a); assign y = !a;", "1 assign(s) of logic: y = !a; 1 built-in gate(s) or UDP(s): not i"},
        {"tri r; uwire s;", ""},
    };
    for (const auto &[body, expected] : cases)
    {
        const SourceRead read(assign_source(body));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(left_out(read), expected) << body;
        EXPECT_EQ(read.messages().find("WARNING") == std::string::npos, std::string_view(expected).empty()) << body << "\n" << read.messages();
    }
}

// A module with no instances is a cell, so its logic is its model's.
TEST(SVReaderAssigns, ACellsAssignsAreRecordedButItsLogicIsNotWarnedOf)
{
    const SourceRead read("module gate (input A, B, output Y, Z); assign Y = A & B; assign Z = 1'b0; endmodule\n"
                          "module through (input A, output Y); assign Y = A; endmodule\n"
                          "module top (input a, b, output x, y, z); gate g (a, b, x, y); through t (b, z); endmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(read.messages().find("logic"), std::string::npos) << read.messages();
    EXPECT_EQ(read.messages().find("constant"), std::string::npos) << read.messages();
    EXPECT_NE(read.messages().find("1 module(s) join nets by assign but have no instances"), std::string::npos) << read.messages();
    EXPECT_NE(read.messages().find(": through"), std::string::npos) << read.messages();
    EXPECT_EQ(joins(read, "through"), "Y=A");
    EXPECT_EQ(left_out(read, "gate"), "1 assign(s) of logic: Y = A & B");
    EXPECT_EQ(constants(read, "gate"), "Z=0");
    EXPECT_EQ(left_out(read, "through"), "");
    const auto flat = FlatConnectivity::build(read.root, find_design_by_name(read.root, "top")).value();
    EXPECT_EQ(flat->leaves().size(), 2u);
}

TEST(SVReaderAssigns, AnAssignJoinsNetsAcrossTheHierarchy)
{
    const SourceRead read("module leaf (input A); endmodule\n"
                          "module sub (input A, output Y); wire m; assign Y = m; assign m = A; leaf l (.A(m)); endmodule\n"
                          "module top (input a, output x, y); wire w; sub u (.A(a), .Y(w)); assign x = w, y = w; leaf t (.A(y)); endmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    const auto flat = FlatConnectivity::build(read.root, find_design_by_name(read.root, "top")).value();
    const auto net = flat->net({.id = read.root.get_net_by_name(read.schematic("top"), "w")});
    ASSERT_NE(net, FlatConnectivity::none);
    EXPECT_EQ(flat->net_pins(net).size(), 2u);
    EXPECT_EQ(flat->net_ports(net).size(), 3u);
    EXPECT_EQ(read.net_name(flat->nets()[net].canonical.net), "a");
}

namespace
{
    // Each instance of `design` with its pins, in name order.
    std::string instances(const SourceRead &read, const std::string &design = "top")
    {
        std::set<std::string> found;
        for (const InstanceId id : read.root.get_schematic_instances(read.schematic(design)))
        {
            const std::string name = read.root.get_instance(id)->name;
            found.insert(name + "(" + read.pins(name, design) + ")");
        }
        std::string text;
        for (const std::string &instance : found)
            text += (text.empty() ? "" : " ") + instance;
        return text;
    }

    // `body` in a module after a cell INV, or with INV undefined.
    std::string generate_source(const std::string &body, bool defined)
    {
        return std::string(defined ? "module INV (input A, output Y); endmodule\n" : "") +
               "module top (input [1:0] a, output [1:0] y);\n  genvar i, j;\n" + body + "\nendmodule\n";
    }
}

namespace
{
    // Every NetBus of `design` and the Nets that are its bits, in name
    // order: "w[3:0]=w[2],w[3]".
    std::string buses(const SourceRead &read, const std::string &design = "top")
    {
        std::map<std::string, std::string> found;
        for (const NetBusId id : read.root.get_schematic_net_buses(read.schematic(design)))
        {
            const NetBusData *bus = read.root.get_net_bus(id);
            std::map<int, std::string> bits;
            for (const NetId net_id : read.root.get_schematic_nets(read.schematic(design)))
                if (const NetData *net = read.root.get_net(net_id); net->bus == id)
                    bits[net->bit_index.value_or(-1)] = net->name;
            std::string &text = found[fmt::format("{}[{}:{}]", bus->name, bus->msb, bus->lsb)];
            for (const auto &[bit, name] : bits)
                text += (text.empty() ? "" : ",") + name;
        }
        std::string text;
        for (const auto &[bus, bits] : found)
            text += (text.empty() ? "" : " ") + bus + "=" + bits;
        return text;
    }

    // `body` in a module with a cell to connect, defined or not.
    std::string bus_source(const std::string &body, bool defined = true)
    {
        return std::string(defined ? "module INV (input A, output Y); endmodule\n" : "") + "module top (input a, output y);\n" + body + "\nendmodule\n";
    }
}

TEST(SVReaderBuses, ADeclaredVectorsNetsAreBitsOfItsBus)
{
    const std::pair<const char *, const char *> cases[] = {
        {"wire [3:0] w; INV u (.A(w[2]), .Y(w[3]));", "w[3:0]=w[2],w[3]"},
        {"wire [0:3] w; INV u (.A(w[1]), .Y(y));", "w[0:3]=w[1]"},
        {"wire [-1:-2] w; INV u (.A(w[-2]), .Y(y));", "w[-1:-2]=w[-2]"},
        {"logic [1:0] w; INV u (.A(w[1]), .Y(y));", "w[1:0]=w[1]"},
        {"wire [0:0] w; INV u (.A(w[0]), .Y(y));", "w[0:0]=w[0]"},
        {"wire [1:0] w; assign w[1] = a; INV u (.A(a), .Y(y));", "w[1:0]=w[1]"},
        {"wire [1:0] w; INV u (.A(a), .Y(y));", ""},                       // nothing connects to it
        {"wire \\w[1] ; INV u (.A(\\w[1] ), .Y(y));", ""},                 // a net of that name
        {"wire [1:0] \\r[0] ; INV u (.A(\\r[0] [1]), .Y(y));", "r[0][1:0]=r[0][1]"},
        {"if (1) begin : b wire [1:0] w; INV u (.A(w[1]), .Y(y)); end", "b.w[1:0]=b.w[1]"},
        {"wire [1:0][1:0] w; INV u (.A(w[1][0]), .Y(y));", ""},            // not one vector
    };
    for (const auto &[body, expected] : cases)
        for (const bool defined : {true, false})
        {
            const SourceRead read(bus_source(body, defined));
            EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
            EXPECT_EQ(buses(read), expected) << body << (defined ? "" : " with no INV");
        }
}

TEST(SVReaderBuses, APortsInternalNetHasItsBus)
{
    const SourceRead read("module INV (input A, output Y); endmodule\n"
                          "module top (.p(n), q); input [1:0] n; output [1:0] q; INV u (.A(n[0]), .Y(q[1])); endmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(buses(read), "n[1:0]=n[0],n[1] q[1:0]=q[0],q[1]");
}

// \w[0] is not bit 0 of w in Verilog, but their Nets have one name.
TEST(SVReaderBuses, ANameThatIsAlsoABusBitIsAnError)
{
    const char *clashes[] = {
        "wire [1:0] w; wire \\w[0] ; INV u (.A(a), .Y(w[0])); INV v (.A(\\w[0] ), .Y(y));",
        "wire \\w[0] ; wire [1:0] w; INV u (.A(a), .Y(w[0])); INV v (.A(\\w[0] ), .Y(y));",
        "wire [1:0] \\w[0] ; wire [1:0][1:0] w; INV u (.A(a), .Y(w[0][1])); INV v (.A(\\w[0] [1]), .Y(y));",
        "wire \\w[0][1] ; wire [1:0] w [0:1]; INV u (.A(a), .Y(w[0][1])); INV v (.A(\\w[0][1] ), .Y(y));",
        "wire \\b.w ; if (1) begin : b wire w; INV u (.A(a), .Y(w)); end INV v (.A(\\b.w ), .Y(y));",
        "wire [1:0] \\b.w ; if (1) begin : b wire [1:0] w; INV u (.A(a), .Y(w[0])); end INV v (.A(\\b.w [0]), .Y(y));",
    };
    for (const char *body : clashes)
    {
        const SourceRead read(bus_source(body));
        EXPECT_NE(read.result, 0) << body;
        EXPECT_NE(read.messages().find("Rename one of them"), std::string::npos) << body << "\n" << read.messages();
        EXPECT_FALSE(read.schematic("top").valid()) << body;
    }

    const char *fine[] = {
        "wire [1:0] w; wire \\w[2] ; INV u (.A(a), .Y(w[0])); INV v (.A(\\w[2] ), .Y(y));",  // w has no bit 2
        "wire [1:0] w; wire \\w[00] ; INV u (.A(a), .Y(w[0])); INV v (.A(\\w[00] ), .Y(y));", // another name
        "wire w; wire \\w[0] ; INV u (.A(a), .Y(w)); INV v (.A(\\w[0] ), .Y(y));",
        "wire [1:0] w; wire \\w[0] ; assign w[0] = \\w[0] ; INV u (.A(a), .Y(w[0])); INV v (.A(\\w[0] ), .Y(y));", // one signal
    };
    for (const char *body : fine)
    {
        const SourceRead read(bus_source(body));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
    }
}

TEST(SVReaderParameters, AnInstanceKeepsTheValuesItIsGiven)
{
    const auto parameters = [](const SourceRead &read)
    {
        const InstanceData *instance = read.root.get_instance(read.root.get_instance_by_name(read.schematic("top"), "u"));
        std::string text;
        for (const std::string &parameter : instance->parameters)
            text += (text.empty() ? "" : " ") + parameter;
        return text;
    };
    // Of a cell with no module: all, numbers as written and the rest worked out.
    const std::string wide(64, 'a');
    const std::pair<std::string, std::string> undefined[] = {
        {"CELL u (.A(a));", ""},
        {"CELL #(.W(8), .INIT(8 'h 3f)) u (.A(a));", "W=8 INIT=8'h3f"},
        {"CELL #(.MODE(\"FAST = 1\"), .T(1.50)) u (.A(a));", "MODE=\"FAST = 1\" T=1.50"},
        {"CELL #(3, 4'b1x0z) u (.A(a));", "$param0=3 $param1=4'b1x0z"},
        {"CELL #(.W()) u (.A(a));", ""},
        {"parameter P = 8'd12; CELL #(.W(P), .X(P + 8'd1), .N(-5)) u (.A(a));", "W=8'd12 X=8'd13 N=-5"},
        {"parameter R = 2.0; parameter S = {\"a\", \"b\"}; CELL #(.R(R)) u (.A(a));", "R=2.0"},
        {"CELL #(.INIT(256'h" + wide + ")) u (.A(a));", "INIT=256'h" + wide},
        {"parameter [255:0] I = 256'h" + wide + "; CELL #(.INIT(I)) u (.A(a));", "INIT=256'h" + wide},
    };
    for (const auto &[body, expected] : undefined)
    {
        const SourceRead read(bus_source(body, false));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(parameters(read), expected) << body;
    }
    const SourceRead signal(bus_source("CELL #(.W(a)) u (.A(a));", false));
    EXPECT_NE(signal.result, 0);
    EXPECT_NE(signal.messages().find("instance u: the value of parameter W is not a constant"), std::string::npos) << signal.messages();

    // Of a module: those that aren't its defaults.
    const std::pair<const char *, const char *> defined[] = {
        {"CELL u (.A(a));", ""},
        {"CELL #(.W(1), .D(3)) u (.A(a));", "D=3"},
        {"CELL #(2) u (.A(a));", "W=2"},
        {"CELL u (.A(a)); defparam u.W = 6;", "W=6"},
        {"CELL #(.M(\"on\")) u (.A(a));", "M=\"on\""},
    };
    for (const auto &[body, expected] : defined)
    {
        const SourceRead read("module CELL (input A); parameter W = 1, D = 2; parameter string M = \"off\"; endmodule\n" + bus_source(body, false));
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(parameters(read), expected) << body;
    }
}

// An empty position counts: the last connection is to the third port.
TEST(SVReaderParameters, AnEmptyPositionIsCounted)
{
    EXPECT_EQ(SourceRead(bus_source("CELL u (a, , y);", false)).pins("u"), "$pos0=a $pos2=y");
    EXPECT_EQ(SourceRead("module CELL (input A, B, C); endmodule\n" + bus_source("CELL u (a, , y);", false), false).pins("u"), "A=a C=y");
}

TEST(SVReaderBuses, TwoInstancesOfOneNameAreAnError)
{
    for (const char *body : {"INV u [1:0] (.A(a), .Y()); INV \\u[1] (.A(a), .Y(y));", "INV u (.A(a), .Y(y)); INV u (.A(y), .Y());",
                             "if (1) begin : b INV u (.A(a), .Y()); end INV \\b.u (.A(a), .Y(y));"})
    {
        const SourceRead read(bus_source(body));
        EXPECT_NE(read.result, 0) << body;
        EXPECT_NE(read.messages().find("has the name of another instance of its module"), std::string::npos) << body << "\n" << read.messages();
    }
    const SourceRead undefined(bus_source("NONE u (.A(a)); if (1) begin : b NONE u (.A(a)); end NONE \\b.u (.A(a));", false));
    EXPECT_NE(undefined.result, 0);
}

// A name declared in a generate block is that block's own, whether or not
// the cells in it are defined.
TEST(SVReaderGenerate, NetsAndInstancesAreNamedWithTheirBlock)
{
    const std::pair<const char *, const char *> cases[] = {
        {"for (i = 0; i < 2; i = i + 1) begin : g wire w; INV p (.A(a[i]), .Y(w)); INV q (.A(w), .Y(y[i])); end",
         "g[0].p(A=a[0] Y=g[0].w) g[0].q(A=g[0].w Y=y[0]) g[1].p(A=a[1] Y=g[1].w) g[1].q(A=g[1].w Y=y[1])"},
        // Apart from a wire of the same name outside, which is used too.
        {"wire w; INV p (.A(a[0]), .Y(w)); for (i = 0; i < 1; i = i + 1) begin : g wire w; INV p (.A(a[1]), .Y(w)); INV q (.A(top.w), .Y()); end",
         "g[0].p(A=a[1] Y=g[0].w) g[0].q(A=w Y=-) p(A=a[0] Y=w)"},
        {"wire w; if (1) begin : b wire w; INV p (.A(a[0]), .Y(w)); end else begin : c INV p (.A(a[1]), .Y(w)); end INV p (.A(w), .Y(y[0]));",
         "b.p(A=a[0] Y=b.w) p(A=w Y=y[0])"},
        // Unnamed blocks.
        {"for (i = 1; i < 2; i = i + 1) begin wire [1:0] w; INV p (.A(a[i]), .Y(w[1])); end if (1) begin wire w; INV p (.A(a[0]), .Y(w)); end",
         "genblk1[1].p(A=a[1] Y=genblk1[1].w[1]) genblk2.p(A=a[0] Y=genblk2.w)"},
        {"for (i = 0; i < 2; i = i + 1) begin : g for (j = 0; j < 1; j = j + 1) begin : h wire w; INV p (.A(a[i]), .Y(w)); end end",
         "g[0].h[0].p(A=a[0] Y=g[0].h[0].w) g[1].h[0].p(A=a[1] Y=g[1].h[0].w)"},
        {"for (i = 0; i < 2; i = i + 1) begin : g wire w; if (i == 0) begin : b INV p (.A(a[0]), .Y(w)); end else begin : c INV p (.A(g[i - 1].w), .Y(w)); end end",
         "g[0].b.p(A=a[0] Y=g[0].w) g[1].c.p(A=g[0].w Y=g[1].w)"},
        {"for (i = 0; i < 0; i = i + 1) begin : g INV p (.A(a[0]), .Y(y[0])); end", ""},
        // A wire no one declares is the block's too.
        {"for (i = 0; i < 2; i = i + 1) begin : g INV p (.A(a[i]), .Y(w)); INV q (.A(w), .Y(y[i])); end",
         "g[0].p(A=a[0] Y=g[0].w) g[0].q(A=g[0].w Y=y[0]) g[1].p(A=a[1] Y=g[1].w) g[1].q(A=g[1].w Y=y[1])"},
        // An else-if is one construct, so its blocks share a number.
        {"if (0) begin INV p (.A(a[0]), .Y()); end else if (1) begin wire w; INV q (.A(a[0]), .Y(w)); end if (1) INV r (.A(a[1]), .Y(y[1]));",
         "genblk1.q(A=a[0] Y=genblk1.w) genblk2.r(A=a[1] Y=y[1])"},
        {"case (2) 1: begin : one INV p (.A(a[0]), .Y()); end default: begin : other wire w; INV p (.A(a[1]), .Y(w)); end endcase",
         "other.p(A=a[1] Y=other.w)"},
    };
    for (const auto &[body, expected] : cases)
        for (const bool defined : {true, false})
        {
            const SourceRead read(generate_source(body, defined));
            EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
            EXPECT_EQ(instances(read), expected) << (defined ? "" : "INV undefined: ") << body;
        }
}

TEST(SVReaderGenerate, AssignsAndSuppliesInABlockAreItsOwn)
{
    const SourceRead read(generate_source("INV u (.A(a[0]), .Y()); for (i = 0; i < 2; i = i + 1) begin : g wire w = a[i]; supply0 vss; assign y[i] = w; end", true));
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(joins(read), "g[0].w=a[0] g[1].w=a[1] y[0]=g[0].w y[1]=g[1].w");
    const auto use = [&](const char *name) { return read.root.get_net(read.root.get_net_by_name(read.schematic("top"), name))->use; };
    EXPECT_EQ(use("g[0].vss"), SignalUse::GROUND);
    EXPECT_EQ(use("g[1].vss"), SignalUse::GROUND);
    EXPECT_FALSE(use("g[0].w"));
}

// A net of another module isn't one of this one's.
TEST(SVReaderGenerate, ANetInAnotherModuleCantBeConnected)
{
    const SourceRead read("module INV (input A, output Y); endmodule\nmodule sub (input A); wire w; INV u (.A(A), .Y(w)); endmodule\n"
                          "module top (input a, output y); sub s (.A(a)); INV v (.A(s.w), .Y(y)); endmodule\n");
    EXPECT_NE(read.result, 0);
    EXPECT_NE(read.messages().find("instance v: port A can't be connected: 's.w'"), std::string::npos) << read.messages();
}

TEST(SVReaderArrays, EachInstanceOfAnArrayGetsItsBits)
{
    const std::string modules = "module INV (input A, output Y); endmodule\nmodule PAIR (input [1:0] A, input E); endmodule\n";
    const std::pair<const char *, const char *> cases[] = {
        {"INV u [1:0] (.A(a[1:0]), .Y(y));", "u[0](A=a[0] Y=y[0]) u[1](A=a[1] Y=y[1])"},
        // The rightmost instance takes the rightmost bits.
        {"INV u [0:1] (.A(a[1:0]), .Y(y));", "u[0](A=a[1] Y=y[1]) u[1](A=a[0] Y=y[0])"},
        {"INV u [5:4] (a[1:0], {b, y[0]});", "u[4](A=a[0] Y=y[0]) u[5](A=a[1] Y=b)"},
        // A connection of the port's own width goes to every instance.
        {"PAIR u [1:0] (.A(a), .E(b));", "u[0](A[1]=a[1] A[0]=a[0] E=b) u[1](A[1]=a[3] A[0]=a[2] E=b)"},
        {"PAIR u [1:0] (.A(a[3:2]), .E({b, 1'b0}));", "u[0](A[1]=a[3] A[0]=a[2] E=1'b0) u[1](A[1]=a[3] A[0]=a[2] E=b)"},
        {"INV u [1:0] (.A(a[1:0]), .Y());", "u[0](A=a[0] Y=-) u[1](A=a[1] Y=-)"},
        {"INV u [0:0] (.A(b), .Y(y[0]));", "u[0](A=b Y=y[0])"},
        {"if (1) begin : g INV u [1:0] (.A(a[1:0]), .Y(y)); end", "g.u[0](A=a[0] Y=y[0]) g.u[1](A=a[1] Y=y[1])"},
    };
    for (const auto &[body, expected] : cases)
    {
        const SourceRead read(modules + "module top (input [3:0] a, inout b, output [1:0] y);\n" + body + "\nendmodule\n");
        EXPECT_EQ(read.result, 0) << body << "\n" << read.messages();
        EXPECT_EQ(instances(read), expected) << body;
    }
}

TEST(SVReaderArrays, AnArrayThatCantBeSplitIsAnError)
{
    const std::pair<const char *, const char *> cases[] = {
        {"INV u [1:0] (.A(a[2:0]), .Y(y));", "port A can't be connected: it doesn't fit the instance array"},
        {"INV u [1:0][1:0] (.A(a), .Y());", "instance array u can't be read: it has more than one dimension"},
        {"INV u [b:0] (.A(a[0]), .Y());", "instance array u can't be read: its range has the error reported above"},
        {"CELL u [1:0] (.A(a[1:0]));", "instance array u can't be read: its cell has no module or LEF cell"},
    };
    for (const auto &[body, expected] : cases)
    {
        const SourceRead read(std::string("module INV (input A, output Y); endmodule\nmodule top (input [3:0] a, input b, output [1:0] y);\n") + body + "\nendmodule\n");
        EXPECT_NE(read.result, 0) << body;
        EXPECT_NE(read.messages().find(expected), std::string::npos) << body << "\n" << read.messages();
    }
}

TEST(SVReaderArrays, RtlKeepsAnArrayAsText)
{
    const SourceRead read("module INV (input A, output Y); endmodule\nmodule top (input [1:0] a, output [1:0] y); INV u [1:0] (.A(a), .Y(y)); endmodule\n", false);
    ASSERT_EQ(read.result, 0) << read.messages();
    const std::vector<InstanceId> all = read.root.get_schematic_instances(read.schematic("top"));
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(read.root.get_instance(all.front())->rtl_text, "INV u [1:0] (.A(a), .Y(y));");
}

TEST(SVReaderGates, GatesAreLeftOutWithAWarning)
{
    const std::string cell = "primitive mux (o, s, a, b); output o; input s, a, b; table 0 1 ? : 1; 0 0 ? : 0; 1 ? 1 : 1; 1 ? 0 : 0; endtable endprimitive\n"
                             "module INV (input A, output Y); not (Y, A); endmodule\n";
    const SourceRead read(cell + "module top (input [1:0] a, output [1:0] y, output z, w);\n  INV u (.A(a[0]), .Y(y[0]));\n"
                                 "  buf g (z, a[0]); and (y[1], a[0], a[1]); mux m (w, a[0], a[1], a[0]); not n [1:0][1:0] (, a[0]);\nendmodule\n");
    ASSERT_EQ(read.result, 0) << read.messages();
    EXPECT_EQ(instances(read), "u(A=a[0] Y=y[0])");
    EXPECT_NE(read.messages().find("built-in gate(s) or UDP(s) left out, as they are instances of no cell: top: buf g, top: and, top: mux m"), std::string::npos)
        << read.messages();
    EXPECT_EQ(read.messages().find("INV: not"), std::string::npos) << read.messages(); // the cell's model

    // A design of gates only would otherwise read as an empty one.
    const SourceRead gates("module top (input a, b, output y); nand n (y, a, b); endmodule\n");
    ASSERT_EQ(gates.result, 0) << gates.messages();
    EXPECT_NE(gates.messages().find("1 module(s) with only logic or built-in gates, which aren't read, and no instances were read: top"), std::string::npos)
        << gates.messages();
}

namespace
{
    // One read of `path` into a Root of its own: the Designs that have a
    // Schematic, each with its Instances, "top(u1 u2) sub()"; the error
    // code if the read failed.
    std::string read_modules(const std::string &path, bool netlist)
    {
        Root root;
        SVReader reader;
        const int result = netlist ? reader.read_netlist({path}, root, "test_lib") : reader.read_rtl({path}, root, "test_lib");
        if (result != 0)
            return "failed " + std::to_string(result);
        std::string text;
        root.for_each_schematic_id([&](SchematicId id)
        {
            text += (text.empty() ? "" : " ") + root.get_design(root.get_schematic(id)->design)->name + "(";
            const std::vector<InstanceId> instances = root.get_schematic_instances(id);
            for (size_t i = 0; i < instances.size(); ++i)
                text += (i ? " " : "") + root.get_instance(instances[i])->name;
            text += ")";
        });
        return text;
    }

    // SVReader's two readers: true is read_netlist, false read_rtl.
    class SVReaderReread : public testing::TestWithParam<bool>
    {
    protected:
        static void write(const std::string &path, const std::string &text) { std::ofstream(path) << text; }
    };
}

TEST_P(SVReaderReread, AnEditedFileGivesItsNewContents)
{
    const std::string path = le::test::scratch_path("edited.v");
    write(path, "module top (input a); CELL u1 (.A(a)); endmodule\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u1)");
    write(path, "module top (input a); CELL u1 (.A(a)); CELL u2 (.A(a)); endmodule\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u1 u2)");
}

TEST_P(SVReaderReread, AnEditedIncludeGivesItsNewContents)
{
    const std::string path = le::test::scratch_path("includes.v");
    const std::string included = le::test::scratch_path("included.vh");
    write(path, "module top (input a);\n`include \"included.vh\"\nendmodule\n");
    write(included, "CELL u1 (.A(a));\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u1)");
    write(included, "CELL u2 (.A(a));\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u2)");
}

TEST_P(SVReaderReread, AFileCreatedAfterAFailedReadIsRead)
{
    const std::string path = le::test::scratch_path("created_later.v");
    std::filesystem::remove(path);
    EXPECT_EQ(read_modules(path, GetParam()), "failed 1");
    write(path, "module top (input a); CELL u1 (.A(a)); endmodule\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u1)");
}

TEST_P(SVReaderReread, ADeletedFileFailsToRead)
{
    const std::string path = le::test::scratch_path("deleted.v");
    write(path, "module top (input a); CELL u1 (.A(a)); endmodule\n");
    EXPECT_EQ(read_modules(path, GetParam()), "top(u1)");
    std::filesystem::remove(path);
    EXPECT_EQ(read_modules(path, GetParam()), "failed 1");
}

INSTANTIATE_TEST_SUITE_P(Readers, SVReaderReread, testing::Bool(),
                         [](const testing::TestParamInfo<bool> &info) { return info.param ? "Netlist" : "Rtl"; });
