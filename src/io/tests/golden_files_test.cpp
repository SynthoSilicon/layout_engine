#include "../../database/library_helpers.hpp"
#include "codec.hpp"
#include "native_format.hpp"
#include "migration_steps.hpp"
#include "generated/database/schema_version.hpp"
#include "../../test_support/scratch_dir.hpp"

#include "def_reader.hpp"
#include "lef_reader.hpp"
#include "sv_reader.hpp"

#include <gtest/gtest.h>
#include <json.hpp>

#include <filesystem>
#include <fstream>
#include <functional>
#include <set>

// The golden-file corpus: every
// schema version's sample .led files, checked in under
// golden/<schema version>/, must load with every later build. This is
// what backs "a build can always read files written by any older
// version" with evidence rather than a promise.
//
// When the schema version is bumped, add that version's files:
//
//   ./build/backend_tests --gtest_also_run_disabled_tests \
//       --gtest_filter='GoldenFiles.DISABLED_WriteForCurrentSchemaVersion'
//
// and commit golden/<new version>/ alongside the schema change. Files are
// written uncompressed (so they don't depend on zstd's exact output) and
// named <sample>.c<container version>.led.

namespace le::persistence
{
    namespace
    {
        namespace fs = std::filesystem;

        const fs::path kGoldenDir = fs::path(NATIVE_FORMAT_GOLDEN_DIR);

        // complete.5.8.lef: RX's PITCH 1.8, at 20000 database units per micron.
        constexpr int64_t kRxPitch = 36000;

        std::vector<uint8_t> read_bytes(const fs::path &path)
        {
            std::ifstream in(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        }

        struct Sample
        {
            std::string name;
            std::function<void(Root &)> build;
            /// Spot values the file must still hold after loading with this
            /// build, whichever version wrote it.
            std::function<void(const Root &)> check;
        };

        /// The Schematic of Design `name`, or an invalid id.
        SchematicId schematic_of(const Root &root, const std::string &name)
        {
            const DesignId design = find_design_by_name(root, name);
            return design.valid() ? root.get_design_schematic(design) : SchematicId{};
        }

        std::vector<Sample> samples()
        {
            return {
                {"lef_def",
                 [](Root &root) {
                     ASSERT_EQ(LEFReader().read_lef(std::string(LEFDEF_TEST_DIR) + "/complete.5.8.lef", root, "lef_lib"), 0);
                     const TechnologyId technology = root.get_technology_ids().front();
                     for (const char *name : {"M1", "M2", "M3", "METAL1", "V1"})
                         if (!root.get_layer_by_name(name).valid())
                             root.create_layer(LayerData{.technology = technology, .name = name, .type = "ROUTING"});
                     const LibraryId library = root.create_library(LibraryData{.name = "def_lib"});
                     for (const char *name : {"A", "B", "CHK3A"})
                         root.create_design(DesignData{.library = library, .name = name});
                     ASSERT_EQ(DEFReader().read_def(std::string(DEF_TEST_DIR) + "/complete.5.8.def", root, "def_lib"), 0);
                 },
                 [](const Root &root) {
                     const LayerData *rx = root.get_layer(root.get_layer_by_name("RX"));
                     ASSERT_NE(rx, nullptr);
                     EXPECT_EQ(rx->type, "ROUTING");
                     EXPECT_EQ(rx->pitch, kRxPitch);
                     const DesignId design = find_design_by_name(root, "design"); // the DEF's DESIGN
                     ASSERT_TRUE(design.valid());
                     const PlacementData *i1 = root.get_placement(root.get_placement_by_name(root.get_design_layout(design), "I1"));
                     ASSERT_NE(i1, nullptr);
                     EXPECT_EQ(root.get_design(i1->reference_design)->name, "B");
                     // PLACED ( 100 100 ) at the DEF's 1000 units, rescaled to the LEF's 20000.
                     ASSERT_TRUE(i1->location.has_value());
                     EXPECT_EQ(i1->location->x, 2000);
                     EXPECT_EQ(i1->location->y, 2000);
                     EXPECT_EQ(i1->weight, 100.0);
                     // USE values (strings before 0.56.0).
                     const TerminalData *inv_a = root.get_terminal(root.get_terminal_by_name(root.get_design_abstract(find_design_by_name(root, "INV")), "A"));
                     ASSERT_NE(inv_a, nullptr);
                     EXPECT_EQ(inv_a->use, SignalUse::ANALOG);
                     for (const auto &[pin, use] : {std::pair{"P1", SignalUse::POWER}, std::pair{"P7", SignalUse::RESET}})
                     {
                         const PhysicalPortData *port = root.get_physical_port(root.get_physical_port_by_name(root.get_design_layout(design), pin));
                         ASSERT_NE(port, nullptr) << pin;
                         EXPECT_EQ(port->use, use) << pin;
                     }
                     // SPECIALNETS DUMMY's wiring is special, NETS N6's
                     // regular (a 0.53.0 file held this on the Route).
                     const LayoutId layout = root.get_design_layout(design);
                     for (const auto &[net, special] : {std::pair{"DUMMY", true}, std::pair{"N6", false}})
                     {
                         const RouteId route = root.get_route_by_name(layout, net);
                         ASSERT_FALSE(root.get_route_wires(route).empty()) << net;
                         for (const WireId wire : root.get_route_wires(route))
                             EXPECT_EQ(root.get_wire(wire)->is_special, special) << net;
                         for (const ShapeId shape : root.get_route_shapes(route))
                             EXPECT_EQ(root.get_shape(shape)->is_special, special) << net;
                     }
                 }},
                {"testcell",
                 [](Root &root) {
                     ASSERT_EQ(LEFReader().read_lef(std::string(API_TEST_FIXTURES_DIR) + "/testcell.lef", root, "testcell"), 0);
                     ASSERT_EQ(DEFReader().read_def(std::string(API_TEST_FIXTURES_DIR) + "/testcell.def", root, "testcell"), 0);
                 },
                 [](const Root &root) {
                     const LayerData *m1 = root.get_layer(root.get_layer_by_name("M1"));
                     ASSERT_NE(m1, nullptr);
                     EXPECT_EQ(m1->width, 1000);
                     EXPECT_EQ(m1->pitch, 2000);
                     EXPECT_EQ(m1->direction, RoutingDirection::H);
                     const AbstractId cell = root.get_design_abstract(find_design_by_name(root, "TESTCELL"));
                     ASSERT_TRUE(cell.valid());
                     const std::optional<Point> size = root.get_abstract(cell)->size;
                     ASSERT_TRUE(size.has_value());
                     EXPECT_EQ(size->x, 10000);
                     EXPECT_EQ(size->y, 10000);
                     const TerminalData *a = root.get_terminal(root.get_terminal_by_name(cell, "A"));
                     ASSERT_NE(a, nullptr);
                     EXPECT_EQ(a->direction, SignalDirection::INPUT);
                 }},
                {"netlist",
                 [](Root &root) {
                     ASSERT_EQ(SVReader().read_netlist({std::string(IO_TEST_FIXTURES_DIR) + "/gate_netlist_clean.v"}, root, "sv_lib"), 0);
                     const SchematicId top = schematic_of(root, "top");
                     InstanceData *and0 = root.get_instance(root.get_instance_by_name(top, "u_and0"));
                     InstanceData *and1 = root.get_instance(root.get_instance_by_name(top, "u_and1"));
                     ASSERT_TRUE(and0 && and1);
                     and0->dont_touch = true;
                     and1->size_only = true;
                 },
                 [](const Root &root) {
                     const SchematicId top = schematic_of(root, "top");
                     ASSERT_TRUE(top.valid());
                     EXPECT_TRUE(root.get_net_by_name(top, "clk").valid());
                     const InstanceData *and0 = root.get_instance(root.get_instance_by_name(top, "u_and0"));
                     ASSERT_NE(and0, nullptr);
                     EXPECT_EQ(root.get_design(and0->reference_design)->name, "AND2");
                 }},
                // read_rtl keeps what it can't elaborate as source text.
                {"rtl",
                 [](Root &root) {
                     ASSERT_EQ(SVReader().read_rtl({std::string(IO_TEST_FIXTURES_DIR) + "/rtl_invalid_body.sv"}, root, "rtl_lib"), 0);
                     // No machine's paths in a committed file.
                     for (const InstanceId id : root.get_instance_ids())
                         for (auto *text : {&root.get_instance(id)->source_file, &root.get_instance(id)->diagnostic_summary})
                             if (text->has_value())
                                 for (size_t at; (at = (*text)->find(IO_TEST_FIXTURES_DIR "/")) != std::string::npos;)
                                     (*text)->erase(at, std::string_view(IO_TEST_FIXTURES_DIR "/").size());
                 },
                 [](const Root &root) {
                     EXPECT_TRUE(root.get_port_by_name(schematic_of(root, "BUFX1"), "A").valid());
                     const SchematicId spike = schematic_of(root, "spike_mixed");
                     ASSERT_TRUE(spike.valid());
                     bool kept_always_ff = false;
                     for (const InstanceId id : root.get_schematic_instances(spike))
                     {
                         const InstanceData *instance = root.get_instance(id);
                         if (instance->rtl_text && instance->rtl_text->find("always_ff") != std::string::npos)
                             kept_always_ff = instance->diagnostic_summary.has_value();
                     }
                     EXPECT_TRUE(kept_always_ff);
                 }},
            };
        }

        std::map<std::string, uint64_t> class_counts(const Root &root)
        {
            std::map<std::string, uint64_t> counts;
            nt::for_each_pooled([&]<class P>(P) {
                if (const size_t n = P::pool(root).alive_count())
                    counts[std::string(P::name)] = n;
            });
            return counts;
        }

        std::string file_name(const std::string &sample) { return sample + ".c" + std::to_string(kContainerVersion) + ".led"; }

        /// The sample a golden file was written from (its name before ".c<container>.led").
        const Sample *sample_named(const std::string &file)
        {
            static const std::vector<Sample> all = samples();
            for (const Sample &sample : all)
                if (file.starts_with(sample.name + ".c"))
                    return &sample;
            return nullptr;
        }
    }

    TEST(GoldenFiles, DISABLED_WriteForCurrentSchemaVersion)
    {
        const fs::path dir = kGoldenDir / std::string(schema_info::kVersion);
        fs::create_directories(dir);
        nlohmann::json manifest = nlohmann::json::object();
        const fs::path manifest_path = dir / "manifest.json";
        if (fs::exists(manifest_path))
            manifest = nlohmann::json::parse(std::ifstream(manifest_path));
        for (const Sample &sample : samples())
        {
            Root root;
            sample.build(root);
            const std::string name = file_name(sample.name);
            const SaveReport report = save_native(root, (dir / name).string(), SaveOptions{.compression_level = 0});
            ASSERT_TRUE(report.ok()) << report.error;
            manifest[name] = class_counts(root);
        }
        std::ofstream(manifest_path) << manifest.dump(2) << "\n";
    }

    TEST(GoldenFiles, EveryVersionsFilesStillLoad)
    {
        ASSERT_TRUE(fs::is_directory(kGoldenDir)) << kGoldenDir;
        ASSERT_TRUE(fs::exists(kGoldenDir / std::string(schema_info::kVersion) / "manifest.json"))
            << "no golden files for the current schema version " << schema_info::kVersion
            << " - run the DISABLED_WriteForCurrentSchemaVersion test (see this file's header) and commit them";

        int files = 0;
        for (const auto &version_dir : fs::directory_iterator(kGoldenDir))
        {
            if (!version_dir.is_directory())
                continue;
            const std::string version = version_dir.path().filename().string();
            const auto manifest = nlohmann::json::parse(std::ifstream(version_dir.path() / "manifest.json"));
            for (const auto &[name, expected_counts] : manifest.items())
            {
                SCOPED_TRACE(version + "/" + name);
                const fs::path path = version_dir.path() / name;
                ASSERT_TRUE(fs::exists(path));
                ++files;

                Root root;
                const LoadReport report = load_native(root, path.string());
                ASSERT_TRUE(report.ok()) << report.error;
                EXPECT_EQ(report.file_schema_version, version);

                // Every class this build still has keeps every object.
                const auto counts = class_counts(root);
                for (const auto &[klass, rows] : expected_counts.items())
                {
                    bool exists = false;
                    nt::for_each_pooled([&]<class P>(P) { exists = exists || P::name == klass; });
                    if (exists)
                        EXPECT_EQ(counts.contains(klass) ? counts.at(klass) : 0u, rows.get<uint64_t>()) << klass;
                }

                if (const Sample *sample = sample_named(name))
                    sample->check(root);

                // A file of the current version and container re-saves
                // byte-identically: the encoding hasn't drifted.
                if (version == schema_info::kVersion && name.ends_with(".c" + std::to_string(kContainerVersion) + ".led"))
                {
                    const fs::path resaved = le::test::scratch_path("le_golden_resave_" + name);
                    ASSERT_TRUE(save_native(root, resaved.string(), SaveOptions{.compression_level = 0}).ok());
                    EXPECT_EQ(read_bytes(resaved), read_bytes(path)) << "the writer's output changed for an unchanged schema - a format change needs a "
                                                                        "container or schema version bump, not a silent re-encoding";
                    fs::remove(resaved);
                }
            }
        }
        EXPECT_GE(files, 4);
    }

    TEST(GoldenFiles, InstancesAreUnmarkedInFilesOlderThanTheMarks)
    {
        const auto marked = [](const std::string &version)
        {
            Root root;
            const LoadReport report = load_native(root, (kGoldenDir / version / "netlist.c1.led").string());
            EXPECT_TRUE(report.ok()) << report.error;
            std::set<std::string> names;
            size_t instances = 0;
            for (const InstanceId id : root.get_schematic_instances(schematic_of(root, "top")))
            {
                const InstanceData *instance = root.get_instance(id);
                ++instances;
                if (instance->dont_touch)
                    names.insert(instance->name + " dont_touch");
                if (instance->size_only)
                    names.insert(instance->name + " size_only");
            }
            EXPECT_GT(instances, 2u);
            return names;
        };
        EXPECT_EQ(marked("0.63.0"), std::set<std::string>{});
        EXPECT_EQ(marked("0.64.0"), (std::set<std::string>{"u_and0 dont_touch", "u_and1 size_only"}));
    }
}

namespace le::persistence
{
    // A data step's own columns aren't reported as dropped or defaulted.
    TEST(GoldenFiles, MovingIsSpecialToWiringWarnsOnlyThatItRan)
    {
        Root root;
        const LoadReport report = load_native(root, (kGoldenDir / "0.53.0" / "lef_def.c1.led").string());
        ASSERT_TRUE(report.ok()) << report.error;
        EXPECT_TRUE(std::ranges::contains(report.warnings, std::string("applied migration to 0.54.0: Route.is_special moves to its Wires and route Shapes")));
        for (const std::string &warning : report.warnings)
            if (!warning.starts_with("applied"))
                EXPECT_EQ(warning.find("is_special"), std::string::npos) << warning;
    }
}

namespace le::persistence::migration_steps
{
    // An older file's Pins whose names repeat on one Instance: the first
    // keeps its name, each later one gets a free NAME$dupN.
    TEST(MigrationSteps, RenameDuplicatePinsKeepsTheFirstName)
    {
        Root root;
        const SchematicId schematic = root.create_schematic({});
        const InstanceId u1 = root.create_instance({.schematic = schematic, .name = "u1"});
        const InstanceId u2 = root.create_instance({.schematic = schematic, .name = "u2"});
        const PinId first = root.create_pin({.instance = u1, .name = "A"});
        const PinId second = root.create_pin({.instance = u1, .name = "B"});
        const PinId third = root.create_pin({.instance = u1, .name = "A$dup2"});
        const PinId other = root.create_pin({.instance = u2, .name = "C"});
        // Decoded data skips the index, so repeats are possible there.
        root.get_pin(second)->name = "A";
        root.get_pin(other)->name = "A";
        StepData data{.root = root, .dropped_bools = {}};
        rename_duplicate_pins(data);
        EXPECT_EQ(root.get_pin(first)->name, "A");
        EXPECT_EQ(root.get_pin(second)->name, "A$dup3") << "A$dup2 is taken";
        EXPECT_EQ(root.get_pin(third)->name, "A$dup2");
        EXPECT_EQ(root.get_pin(other)->name, "A") << "another Instance's Pin keeps its name";
    }
}
