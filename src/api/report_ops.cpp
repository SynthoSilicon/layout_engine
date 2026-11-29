#include "edit_ops.hpp"
#include "le_handle.hpp"

#include <fmt/format.h>

#include <filesystem>
#include <fstream>
#include <set>

namespace le::edit
{
    namespace
    {
        // The name becomes `<name>.csv`, so it must be one path component.
        std::optional<std::string> check_report_table_name(const std::string &name)
        {
            if (name.empty())
                return "a report table needs a name";
            if (name == "." || name == ".." || name.find_first_of(std::string_view("/\0", 2)) != std::string::npos)
                return fmt::format("report table name '{}' can't be used as a file name", name);
            return std::nullopt;
        }

        void append_csv_field(std::string &out, std::string_view field)
        {
            if (field.find_first_of(",\"\r\n") == std::string_view::npos)
            {
                out += field;
                return;
            }
            out += '"';
            for (char c : field)
            {
                if (c == '"')
                    out += '"';
                out += c;
            }
            out += '"';
        }
    }

    std::optional<std::string> check_report_table_create(const Root &, const ReportTableData &data)
    {
        if (auto error = check_report_table_name(data.name))
            return error;
        for (size_t i = 0; i < data.rows.size(); ++i)
        {
            const ReportRow &row = data.rows[i];
            if (row.status.empty())
                return fmt::format("report table '{}': row {} has no status", data.name, i + 1);
            if (row.cells.size() != data.columns.size())
                return fmt::format("report table '{}': row {} has {} cells for {} columns", data.name, i + 1, row.cells.size(),
                                   data.columns.size());
        }
        return std::nullopt;
    }

    std::optional<std::string> check_report_table_update(const Root &, const ReportTableData &, const ReportTableChanges &changes)
    {
        return changes.name ? check_report_table_name(*changes.name) : std::nullopt;
    }

    std::expected<ReportTableId, std::string> replace_report_table(LeHandle &handle, ReportTableData data)
    {
        if (auto error = check_report_table_create(handle.root, data))
            return std::unexpected(*error);
        if (const ReportTableId existing = handle.root.get_report_table_by_name(data.name); existing.valid())
            if (auto deleted = delete_report_table(handle, existing); !deleted)
                return std::unexpected(deleted.error());
        return create_report_table(handle, std::move(data));
    }

    std::expected<size_t, std::string> delete_report_tables_by_source(LeHandle &handle, std::string_view source)
    {
        std::vector<ReportTableId> doomed;
        handle.root.for_each_report_table_id([&](ReportTableId id) {
            if (handle.root.get_report_table(id)->source == source)
                doomed.push_back(id);
        });
        if (doomed.empty())
            return size_t{0};
        if (auto deleted = delete_report_table_batch(handle, doomed); !deleted)
            return std::unexpected(deleted.error());
        return doomed.size();
    }

    std::string report_table_csv(const ReportTableData &table)
    {
        std::string out = "Status";
        for (const ReportColumn &column : table.columns)
        {
            out += ',';
            append_csv_field(out, column.name);
        }
        out += '\n';
        for (const ReportRow &row : table.rows)
        {
            append_csv_field(out, row.status);
            for (const std::string &cell : row.cells)
            {
                out += ',';
                append_csv_field(out, cell);
            }
            out += '\n';
        }
        return out;
    }

    std::expected<std::vector<std::string>, std::string> write_report_csv(const Root &root, std::span<const ReportTableId> tables,
                                                                          const std::string &directory)
    {
        std::vector<ReportTableId> ids(tables.begin(), tables.end());
        if (ids.empty())
            ids = root.get_report_table_ids();
        std::set<ReportTableId> seen;
        std::vector<const ReportTableData *> data;
        for (ReportTableId id : ids)
        {
            const ReportTableData *table = root.get_report_table(id);
            if (!table)
                return std::unexpected(std::string("no such report table"));
            if (seen.insert(id).second)
                data.push_back(table);
        }
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec)
            return std::unexpected(fmt::format("can't create directory '{}': {}", directory, ec.message()));
        std::vector<std::string> written;
        for (const ReportTableData *table : data)
        {
            const std::string path = (std::filesystem::path(directory) / (table->name + ".csv")).string();
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            const std::string csv = report_table_csv(*table);
            file.write(csv.data(), static_cast<std::streamsize>(csv.size()));
            if (!file)
                return std::unexpected(fmt::format("can't write '{}'", path));
            written.push_back(path);
        }
        return written;
    }
}
