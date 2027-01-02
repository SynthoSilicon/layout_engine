// The library store: building files in parallel gives
// the same objects as serially; loading replaces libraries of the same name;
// skip_lvf; and liberty_report's summary.

#include <le/extension.hpp>
#include <le/liberty.hpp>
#include <le/schematic.hpp>

#include <gtest/gtest.h>
#include <oneapi/tbb/task_arena.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace
{
    using le::liberty::BuildOptions;

    // build_files on at most `threads` threads.
    std::vector<le::liberty::Result<le::liberty::BuildResult>> build_on(int threads, const std::vector<std::string> &files)
    {
        oneapi::tbb::task_arena arena(threads);
        return arena.execute([&] { return le::liberty::build_files(files); });
    }

    const std::filesystem::path liberty_dir = std::filesystem::path(LIBERTY_TEST_DATA_DIR);

    std::vector<std::string> all_files()
    {
        std::vector<std::string> files;
        for (const char *name : {"sta_tt_0p9v_nldm", "sta_tt_0p9v_ccs", "sta_tt_0p9v_ocv", "sta_tt_0p9v_noise", "sta_tt_0p9v_mv"})
            files.push_back((liberty_dir / (std::string(name) + ".lib")).string());
        return files;
    }

    // Loads `files` built on `threads` threads into a fresh session and
    // describes every object: its token and its properties, in order.
    std::vector<std::string> load_and_describe(const std::vector<std::string> &files, int threads)
    {
        le::Session session;
        auto builds = build_on(threads, files);
        std::vector<std::string> out;
        {
            le::WriteView view = session.write("read");
            auto loaded = le::liberty::load_libraries(view, std::move(builds), files);
            EXPECT_TRUE(loaded);
            if (!loaded)
                return out;
            for (le::LibertyLibraryId id : loaded->libraries)
                out.push_back(view.format_token(le::ObjectId(id)));
        }
        le::ReadView view = session.read();
        const le::Root &root = view.root();
        auto describe = [&](le::ObjectId id)
        {
            std::string line = view.format_token(id);
            for (const le::PropertyValue &value : view.properties(id))
                line += " " + value.name + "=" + le::format_property_text(value);
            out.push_back(std::move(line));
        };
        for (le::LibertyCellId c : root.get_liberty_cell_ids())
            describe(le::ObjectId(c));
        for (le::LibertyPinId p : root.get_liberty_pin_ids())
            describe(le::ObjectId(p));
        for (le::LibertyArcId a : root.get_liberty_arc_ids())
            describe(le::ObjectId(a));
        for (le::LibertyTableId t : root.get_liberty_table_ids())
            describe(le::ObjectId(t));
        return out;
    }

    std::string library_text(std::string_view name, std::string_view extra = "")
    {
        return std::format("library ({}) {{ {} cell (X) {{ area : 1; pin (A) {{ direction : input; }} }} }}\n", name, extra);
    }
}

// Parallel and serial loads make the same objects, in the same order, with
// the same tokens and properties.
TEST(LibertyStore, ParallelEqualsSerial)
{
    const std::vector<std::string> files = all_files();
    const std::vector<std::string> serial = load_and_describe(files, 1);
    ASSERT_GT(serial.size(), 1000u);
    EXPECT_EQ(serial[0], "liberty_library:sta_tt_0p9v");
    for (int threads : {2, 4, 8})
        EXPECT_EQ(load_and_describe(files, threads), serial) << threads << " threads";
}

// A loaded library of the same name is replaced; nothing changes on an error.
TEST(LibertyStore, ReplaceAndErrors)
{
    le::Session session;
    auto load = [&](std::vector<std::string> texts)
    {
        std::vector<le::liberty::Result<le::liberty::BuildResult>> builds;
        std::vector<std::string> paths;
        for (std::size_t i = 0; i < texts.size(); ++i)
        {
            paths.push_back(std::format("f{}.lib", i));
            builds.push_back(le::liberty::build_text(texts[i], paths.back()));
        }
        le::WriteView view = session.write("read");
        auto loaded = le::liberty::load_libraries(view, std::move(builds), paths);
        if (!loaded)
            view.fail();
        return loaded;
    };
    auto first = load({library_text("a"), library_text("b")});
    ASSERT_TRUE(first);
    EXPECT_TRUE(first->replaced.empty());
    EXPECT_EQ(first->libraries.size(), 2u);
    const auto hash = [&](const char *name)
    {
        const le::ReadView view = session.read();
        return view.root().get_liberty_library(view.root().get_liberty_library_by_name(name))->sha256;
    };
    EXPECT_EQ(hash("a"), le::sha256(library_text("a")));
    EXPECT_EQ(hash("b"), le::sha256(library_text("b")));

    auto again = load({library_text("b", "nom_voltage : 0.8;")});
    ASSERT_TRUE(again);
    EXPECT_EQ(again->replaced, std::vector<std::string>{"b"});
    EXPECT_EQ(hash("b"), le::sha256(library_text("b", "nom_voltage : 0.8;")));
    {
        le::ReadView view = session.read();
        const le::Root &root = view.root();
        EXPECT_EQ(root.get_liberty_library_ids().size(), 2u);
        EXPECT_EQ(root.get_liberty_cell_ids().size(), 2u);
        EXPECT_DOUBLE_EQ(root.get_liberty_library(root.get_liberty_library_by_name("b"))->nom_voltage, 0.8);
    }

    // Every error of every file at once, and nothing made or replaced.
    auto bad = load({library_text("c"), library_text("c"), "library (d) { cell (X) { area : big; } }\n", "cell (Y) { }\n"});
    ASSERT_FALSE(bad);
    std::vector<std::string> ids;
    for (const le::liberty::Error &e : bad.error())
        ids.push_back(e.id);
    EXPECT_NE(std::ranges::find(ids, "LIB-011"), ids.end());
    EXPECT_NE(std::ranges::find(ids, "LIB-012"), ids.end());
    le::ReadView view = session.read();
    EXPECT_EQ(view.root().get_liberty_library_ids().size(), 2u);
    EXPECT_FALSE(view.root().get_liberty_library(view.root().get_liberty_library_by_name("c")));
}

// skip_lvf leaves the LVF tables out and keeps the nominal tables and AOCV.
TEST(LibertyStore, SkipLvf)
{
    const std::string ocv = (liberty_dir / "sta_tt_0p9v_ocv.lib").string();
    auto full = le::liberty::build_file(ocv);
    auto skipped = le::liberty::build_file(ocv, BuildOptions{.skip_lvf = true});
    ASSERT_TRUE(full && skipped);
    ASSERT_TRUE(skipped->ok());
    const auto &lib = skipped->libraries.at(0);
    EXPECT_EQ(lib.data.skipped, std::vector<std::string>{"lvf"});
    EXPECT_EQ(lib.ocv_derates.size(), full->libraries[0].ocv_derates.size());
    std::size_t nominal_full = 0, nominal_skipped = 0;
    for (const auto &cell : full->libraries[0].cells)
        for (const auto &arc : cell.arcs)
            for (const auto &t : arc.tables)
                nominal_full += t.statistic == le::LibertyTableStatistic::NOMINAL;
    for (const auto &cell : lib.cells)
        for (const auto &arc : cell.arcs)
            for (const auto &t : arc.tables)
            {
                EXPECT_EQ(t.statistic, le::LibertyTableStatistic::NOMINAL);
                ++nominal_skipped;
            }
    EXPECT_EQ(nominal_skipped, nominal_full);
}

// liberty_report's summary, cell rows and unsupported attributes.
TEST(LibertyStore, Report)
{
    le::Session session;
    const std::vector<std::string> files{(liberty_dir / "sta_tt_0p9v_mv.lib").string(), (liberty_dir / "sta_tt_0p9v_ocv.lib").string()};
    le::LibertyLibraryId mv, ocv;
    {
        le::WriteView view = session.write("read");
        auto loaded = le::liberty::load_libraries(view, le::liberty::build_files(files), files);
        ASSERT_TRUE(loaded);
        mv = loaded->libraries[0];
        ocv = loaded->libraries[1];
    }
    le::ReadView view = session.read();
    const std::string text = le::liberty::report_library(view.root(), mv, {.cells = "LS*", .unsupported = true});
    for (const char *wanted : {"Library sta_tt_0p9v_mv", "units         time ns, capacitance pF, voltage V",
                               "supplies      VDD 0.9 V, VDDL 0.7 V", "cells         29 (", "skipped       none",
                               "LSLH_MV_X1", "level shifter LH", "LSHL_MV_X1", "level shifter HL"})
        EXPECT_NE(text.find(wanted), std::string::npos) << wanted << "\n" << text;
    EXPECT_EQ(text.find("INV_X1"), std::string::npos) << text;
    const std::string ocv_text = le::liberty::report_library(view.root(), ocv);
    EXPECT_NE(ocv_text.find("LVF ("), std::string::npos) << ocv_text;
    EXPECT_NE(ocv_text.find("AOCV (4 ocv_derate groups)"), std::string::npos) << ocv_text;
    EXPECT_TRUE(le::liberty::report_library(view.root(), le::LibertyLibraryId{}).empty());
}

// Nangate45 typical CCS read into objects (target: under 2 s).
TEST(LibertyStore, BenchNangate45Read)
{
    const char *data = std::getenv("LIBERTY_BENCH_DATA");
    if (!data)
        GTEST_SKIP() << "LIBERTY_BENCH_DATA not set";
    const std::string dir = std::string(data) + "/__Nangate/";
    const std::vector<std::string> one{dir + "NangateOpenCellLibrary_typical_ccs.lib"};
    const std::vector<std::string> two{dir + "NangateOpenCellLibrary_typical_ccs.lib", dir + "NangateOpenCellLibrary_slow_ccs.lib"};
    if (!std::filesystem::exists(two[1]))
        GTEST_SKIP() << two[1] << " not found";
    // Typical into objects, on one thread.
    le::Session session;
    const auto start = std::chrono::steady_clock::now();
    auto builds = build_on(1, one);
    const auto built = std::chrono::steady_clock::now();
    {
        le::WriteView view = session.write("read");
        auto loaded = le::liberty::load_libraries(view, std::move(builds), one);
        ASSERT_TRUE(loaded);
    }
    const auto created = std::chrono::steady_clock::now();
    EXPECT_EQ(session.read().root().get_liberty_cell_ids().size(), 134u);
    const double build_time = std::chrono::duration<double>(built - start).count();
    const double create_time = std::chrono::duration<double>(created - built).count();
    // Typical and slow (both named NangateOpenCellLibrary, so built, not
    // loaded together) on one thread and on two.
    auto build_both = [&](int threads)
    {
        const auto t0 = std::chrono::steady_clock::now();
        auto results = build_on(threads, two);
        for (const auto &r : results)
            EXPECT_TRUE(r && r->ok());
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };
    const double both_serial = build_both(1), both_parallel = build_both(2);
    std::cout << std::format("[bench] Nangate45 typical CCS into objects: {:.3f} s ({:.3f} s build, {:.3f} s create); "
                             "typical + slow built on 1 thread {:.3f} s, on 2 threads {:.3f} s\n",
                             build_time + create_time, build_time, create_time, both_serial, both_parallel);
    EXPECT_LT(build_time + create_time, 2.0);
}

// What read_liberty tells the schematic view of each cell is what reading the
// file for that alone does.
TEST(LibertyStore, CellsDoTheSameHoweverTheyAreRead)
{
    for (const std::string &file : all_files())
    {
        le::schematic::CellLogicLibrary alone;
        ASSERT_TRUE(le::schematic::read_cell_logic(file, alone));
        le::Session session;
        auto builds = le::liberty::build_files({file});
        le::WriteView view = session.write();
        ASSERT_TRUE(le::liberty::load_libraries(view, std::move(builds), {file}));
        EXPECT_GT(alone.size(), 10u);
        EXPECT_TRUE(view.cell_logic() == alone) << file;
    }
}

// An extension's context gives the libraries its session's views give, with a
// view open.
TEST(LibertyStore, AnExtensionsContextHasThemToo)
{
    le::Session session;
    const le::ext::ExtensionContext context(session.handle(), "test_ext");
    auto builds = le::liberty::build_files({all_files().front()});
    le::WriteView view = session.write();
    EXPECT_TRUE(context.liberty_libraries()->libraries().empty());
    ASSERT_TRUE(le::liberty::load_libraries(view, std::move(builds), {"x.lib"}));
    EXPECT_EQ(context.liberty_libraries()->libraries().size(), 1u);
    EXPECT_EQ(context.liberty_libraries(), view.liberty_libraries());
}

// A cell two libraries have is drawn as the last one read says, and stays so
// when that library goes; an error leaves everything as it was.
TEST(LibertyStore, TheLastLibraryReadSaysWhatACellDoes)
{
    le::Session session;
    const auto load = [&](std::string_view name, std::string_view function)
    {
        const std::string text = std::format(
            "library ({}) {{ cell (X) {{ pin (A) {{ direction : input; }} pin (Z) {{ direction : output; function : \"{}\"; }} }} }}", name, function);
        std::vector<le::liberty::Result<le::liberty::BuildResult>> builds{le::liberty::build_text(text, "x.lib")};
        le::WriteView view = session.write();
        return le::liberty::load_libraries(view, std::move(builds), {"x.lib"}).has_value();
    };
    const auto is_inverter = [&] { return session.read().cell_logic().at("X").gates.inverted; };
    ASSERT_TRUE(load("a", "A"));
    EXPECT_FALSE(is_inverter());
    const std::uint64_t version = session.read().cell_logic_version();
    ASSERT_TRUE(load("b", "A"));
    EXPECT_EQ(session.read().cell_logic_version(), version) << "the same gates: nothing to draw again";
    ASSERT_TRUE(load("b", "!A"));
    EXPECT_TRUE(is_inverter());
    EXPECT_FALSE(load("c", "A &"));
    EXPECT_TRUE(is_inverter());
    {
        le::WriteView view = session.write();
        ASSERT_TRUE(view.delete_liberty_library(view.root().get_liberty_library_by_name("b")));
    }
    EXPECT_TRUE(is_inverter());
}
