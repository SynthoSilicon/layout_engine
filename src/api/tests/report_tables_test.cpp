// Report tables: replacing one by name, deleting one source's tables, CSV
// output, undo, and staying out of write_db's file.

#include "session_test.hpp"
#include "../edit_ops.hpp"
#include "../le_handle.hpp"
#include "../../test_support/scratch_dir.hpp"
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>

namespace
{
    namespace fs = std::filesystem;

    le::ReportTableData table(const std::string &name, const std::string &source, std::vector<le::ReportRow> rows = {})
    {
        return le::ReportTableData{.name = name,
                                   .description = "Pins without a terminal",
                                   .source = source,
                                   .columns = {{.name = "pin", .type = le::ReportColumnType::STRING, .units = ""},
                                               {.name = "distance", .type = le::ReportColumnType::REAL, .units = "um"}},
                                   .rows = std::move(rows)};
    }

    std::string read_file(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    struct ReportTables : le::test::SessionTest
    {
        size_t table_count() const { return read().root().get_report_table_ids().size(); }
        const le::ReportTableData *named(const le::ReadView &view, const std::string &name) const
        {
            return view.root().get_report_table(view.root().get_report_table_by_name(name));
        }
    };

    TEST_F(ReportTables, ReplaceSwapsTheTableOfTheSameName)
    {
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A", "1.5"}}})));
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "pass", .cells = {"B", "0"}}, {.status = "fail", .cells = {"C", "2"}}})));
        EXPECT_EQ(table_count(), 1u);
        const le::ReadView view = read();
        const le::ReportTableData *pins = named(view, "pins");
        ASSERT_NE(pins, nullptr);
        ASSERT_EQ(pins->rows.size(), 2u);
        EXPECT_EQ(pins->rows[0].cells[0], "B");
    }

    TEST_F(ReportTables, RefusedTableLeavesTheOldOne)
    {
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A", "1"}}})));
        const auto short_row = write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A"}}}));
        ASSERT_FALSE(short_row);
        EXPECT_EQ(short_row.error(), "report table 'pins': row 1 has 1 cells for 2 columns");
        EXPECT_FALSE(write().replace_report_table(table("pins", "pin_check", {{.status = "", .cells = {"A", "1"}}})));
        EXPECT_FALSE(write().replace_report_table(table("a/b", "pin_check")));
        EXPECT_FALSE(write().replace_report_table(table("", "pin_check")));
        const le::ReadView view = read();
        ASSERT_NE(named(view, "pins"), nullptr);
        EXPECT_EQ(named(view, "pins")->rows[0].cells[1], "1");
    }

    TEST_F(ReportTables, CreateRefusesADuplicateName)
    {
        ASSERT_TRUE(write().create_report_table(table("pins", "pin_check")));
        EXPECT_FALSE(write().create_report_table(table("pins", "other")));
    }

    TEST_F(ReportTables, DeleteBySourceLeavesOtherSources)
    {
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check")));
        ASSERT_TRUE(write().replace_report_table(table("pins_2", "pin_check")));
        ASSERT_TRUE(write().replace_report_table(table("opens", "connectivity")));
        const auto deleted = write().delete_report_tables("pin_check");
        ASSERT_TRUE(deleted);
        EXPECT_EQ(*deleted, 2u);
        const le::ReadView view = read();
        EXPECT_EQ(view.root().get_report_table_ids().size(), 1u);
        EXPECT_NE(named(view, "opens"), nullptr);
    }

    TEST_F(ReportTables, ReplaceIsOneUndoStep)
    {
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A", "1"}}})));
        write().begin_command("replace_report_table");
        const bool replaced = write().replace_report_table(table("pins", "pin_check", {{.status = "pass", .cells = {"B", "2"}}})).has_value();
        write().end_command(replaced);
        ASSERT_TRUE(replaced);
        ASSERT_TRUE(write().undo().value_or(false));
        const le::ReadView view = read();
        ASSERT_NE(named(view, "pins"), nullptr);
        EXPECT_EQ(named(view, "pins")->rows[0].cells[0], "A");
        EXPECT_EQ(view.root().get_report_table_ids().size(), 1u);
    }

    TEST_F(ReportTables, CsvTextQuotesOnlyWhatNeedsIt)
    {
        const le::ReportTableData data = table("pins", "pin_check",
                                               {{.status = "fail", .cells = {"A", "1.5"}},
                                                {.status = "review", .cells = {"B,C", "say \"hi\""}},
                                                {.status = "pass", .cells = {"line\nbreak", ""}}});
        EXPECT_EQ(le::edit::report_table_csv(data), "Status,pin,distance\n"
                                                    "fail,A,1.5\n"
                                                    "review,\"B,C\",\"say \"\"hi\"\"\"\n"
                                                    "pass,\"line\nbreak\",\n");
    }

    TEST_F(ReportTables, WriteCsvNamesEachFileAfterItsTable)
    {
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A", "1"}}})));
        const auto opens = write().replace_report_table(table("opens", "connectivity"));
        ASSERT_TRUE(opens);
        const fs::path dir = fs::path(le::test::scratch_path("le_report_csv"));
        const auto all = write().write_report_csv(dir.string());
        ASSERT_TRUE(all) << all.error();
        EXPECT_EQ(all->size(), 2u);
        EXPECT_EQ(read_file(dir / "pins.csv"), "Status,pin,distance\nfail,A,1\n");
        EXPECT_EQ(read_file(dir / "opens.csv"), "Status,pin,distance\n");

        fs::remove_all(dir);
        const le::ReportTableId only[] = {*opens};
        const auto one = write().write_report_csv(dir.string(), only);
        ASSERT_TRUE(one);
        EXPECT_EQ(*one, std::vector<std::string>{(dir / "opens.csv").string()});
        EXPECT_FALSE(fs::exists(dir / "pins.csv"));
        fs::remove_all(dir);
    }

    TEST_F(ReportTables, WriteDbLeavesThemOut)
    {
        ASSERT_TRUE(write().create_library(le::LibraryData{.name = "lib"}));
        ASSERT_TRUE(write().replace_report_table(table("pins", "pin_check", {{.status = "fail", .cells = {"A", "1"}}})));
        const fs::path path = fs::path(le::test::scratch_path("le_report_tables")) / "design.led";
        fs::create_directories(path.parent_path());
        ASSERT_TRUE(write().write_db(path.string()));

        le::test::SessionHelpers loaded;
        ASSERT_TRUE(loaded.write().read_db(path.string()));
        const le::ReadView view = loaded.read();
        EXPECT_EQ(view.root().get_library_ids().size(), 1u);
        EXPECT_TRUE(view.root().get_report_table_ids().empty());
        fs::remove_all(path.parent_path());
    }
}
