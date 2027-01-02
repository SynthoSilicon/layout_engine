// The Liberty library model: the builder, the Liberty*
// objects it creates, and the session's compiled libraries.

#include "../../core/saved_value_check.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <le/liberty.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <json.hpp> // nlohmann::json, from the SDK
#include <string>

namespace
{
    using le::liberty::build_text;
    using le::liberty::BuildResult;
    using le::liberty::CompiledLibraries;
    using le::liberty::TableArgs;

    const std::filesystem::path liberty_dir = std::filesystem::path(LIBERTY_TEST_DATA_DIR);

    // A library around `body`, in ns and pF, with a 2x2 delay template.
    std::string library(std::string_view body, std::string_view head = "")
    {
        return std::format(R"(library (t) {{
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  {}
  lu_table_template (d2) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    index_1 ("0.1, 0.2");
    index_2 ("0.01, 0.02");
  }}
  lu_table_template (d2_swapped) {{
    variable_1 : total_output_net_capacitance;
    variable_2 : input_net_transition;
    index_1 ("0.01, 0.02");
    index_2 ("0.1, 0.2");
  }}
  {}
}}
)",
                           head, body);
    }

    BuildResult build(std::string_view text)
    {
        BuildResult result = build_text(text, "t.lib");
        for (const le::liberty::Error &error : result.errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return result;
    }

    std::vector<std::string> error_ids(const BuildResult &result)
    {
        std::vector<std::string> ids;
        for (const le::liberty::Error &error : result.errors)
            ids.push_back(error.id);
        return ids;
    }

    le::LibertyLibraryId create(le::Session &session, BuildResult result)
    {
        EXPECT_EQ(result.libraries.size(), 1u);
        le::WriteView view = session.write("read library");
        auto id = le::liberty::create_library(view, std::move(result.libraries.at(0)));
        EXPECT_TRUE(id) << (id ? "" : id.error().text);
        return id ? *id : le::LibertyLibraryId{};
    }

    le::LibertyCellId cell_id(const le::Root &root, le::LibertyLibraryId lib, std::string_view name)
    {
        for (le::LibertyCellId id : root.get_liberty_library_cells(lib))
            if (root.get_liberty_cell(id)->name == name)
                return id;
        return {};
    }

    const le::LibertyPinData *pin(const le::Root &root, le::LibertyCellId cell, std::string_view name)
    {
        for (le::LibertyPinId id : root.get_liberty_cell_pins(cell))
            if (root.get_liberty_pin(id)->name == name)
                return root.get_liberty_pin(id);
        return nullptr;
    }

    std::string lower(std::string text)
    {
        for (char &c : text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    }
}

// Every pin capacitance and every delay and transition table of the
// synthetic library reads back in SI: the values as written times the
// library's units, exactly, and the closed forms of the .json within 1e-9.
TEST(LibertyBuilder, SyntheticLibraryRoundTripsIntoSi)
{
    auto built = le::liberty::build_file((liberty_dir / "sta_tt_0p9v_nldm.lib").string());
    ASSERT_TRUE(built);
    ASSERT_TRUE(built->ok()) << built->errors.front().text;
    le::Session session;
    const le::LibertyLibraryId lib = create(session, std::move(*built));
    std::ifstream file(liberty_dir / "sta_tt_0p9v_nldm.json");
    const nlohmann::json json = nlohmann::json::parse(file);

    le::ReadView view = session.read();
    const le::Root &root = view.root();
    const le::LibertyLibraryData *library = root.get_liberty_library(lib);
    ASSERT_TRUE(library);
    EXPECT_EQ(library->name, "sta_tt_0p9v");
    EXPECT_EQ(library->time_unit, 1e-9);
    EXPECT_EQ(library->capacitance_unit, 1e-12);
    EXPECT_EQ(library->nom_voltage, 0.9);
    EXPECT_EQ(library->default_max_transition, 0.5 * 1e-9);
    EXPECT_EQ(root.get_liberty_library_cells(lib).size(), json["cells"].size());

    // Exactly: INV_X1 Z's cell_rise starts with 0.0272 (ns).
    const le::LibertyCellId inv = cell_id(root, lib, "INV_X1");
    const le::LibertyArcId inv_arc = root.get_liberty_cell_arcs(inv).at(0);
    const le::LibertyTableData *first = root.get_liberty_table(root.get_liberty_arc_tables(inv_arc).at(0));
    EXPECT_EQ(first->kind, le::LibertyTableKind::CELL_RISE);
    EXPECT_EQ(first->values[0], 0.0272 * 1e-9);
    EXPECT_EQ(first->index_1[0], 0.01 * 1e-9);
    EXPECT_EQ(first->index_2[0], 0.001 * 1e-12);

    const auto kinds = std::map<std::string, le::LibertyTableKind>{{"cell_rise", le::LibertyTableKind::CELL_RISE},
                                                               {"cell_fall", le::LibertyTableKind::CELL_FALL},
                                                               {"rise_transition", le::LibertyTableKind::RISE_TRANSITION},
                                                               {"fall_transition", le::LibertyTableKind::FALL_TRANSITION},
                                                               {"rise_constraint", le::LibertyTableKind::RISE_CONSTRAINT},
                                                               {"fall_constraint", le::LibertyTableKind::FALL_CONSTRAINT}};
    int checked = 0;
    for (const auto &[cell_name, cell_json] : json["cells"].items())
    {
        const le::LibertyCellId c = cell_id(root, lib, cell_name);
        ASSERT_NE(root.get_liberty_cell(c), nullptr) << cell_name;
        for (const auto &[pin_name, pin_json] : cell_json["pins"].items())
        {
            const le::LibertyPinData *p = pin(root, c, pin_name);
            ASSERT_TRUE(p) << cell_name << "/" << pin_name;
            EXPECT_EQ(p->capacitance, pin_json["capacitance"].get<double>() * 1e-12) << cell_name << "/" << pin_name;
            EXPECT_EQ(lower(le::to_string(p->direction)), pin_json["direction"].get<std::string>());
        }
        for (const auto &arc_json : cell_json["arcs"])
        {
            const le::LibertyArcData *arc = nullptr;
            le::LibertyArcId arc_id;
            for (le::LibertyArcId id : root.get_liberty_cell_arcs(c))
            {
                const le::LibertyArcData *a = root.get_liberty_arc(id);
                const le::LibertyPinData *from = root.get_liberty_pin(a->from_pin);
                if (from && from->name == arc_json["from"].get<std::string>() &&
                    root.get_liberty_pin(a->to_pin)->name == arc_json["to"].get<std::string>() &&
                    lower(le::to_string(a->timing_type)) == arc_json["timing_type"].get<std::string>())
                    arc = a, arc_id = id;
            }
            ASSERT_TRUE(arc) << cell_name << " " << arc_json.dump();
            for (const auto &[kind_name, kind] : kinds)
            {
                if (!arc_json.contains(kind_name))
                    continue;
                const std::vector<double> k = arc_json[kind_name].get<std::vector<double>>();
                const le::LibertyTableData *table = nullptr;
                for (le::LibertyTableId id : root.get_liberty_arc_tables(arc_id))
                    if (root.get_liberty_table(id)->kind == kind)
                        table = root.get_liberty_table(id);
                ASSERT_TRUE(table) << cell_name << " " << kind_name;
                // value = a + b * index_1 + c * index_2, in ns and pF.
                const std::size_t n2 = table->index_2.size();
                for (std::size_t i = 0; i < table->index_1.size(); ++i)
                    for (std::size_t j = 0; j < n2; ++j)
                    {
                        const double x1 = table->index_1[i] / (table->variable_1 == le::LibertyTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE ? 1e-12 : 1e-9);
                        const double x2 = table->index_2[j] / (table->variable_2 == le::LibertyTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE ? 1e-12 : 1e-9);
                        const double expected = (k[0] + k[1] * x1 + k[2] * x2) * 1e-9;
                        EXPECT_NEAR(table->values[i * n2 + j], expected, 1e-9 * 1e-9) << cell_name << " " << kind_name;
                        ++checked;
                    }
            }
        }
    }
    EXPECT_GT(checked, 1000);
}

// Equal arrays are shared: every table of one template shares its indexes.
TEST(LibertyBuilder, EqualArraysAreShared)
{
    BuildResult result = build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A";
      timing () { related_pin : "A";
        cell_rise (d2) { values ("1, 2", "3, 4"); }
        cell_fall (d2) { values ("1, 2", "3, 4"); }
      }
    }
  })"));
    const auto &tables = result.libraries.at(0).cells.at(0).arcs.at(0).tables;
    ASSERT_EQ(tables.size(), 2u);
    EXPECT_EQ(&tables[0].values[0], &tables[1].values[0]);
    EXPECT_EQ(&tables[0].index_1[0], &tables[1].index_1[0]);
}

// A template may put the load first: the compiled table looks it up by
// variable, so both orders give the same delay.
TEST(LibertyBuilder, TemplatesWithEitherIndexOrder)
{
    // value = slew + 10 * load (ns, pF), written in both orders.
    BuildResult result = build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A";
      timing () { related_pin : "A";
        cell_rise (d2) { values ("0.2, 0.3", "0.3, 0.4"); }
        cell_fall (d2_swapped) { values ("0.2, 0.3", "0.3, 0.4"); }
      }
    }
  })"));
    le::Session session;
    create(session, std::move(result));
    le::ReadView view = session.read();
    auto compiled = CompiledLibraries::compile(view.root(), nullptr, false);
    const auto *b = compiled->library("t")->cell("B");
    ASSERT_TRUE(b);
    const auto &arc = b->arcs.at(0);
    const TableArgs args{.input_transition = 0.15e-9, .output_load = 0.012e-12};
    const double expected = 0.15e-9 + 10 * 0.012e-9;
    EXPECT_NEAR(arc.table(le::LibertyTableKind::CELL_RISE)->lookup(args), expected, 1e-21);
    // Swapped: rows are loads, columns slews: (0.01, 0.1) = 0.2, (0.01, 0.2) = 0.3, ...
    EXPECT_NEAR(arc.table(le::LibertyTableKind::CELL_FALL)->lookup(args), expected, 1e-21);
    // Extrapolation past the ends is linear.
    const TableArgs far{.input_transition = 0.4e-9, .output_load = 0.03e-12};
    EXPECT_NEAR(arc.table(le::LibertyTableKind::CELL_RISE)->lookup(far), 0.4e-9 + 0.3e-9, 1e-21);
}

// A bus becomes one pin per bit plus a LibertyPinGroup; a pin group inside it
// overrides its bits; timing on the bus applies to every bit, related to
// every bit of a related bus. A bundle's members are pins of their own names.
TEST(LibertyBuilder, BusesAndBundlesExpandToPins)
{
    BuildResult result = build(library(R"(
  cell (REG4) {
    pin (CK) { direction : input; clock : true; capacitance : 0.003; }
    bus (D) { bus_type : bus4; direction : input; capacitance : 0.001;
      pin (D[0]) { capacitance : 0.002; }
      timing () { related_pin : "CK"; timing_type : setup_rising;
        rise_constraint (scalar) { values ("0.05"); }
      }
    }
    bus (Q) { bus_type : bus4; direction : output;
      timing () { related_pin : "CK"; timing_type : rising_edge;
        cell_rise (d2) { values ("1, 2", "3, 4"); }
      }
    }
    bundle (S) { members (S1, S2); direction : input; capacitance : 0.004; }
  })",
                                       R"(type (bus4) { base_type : array; data_type : bit; bit_width : 4; bit_from : 3; bit_to : 0; downto : true; })"));
    const auto &cell = result.libraries.at(0).cells.at(0);
    std::map<std::string, const le::LibertyPinData *> pins;
    for (const auto &p : cell.pins)
        pins[p.name] = &p;
    ASSERT_EQ(pins.size(), 1u + 4 + 4 + 2);
    for (int bit = 0; bit < 4; ++bit)
    {
        const auto *d = pins.at(std::format("D[{}]", bit));
        EXPECT_EQ(d->bus, "D");
        EXPECT_EQ(d->bit, bit);
        EXPECT_EQ(d->direction, le::LibertyPinDirection::INPUT);
        EXPECT_EQ(d->capacitance, (bit == 0 ? 0.002 : 0.001) * 1e-12);
        EXPECT_EQ(pins.at(std::format("Q[{}]", bit))->direction, le::LibertyPinDirection::OUTPUT);
    }
    EXPECT_EQ(pins.at("S1")->capacitance, 0.004 * 1e-12);
    EXPECT_EQ(pins.at("S2")->bus, "S");
    EXPECT_EQ(pins.at("CK")->bit, -1);
    EXPECT_TRUE(pins.at("CK")->is_clock);
    ASSERT_EQ(cell.pin_groups.size(), 3u);
    EXPECT_EQ(cell.pin_groups[0].name, "D");
    EXPECT_EQ(cell.pin_groups[0].bit_from, 3);
    EXPECT_EQ(cell.pin_groups[0].bit_to, 0);
    EXPECT_EQ(cell.pin_groups[0].members, (std::vector<std::string>{"D[3]", "D[2]", "D[1]", "D[0]"}));
    EXPECT_EQ(cell.pin_groups[2].kind, le::LibertyPinGroupKind::BUNDLE);
    EXPECT_EQ(cell.pin_groups[2].members, (std::vector<std::string>{"S1", "S2"}));
    // 4 setup arcs (CK -> each D bit) and 4 clock-to-Q arcs.
    ASSERT_EQ(cell.arcs.size(), 8u);
    EXPECT_EQ(cell.arcs[0].data.timing_type, le::LibertyTimingType::SETUP_RISING);
    EXPECT_EQ(cell.arcs[0].tables.at(0).values[0], 0.05 * 1e-9);
    EXPECT_EQ(cell.arcs[0].tables.at(0).variable_1, le::LibertyTableVariable::NONE);

    le::Session session;
    const le::LibertyLibraryId lib = create(session, std::move(result));
    le::ReadView view = session.read();
    EXPECT_EQ(view.root().get_liberty_cell_pin_groups(cell_id(view.root(), lib, "REG4")).size(), 3u);
}

// Every timing_type of Liberty is read; one timing group with two related
// pins makes two arcs; min_pulse_width has none.
TEST(LibertyBuilder, EveryTimingType)
{
    std::string timings;
    for (le::LibertyTimingType type : le::all_liberty_timing_type_values)
        timings += std::format(R"(timing () {{ related_pin : "A B"; timing_type : {}; }}
)",
                               lower(le::to_string(type)));
    timings += R"(timing () { timing_type : min_pulse_width; })";
    BuildResult result = build(library(std::format(R"(
  cell (C) {{
    pin (A) {{ direction : input; }}
    pin (B) {{ direction : input; }}
    pin (Z) {{ direction : output; {} }}
  }})",
                                                   timings)));
    const auto &arcs = result.libraries.at(0).cells.at(0).arcs;
    ASSERT_EQ(arcs.size(), 2 * le::all_liberty_timing_type_values.size() + 1);
    for (std::size_t i = 0; i < le::all_liberty_timing_type_values.size(); ++i)
    {
        EXPECT_EQ(arcs[2 * i].data.timing_type, le::all_liberty_timing_type_values[i]);
        EXPECT_EQ(arcs[2 * i].from_pin, 0);
        EXPECT_EQ(arcs[2 * i + 1].from_pin, 1);
        EXPECT_EQ(arcs[2 * i].to_pin, 2);
    }
    EXPECT_EQ(arcs.back().from_pin, -1);
}

// Units other than ns and pF: values are scaled into SI as read.
TEST(LibertyBuilder, UnitsScaleIntoSi)
{
    BuildResult result = build(R"(library (u) {
  time_unit : "1ps";
  capacitive_load_unit (1, ff);
  voltage_unit : "1mV";
  pulling_resistance_unit : "1ohm";
  distance_unit : "1mm";
  nom_voltage : 900;
  default_max_transition : 500;
  default_input_pin_cap : 2;
  lu_table_template (t) { variable_1 : input_net_transition; index_1 ("10, 20"); }
  operating_conditions (oc) { voltage : 810; process : 1; temperature : -40; }
  cell (X) {
    pin (A) { direction : input; }
    pin (Z) { direction : output; max_capacitance : 50; max_transition : 300;
      timing () { related_pin : "A"; cell_rise (t) { values ("30, 40"); } }
    }
  }
})");
    const auto &lib = result.libraries.at(0);
    EXPECT_EQ(lib.data.time_unit, 1e-12);
    EXPECT_EQ(lib.data.capacitance_unit, 1e-15);
    EXPECT_EQ(lib.data.voltage_unit, 1e-3);
    EXPECT_EQ(lib.data.resistance_unit, 1.0);
    EXPECT_EQ(lib.data.distance_unit, 1e-3);
    EXPECT_EQ(lib.data.nom_voltage, 900 * 1e-3);
    EXPECT_EQ(lib.data.default_max_transition, 500 * 1e-12);
    EXPECT_EQ(lib.data.default_input_pin_cap, 2 * 1e-15);
    EXPECT_EQ(lib.operating_conditions.at(0).voltage, 810 * 1e-3);
    EXPECT_EQ(lib.operating_conditions.at(0).temperature, -40);
    const auto &cell = lib.cells.at(0);
    EXPECT_EQ(cell.pins[0].capacitance, 2 * 1e-15) << "the library's default input capacitance";
    EXPECT_EQ(cell.pins[0].rise_capacitance, 2 * 1e-15);
    EXPECT_EQ(cell.pins[1].max_capacitance, 50 * 1e-15);
    EXPECT_EQ(cell.pins[1].max_transition, 300 * 1e-12);
    const auto &table = cell.arcs.at(0).tables.at(0);
    EXPECT_EQ(table.index_1[1], 20 * 1e-12);
    EXPECT_EQ(table.values[1], 40 * 1e-12);
}

// Wire loads, selections and k-factors are stored as read.
TEST(LibertyBuilder, WireLoadsAndKFactors)
{
    BuildResult result = build(library("", R"(
  k_volt_cell_rise : 0.5;
  k_temp_cell_fall : 0.002;
  default_wire_load : small;
  wire_load (small) { resistance : 2; capacitance : 0.1; area : 0.5; slope : 3; fanout_length (1, 1.5); fanout_length (2, 2.5); }
  wire_load_selection (sel) { wire_load_from_area (0, 100, small); wire_load_from_area (100, 1000, small); })"));
    const auto &lib = result.libraries.at(0);
    EXPECT_EQ(lib.data.k_factor_names, (std::vector<std::string>{"k_volt_cell_rise", "k_temp_cell_fall"}));
    EXPECT_EQ(lib.data.k_factor_values, (std::vector<double>{0.5, 0.002}));
    EXPECT_EQ(lib.data.default_wire_load, "small");
    ASSERT_EQ(lib.wire_loads.size(), 1u);
    EXPECT_EQ(lib.wire_loads[0].fanouts, (std::vector<int>{1, 2}));
    EXPECT_EQ(lib.wire_loads[0].lengths, (std::vector<double>{1.5, 2.5}));
    EXPECT_EQ(lib.wire_loads[0].slope, 3);
    ASSERT_EQ(lib.wire_load_selections.size(), 1u);
    EXPECT_EQ(lib.wire_load_selections[0].max_areas, (std::vector<double>{100, 1000}));
}

// What isn't read is counted per parent/name; power groups are dropped.
TEST(LibertyBuilder, UnsupportedAttributesAreCounted)
{
    BuildResult result = build(library(R"(
  cell (X) {
    cell_leakage_power : 1.5;
    leakage_power () { value : 1; }
    test_cell () { pin (A) { direction : input; } }
    pin (A) { direction : input; driver_type : pull_up; internal_power () { rise_power (scalar) { values ("1"); } } }
  }
  cell (Y) { cell_leakage_power : 2; })",
                                       R"(revision : 1.0; power_lut_template (p) { variable_1 : input_transition_time; }
  lu_table_template (routing) { variable_1 : routing_width; index_1 ("1, 2"); })"));
    const auto &lib = result.libraries.at(0).data;
    std::map<std::string, int> counts;
    for (std::size_t i = 0; i < lib.unsupported_attributes.size(); ++i)
        counts[lib.unsupported_attributes[i]] = lib.unsupported_counts[i];
    EXPECT_EQ(counts, (std::map<std::string, int>{{"cell/cell_leakage_power", 2},
                                                  {"cell/test_cell", 1},
                                                  {"library/power_lut_template", 1},
                                                  {"library/revision", 1},
                                                  {"lu_table_template/routing_width", 1},
                                                  {"pin/driver_type", 1}}));
}

TEST(LibertyBuilder, ErrorsNameTheirLine)
{
    auto errors = [](std::string_view body, std::string_view head = "")
    { return error_ids(build_text(library(body, head), "t.lib")); };
    using V = std::vector<std::string>;
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (nope) { values ("1"); } } } })"),
              V{"LIB-007"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { values ("1, 2"); } } } })"),
              V{"LIB-008"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { index_1 ("0.2, 0.1"); values ("1, 2", "3, 4"); } } } })"),
              V{"LIB-008"});
    EXPECT_EQ(errors("", R"(voltage_unit : "1parsec";)"), V{"LIB-009"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { related_pin : "Q"; } } })"), V{"LIB-010"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : sideways; } })"), V{"LIB-012"});
    EXPECT_EQ(errors(R"(cell (X) { area : big; })"), V{"LIB-012"});
    EXPECT_EQ(errors(R"(cell (X) { area : nan; })"), V{"LIB-012"});
    EXPECT_EQ(errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { values ("1, nan", "3, 4"); } } } })"),
              errors(R"(cell (X) { pin (Z) { direction : output; timing () { cell_rise (d2) { values ("1, x", "3, 4"); } } } })"));
    const BuildResult bad = build_text(library(R"(cell (X) { area : big; })"), "t.lib");
    EXPECT_TRUE(bad.errors.at(0).text.starts_with("t.lib:")) << bad.errors.at(0).text;
}

TEST(LibertyBuilder, ALibraryLoadsOnce)
{
    le::Session session;
    create(session, build(library("")));
    le::WriteView view = session.write("again");
    auto again = le::liberty::create_library(view, build(library("")).libraries.at(0));
    ASSERT_FALSE(again);
    EXPECT_EQ(again.error().id, "LIB-011");
}

// Deleting a library deletes everything in it, and the session's compiled
// libraries no longer have it; an unchanged library's compiled form is reused.
TEST(LibertyBuilder, DeletingALibraryDeletesItsChildrenAndRecompiles)
{
    le::Session session;
    const le::LibertyLibraryId lib = create(session, build(library(R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; timing () { related_pin : "A"; cell_rise (d2) { values ("1, 2", "3, 4"); } } }
  })")));
    std::shared_ptr<const CompiledLibraries> before;
    {
        le::ReadView view = session.read();
        before = view.liberty_libraries();
        EXPECT_EQ(view.liberty_libraries(), before) << "nothing changed: the same compiled libraries";
        EXPECT_EQ(view.root().get_liberty_table_ids().size(), 1u);
    }
    ASSERT_EQ(before->libraries().size(), 1u);

    // Another library: the first one's compiled form is kept.
    BuildResult second = build(library(""));
    second.libraries[0].data.name = "t2";
    create(session, std::move(second));
    {
        le::ReadView view = session.read();
        auto after = view.liberty_libraries();
        ASSERT_EQ(after->libraries().size(), 2u);
        EXPECT_EQ(after->libraries()[0], before->libraries()[0]);
    }

    {
        le::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_liberty_library(lib));
    }
    le::ReadView view = session.read();
    const le::Root &root = view.root();
    EXPECT_TRUE(root.get_liberty_cell_ids().size() == 0 && root.get_liberty_pin_ids().empty() &&
                root.get_liberty_arc_ids().empty() && root.get_liberty_table_ids().empty());
    auto after = view.liberty_libraries();
    ASSERT_EQ(after->libraries().size(), 1u);
    EXPECT_EQ(after->libraries()[0]->name(), "t2");
    // The compiled library deleted from the database is still readable by
    // whoever holds it.
    EXPECT_EQ(before->libraries()[0]->cell("B")->arcs.size(), 1u);
}

// Libraries read and deleted earlier in a step that is still open, as in one
// typed line, are compiled again before the step ends.
TEST(LibertyBuilder, LibrariesFollowEditsInAnOpenStep)
{
    using V = std::vector<std::string>;
    le::Session session;
    const auto names = [&]
    {
        const le::ReadView view = session.read();
        V list;
        for (const auto &compiled : view.liberty_libraries()->libraries())
            list.emplace_back(compiled->name());
        return list;
    };
    BuildResult second = build(library(""));
    second.libraries[0].data.name = "t2";
    EXPECT_EQ(names(), V{});

    const le::Transaction step = session.transaction("line");
    const le::LibertyLibraryId lib = create(session, build(library("")));
    EXPECT_EQ(names(), V{"t"});
    create(session, std::move(second));
    EXPECT_EQ(names(), (V{"t", "t2"}));
    ASSERT_TRUE(session.write().delete_liberty_library(lib));
    EXPECT_EQ(names(), V{"t2"});
}

// Libraries are never saved: a design written with one loaded holds no Liberty object.
TEST(LibertyBuilder, LibrariesAreNotSaved)
{
    le::Session session;
    create(session, build(library("")));
    const std::filesystem::path path = le::test::scratch_path("liberty_not_saved.led");
    {
        le::WriteView view = session.write("save");
        ASSERT_TRUE(view.write_db(path.string()));
    }
    le::Session reopened;
    {
        le::WriteView view = reopened.write("open");
        ASSERT_TRUE(view.read_db(path.string()));
    }
    std::filesystem::remove(path);
    EXPECT_TRUE(reopened.read().root().get_liberty_library_ids().empty());
}

namespace
{
    constexpr std::string_view one_arc = R"(
  cell (B) {
    pin (A) { direction : input; capacitance : 0.001; }
    pin (Z) { direction : output; function : "A"; timing () { related_pin : "A"; cell_rise (d2) { values ("1, 2", "3, 4"); } } }
  })";

    // A library `t` with one cell, and one named `other`.
    struct TwoLibraries
    {
        le::Session session;
        le::LibertyLibraryId t, other;
        TwoLibraries()
        {
            t = create(session, build(library(one_arc)));
            BuildResult second = build(library(one_arc));
            second.libraries[0].data.name = "other";
            other = create(session, std::move(second));
        }
        std::shared_ptr<const CompiledLibraries> compiled() { return session.read().liberty_libraries(); }
        le::LibertyCellId cell() { return session.read().root().get_liberty_library_cells(t)[0]; }
        le::LibertyArcId arc()
        {
            const le::LibertyCellId b = cell(); // one view at a time
            return session.read().root().get_liberty_cell_arcs(b)[0];
        }
    };
}

// What the compiled libraries depend on, one thing changed at a time between
// two reads. Each read also compares them with the libraries compiled afresh.
TEST(LibertyCompiled, AnObjectEditedInPlaceIsSeen)
{
    TwoLibraries f;
    const auto before = f.compiled();
    const le::LibertyArcId arc = f.arc();
    const le::LibertyTableId table = f.session.read().root().get_liberty_arc_tables(arc)[0];
    ASSERT_TRUE(f.session.write().update_liberty_table(table, {.values = le::SharedArray<double>{1e-9, 1e-9, 1e-9, 1e-9}}));
    const auto after = f.compiled();
    EXPECT_NE(after, before);
    EXPECT_DOUBLE_EQ(after->library("t")->cell("B")->arcs[0].tables[0].lookup({}), 1e-9);
}

TEST(LibertyCompiled, ALibrarysOwnFieldEditedIsSeen)
{
    TwoLibraries f;
    (void)f.compiled();
    ASSERT_TRUE(f.session.write().update_liberty_library(f.t, {.nom_voltage = 0.65}));
    EXPECT_DOUBLE_EQ(f.compiled()->library("t")->data().nom_voltage, 0.65);
}

TEST(LibertyCompiled, AnObjectMadeOnItsOwnIsSeen)
{
    TwoLibraries f;
    (void)f.compiled();
    ASSERT_TRUE(f.session.write().create_liberty_cell({.library = f.t, .name = "NEW"}));
    EXPECT_TRUE(f.compiled()->library("t")->cell("NEW"));
}

TEST(LibertyCompiled, ObjectsMadeManyAtATimeAreSeenAndOnlyTheirLibraryIsCompiledAgain)
{
    TwoLibraries f;
    const auto before = f.compiled();
    std::vector<le::LibertyCellData> cells(2);
    cells[0].library = cells[1].library = f.t;
    cells[0].name = "N1";
    cells[1].name = "N2";
    ASSERT_TRUE(f.session.write().create_liberty_cell_batch(std::move(cells)));
    const auto after = f.compiled();
    EXPECT_TRUE(after->library("t")->cell("N1") && after->library("t")->cell("N2"));
    EXPECT_EQ(after->library("other"), before->library("other"));
}

TEST(LibertyCompiled, AnObjectDeletedFromALibraryThatStaysIsSeen)
{
    TwoLibraries f;
    (void)f.compiled();
    const le::LibertyArcId arc = f.arc();
    ASSERT_TRUE(f.session.write().delete_liberty_arc(arc));
    EXPECT_TRUE(f.compiled()->library("t")->cell("B")->arcs.empty());
}

// As many objects as before, but not the same ones.
TEST(LibertyCompiled, AnObjectDeletedAndOthersMadeAtOnceIsSeen)
{
    TwoLibraries f;
    (void)f.compiled();
    {
        le::WriteView view = f.session.write();
        const le::LibertyCellId cell = view.root().get_liberty_library_cells(f.t)[0];
        const le::LibertyArcId old = view.root().get_liberty_cell_arcs(cell)[0];
        le::LibertyArcData arc = *view.root().get_liberty_arc(old);
        arc.timing_type = le::LibertyTimingType::PRESET;
        const le::LibertyTableData table = *view.root().get_liberty_table(view.root().get_liberty_arc_tables(old)[0]);
        ASSERT_TRUE(view.delete_liberty_arc(old));
        const auto made = view.create_liberty_arc_batch({arc});
        ASSERT_TRUE(made);
        std::vector<le::LibertyTableData> tables{table};
        tables[0].arc = made->at(0);
        ASSERT_TRUE(view.create_liberty_table_batch(std::move(tables)));
    }
    EXPECT_EQ(f.compiled()->library("t")->cell("B")->arcs.at(0).timing_type, le::LibertyTimingType::PRESET);
}

TEST(LibertyCompiled, ADatabaseReadInPlaceOfThisOneIsSeen)
{
    const std::filesystem::path path = le::test::scratch_path("liberty_read_db.led");
    le::Session empty;
    ASSERT_TRUE(empty.write().write_db(path.string()));
    TwoLibraries f;
    EXPECT_EQ(f.compiled()->libraries().size(), 2u);
    ASSERT_TRUE(f.session.write().read_db(path.string()));
    EXPECT_TRUE(f.compiled()->libraries().empty());
    create(f.session, build(library(one_arc)));
    EXPECT_EQ(f.compiled()->libraries().size(), 1u);
    std::filesystem::remove(path);
}

TEST(LibertyCompiled, MoreChangesThanTheLogHoldsAreSeen)
{
    TwoLibraries f;
    (void)f.compiled();
    {
        le::WriteView view = f.session.write();
        ASSERT_TRUE(view.update_liberty_library(f.t, {.nom_voltage = 0.65}));
        for (std::uint64_t i = 0; i <= le::ChangeLog::kCapacity; ++i)
            ASSERT_TRUE(view.update_liberty_cell(view.root().get_liberty_library_cells(f.other)[0], {.area = double(i)}));
    }
    EXPECT_DOUBLE_EQ(f.compiled()->library("t")->data().nom_voltage, 0.65);
}

TEST(LibertyCompiled, AnArcsModeIsAnIndexIntoItsCells)
{
    le::Session session;
    create(session, build(library(R"(
  cell (B) {
    mode_definition (test) { mode_value (off) { when : "!A"; } mode_value (on) { when : "A"; } }
    mode_definition (rw) { mode_value (read) { } }
    pin (A) { direction : input; }
    pin (Z) { direction : output;
      timing () { related_pin : "A"; }
      timing () { related_pin : "A"; mode (test, on); }
      timing () { related_pin : "A"; mode (rw, read); }
      timing () { related_pin : "A"; mode (rw, write); }
    }
  })")));
    const auto before = session.read().liberty_libraries();
    const le::liberty::CompiledCell &b = *before->library("t")->cell("B");
    ASSERT_EQ(b.modes.size(), 2u);
    EXPECT_EQ(b.modes[0].name, "test");
    EXPECT_EQ(b.modes[0].values, (std::vector<le::liberty::CompiledMode::Value>{{"off", "!A"}, {"on", "A"}}));
    EXPECT_EQ(b.modes[1].values, (std::vector<le::liberty::CompiledMode::Value>{{"read", ""}, {"write", ""}}));
    std::vector<std::pair<int, int>> modes;
    for (const le::liberty::CompiledArc &arc : b.arcs)
        modes.emplace_back(arc.mode, arc.mode_value);
    EXPECT_EQ(modes, (std::vector<std::pair<int, int>>{{-1, -1}, {0, 1}, {1, 0}, {1, 1}}));

    // A condition edited in place, and a mode deleted.
    {
        le::WriteView view = session.write();
        const le::LibertyCellId cell = view.root().get_liberty_library_cells(view.root().get_liberty_library_ids()[0])[0];
        const std::vector<le::LibertyModeId> ids = view.root().get_liberty_cell_modes(cell);
        ASSERT_EQ(ids.size(), 2u);
        ASSERT_TRUE(view.update_liberty_mode(ids[0], {.whens = std::vector<std::string>{"A", "!A"}}));
        ASSERT_TRUE(view.delete_liberty_mode(ids[1]));
    }
    const auto after = session.read().liberty_libraries();
    const le::liberty::CompiledCell &c = *after->library("t")->cell("B");
    ASSERT_EQ(c.modes.size(), 1u);
    EXPECT_EQ(c.modes[0].values[0].when, "A");
    EXPECT_EQ(c.arcs[2].mode, -1);
}

// Each thing a compiled generated clock is made from, changed alone.
TEST(LibertyCompiled, AGeneratedClockFollowsItsObject)
{
    le::Session session;
    create(session, build(library(R"(
  cell (D) {
    generated_clock (half) { clock_pin : Z; master_pin : A; divided_by : 2; }
    pin (A) { direction : input; }
    pin (B) { direction : input; }
    pin (Z) { direction : output; }
    pin (Y) { direction : output; }
  })")));
    const auto clock = [&] { return session.read().liberty_libraries()->library("t")->cell("D")->generated_clocks.at(0); };
    le::liberty::CompiledGeneratedClock expected{.name = "half", .pins = {2}, .master_pin = 0, .divided_by = 2};
    EXPECT_EQ(clock(), expected);
    le::LibertyGeneratedClockId id;
    {
        const le::ReadView view = session.read();
        id = view.root().get_liberty_cell_generated_clocks(view.root().get_liberty_library_cells(view.root().get_liberty_library_ids()[0])[0]).at(0);
    }
    const auto change = [&](const le::LibertyGeneratedClockChanges &changes)
    {
        le::WriteView view = session.write();
        EXPECT_TRUE(view.update_liberty_generated_clock(id, changes));
    };
    change({.clock_pins = std::vector<std::string>{"Y", "Z"}});
    expected.pins = {3, 2};
    EXPECT_EQ(clock(), expected);
    change({.master_pin = "B"});
    expected.master_pin = 1;
    EXPECT_EQ(clock(), expected);
    change({.divided_by = 4});
    expected.divided_by = 4;
    EXPECT_EQ(clock(), expected);
    change({.multiplied_by = 3});
    expected.multiplied_by = 3;
    EXPECT_EQ(clock(), expected);
    change({.invert = true});
    expected.invert = true;
    EXPECT_EQ(clock(), expected);
    change({.duty_cycle = 30.0});
    expected.duty_cycle = 30.0;
    EXPECT_EQ(clock(), expected);
    change({.edges = std::vector<int>{1, 2, 3}});
    expected.edges = {1, 2, 3};
    EXPECT_EQ(clock(), expected);
    change({.shifts = std::vector<double>{0, 1e-10, 0}});
    expected.shifts = {0, 1e-10, 0};
    EXPECT_EQ(clock(), expected);
    le::WriteView view = session.write();
    EXPECT_TRUE(view.delete_liberty_generated_clock(id));
    EXPECT_TRUE(view.liberty_libraries()->library("t")->cell("D")->generated_clocks.empty());
}

// Changes of anything else leave them as they are.
TEST(LibertyCompiled, OtherEditsDoNotCompileThemAgain)
{
    TwoLibraries f;
    const auto before = f.compiled();
    ASSERT_TRUE(f.session.write().create_library({.name = "designs"}));
    EXPECT_EQ(f.compiled(), before);
}
