#include "liberty_ops.hpp"

#include "../schematic/cell_logic.hpp"

#include <format>
#include <set>
#include <utility>

namespace le::liberty
{
    namespace
    {
        constexpr std::string_view duplicate_library_id = "LIB-011";
        constexpr std::string_view refused_id = "LIB-013";
    }

    Result<LibertyLibraryId> create_library(WriteView &view, LibraryBuild build)
    {
        const Root &root = view.root();
        if (root.get_liberty_library(root.get_liberty_library_by_name(build.data.name)))
            return fail(std::string(duplicate_library_id), std::format("library {} is already loaded", build.data.name));
        auto library = view.create_liberty_library(std::move(build.data));
        if (!library)
            return fail(std::string(refused_id), library.error());
        const LibertyLibraryId lib = *library;
        // Imported classes aren't undoable, so a failed view leaves them:
        // delete the half-made library by hand.
        auto undo = [&](std::string text) -> Result<LibertyLibraryId>
        {
            (void)view.delete_liberty_library(lib);
            return fail(std::string(refused_id), std::move(text));
        };
        for (auto &item : build.voltages)
            item.library = lib;
        if (auto r = view.create_liberty_voltage_batch(std::move(build.voltages)); !r)
            return undo(r.error());
        for (auto &item : build.operating_conditions)
            item.library = lib;
        for (auto &item : build.wire_loads)
            item.library = lib;
        for (auto &item : build.wire_load_selections)
            item.library = lib;
        if (auto r = view.create_liberty_operating_conditions_batch(std::move(build.operating_conditions)); !r)
            return undo(r.error());
        if (auto r = view.create_liberty_wire_load_batch(std::move(build.wire_loads)); !r)
            return undo(r.error());
        if (auto r = view.create_liberty_wire_load_selection_batch(std::move(build.wire_load_selections)); !r)
            return undo(r.error());
        for (auto &table : build.driver_waveforms)
            table.library = lib;
        if (auto r = view.create_liberty_table_batch(std::move(build.driver_waveforms)); !r)
            return undo(r.error());

        std::vector<LibertyCellData> cells;
        cells.reserve(build.cells.size());
        for (CellBuild &cell : build.cells)
        {
            cell.data.library = lib;
            cells.push_back(std::move(cell.data));
        }
        auto cell_ids = view.create_liberty_cell_batch(std::move(cells));
        if (!cell_ids)
            return undo(cell_ids.error());

        std::vector<LibertyPinData> pins;
        std::vector<LibertyPinGroupData> groups;
        std::vector<LibertyPgPinData> pg_pins;
        std::vector<std::size_t> first_pin(build.cells.size());
        for (std::size_t c = 0; c < build.cells.size(); ++c)
        {
            const LibertyCellId cell = (*cell_ids)[c];
            first_pin[c] = pins.size();
            for (auto &pin : build.cells[c].pins)
                pin.cell = cell, pins.push_back(std::move(pin));
            for (auto &group : build.cells[c].pin_groups)
                group.cell = cell, groups.push_back(std::move(group));
            for (auto &pg : build.cells[c].pg_pins)
                pg.cell = cell, pg_pins.push_back(std::move(pg));
        }
        // pg_pins first, so pins can name their rails.
        std::vector<std::size_t> first_pg(build.cells.size());
        for (std::size_t c = 0; c < build.cells.size(); ++c)
            first_pg[c] = c == 0 ? 0 : first_pg[c - 1] + build.cells[c - 1].pg_pins.size();
        auto pg_ids = view.create_liberty_pg_pin_batch(std::move(pg_pins));
        if (!pg_ids)
            return undo(pg_ids.error());
        for (std::size_t c = 0; c < build.cells.size(); ++c)
        {
            const CellBuild &cell = build.cells[c];
            for (std::size_t p = 0; p < cell.pins.size(); ++p)
            {
                LibertyPinData &pin = pins[first_pin[c] + p];
                auto rail = [&](const std::vector<int> &rails)
                {
                    if (p >= rails.size() || rails[p] < 0)
                        return LibertyPgPinId{};
                    return (*pg_ids)[first_pg[c] + rails[p]];
                };
                pin.power_pin = rail(cell.pin_power_pg);
                pin.ground_pin = rail(cell.pin_ground_pg);
            }
        }
        auto pin_ids = view.create_liberty_pin_batch(std::move(pins));
        if (!pin_ids)
            return undo(pin_ids.error());
        std::vector<LibertyTableData> pin_tables;
        for (std::size_t c = 0; c < build.cells.size(); ++c)
            for (std::size_t p = 0; p < build.cells[c].pin_tables.size(); ++p)
                for (auto &table : build.cells[c].pin_tables[p])
                    table.pin = (*pin_ids)[first_pin[c] + p], pin_tables.push_back(std::move(table));
        if (auto r = view.create_liberty_table_batch(std::move(pin_tables)); !r)
            return undo(r.error());
        if (auto r = view.create_liberty_pin_group_batch(std::move(groups)); !r)
            return undo(r.error());

        // CCS noise stages (each pin's, then each arc's) and their tables.
        std::vector<LibertyCcsnStageData> stages;
        std::vector<std::vector<LibertyTableData>> stage_tables;
        for (std::size_t c = 0; c < build.cells.size(); ++c)
            for (std::size_t p = 0; p < build.cells[c].pin_stages.size(); ++p)
                for (StageBuild &stage : build.cells[c].pin_stages[p])
                {
                    stage.data.pin = (*pin_ids)[first_pin[c] + p];
                    stages.push_back(std::move(stage.data));
                    stage_tables.push_back(std::move(stage.tables));
                }
        std::vector<LibertyArcData> arcs;
        std::vector<std::vector<LibertyTableData>> arc_tables;
        std::vector<std::vector<StageBuild>> arc_stages;
        for (std::size_t c = 0; c < build.cells.size(); ++c)
            for (ArcBuild &arc : build.cells[c].arcs)
            {
                auto pin = [&](int i) { return i < 0 ? LibertyPinId{} : (*pin_ids)[first_pin[c] + i]; };
                arc.data.cell = (*cell_ids)[c];
                arc.data.from_pin = pin(arc.from_pin);
                arc.data.to_pin = pin(arc.to_pin);
                arc.data.related_output_pin = pin(arc.related_output_pin);
                arcs.push_back(std::move(arc.data));
                arc_tables.push_back(std::move(arc.tables));
                arc_stages.push_back(std::move(arc.stages));
            }
        std::vector<LibertySequentialData> sequentials;
        std::vector<LibertyModeData> modes;
        std::vector<LibertyGeneratedClockData> generated_clocks;
        for (std::size_t c = 0; c < build.cells.size(); ++c)
        {
            for (auto &seq : build.cells[c].sequentials)
                seq.cell = (*cell_ids)[c], sequentials.push_back(std::move(seq));
            for (auto &mode : build.cells[c].modes)
                mode.cell = (*cell_ids)[c], modes.push_back(std::move(mode));
            for (auto &clock : build.cells[c].generated_clocks)
                clock.cell = (*cell_ids)[c], generated_clocks.push_back(std::move(clock));
        }
        if (auto r = view.create_liberty_sequential_batch(std::move(sequentials)); !r)
            return undo(r.error());
        if (auto r = view.create_liberty_mode_batch(std::move(modes)); !r)
            return undo(r.error());
        if (auto r = view.create_liberty_generated_clock_batch(std::move(generated_clocks)); !r)
            return undo(r.error());
        // ocv_derate groups (the library's, then each cell's), then their tables.
        std::vector<LibertyOcvDerateData> derates;
        std::vector<std::vector<LibertyTableData>> derate_tables;
        for (OcvDerateBuild &g : build.ocv_derates)
        {
            g.data.library = lib;
            derates.push_back(std::move(g.data));
            derate_tables.push_back(std::move(g.tables));
        }
        for (std::size_t c = 0; c < build.cells.size(); ++c)
            for (OcvDerateBuild &g : build.cells[c].ocv_derates)
            {
                g.data.cell = (*cell_ids)[c];
                derates.push_back(std::move(g.data));
                derate_tables.push_back(std::move(g.tables));
            }
        auto derate_ids = view.create_liberty_ocv_derate_batch(std::move(derates));
        if (!derate_ids)
            return undo(derate_ids.error());
        std::vector<LibertyTableData> factor_tables;
        for (std::size_t g = 0; g < derate_tables.size(); ++g)
            for (auto &table : derate_tables[g])
                table.ocv_derate = (*derate_ids)[g], factor_tables.push_back(std::move(table));
        if (auto r = view.create_liberty_table_batch(std::move(factor_tables)); !r)
            return undo(r.error());
        auto arc_ids = view.create_liberty_arc_batch(std::move(arcs));
        if (!arc_ids)
            return undo(arc_ids.error());
        std::vector<LibertyTableData> tables;
        for (std::size_t a = 0; a < arc_tables.size(); ++a)
            for (auto &table : arc_tables[a])
                table.arc = (*arc_ids)[a], tables.push_back(std::move(table));
        if (auto r = view.create_liberty_table_batch(std::move(tables)); !r)
            return undo(r.error());
        for (std::size_t a = 0; a < arc_stages.size(); ++a)
            for (StageBuild &stage : arc_stages[a])
            {
                stage.data.arc = (*arc_ids)[a];
                stages.push_back(std::move(stage.data));
                stage_tables.push_back(std::move(stage.tables));
            }
        auto stage_ids = view.create_liberty_ccsn_stage_batch(std::move(stages));
        if (!stage_ids)
            return undo(stage_ids.error());
        std::vector<LibertyTableData> noise_tables;
        for (std::size_t s = 0; s < stage_tables.size(); ++s)
            for (auto &table : stage_tables[s])
                table.ccsn_stage = (*stage_ids)[s], noise_tables.push_back(std::move(table));
        if (auto r = view.create_liberty_table_batch(std::move(noise_tables)); !r)
            return undo(r.error());
        return lib;
    }

    std::expected<LoadResult, std::vector<Error>> load_libraries(WriteView &view, std::vector<Result<BuildResult>> builds,
                                                                 const std::vector<std::string> &paths)
    {
        std::vector<Error> errors;
        std::set<std::string> names;
        for (std::size_t i = 0; i < builds.size(); ++i)
        {
            if (!builds[i])
            {
                errors.push_back(builds[i].error());
                continue;
            }
            const BuildResult &built = *builds[i];
            errors.insert(errors.end(), built.errors.begin(), built.errors.end());
            if (built.libraries.empty())
                errors.push_back(Error{"LIB-012", std::format("{}: has no library group", i < paths.size() ? paths[i] : "")});
            for (const LibraryBuild &library : built.libraries)
                if (!names.insert(library.data.name).second)
                    errors.push_back(Error{"LIB-011", std::format("library {} is read twice", library.data.name)});
        }
        if (!errors.empty())
            return std::unexpected(std::move(errors));

        // What cells do is read before their data is moved into the session.
        schematic::CellLogicLibrary logic = view.cell_logic();
        for (const auto &built : builds)
            for (const LibraryBuild &library : built->libraries)
                schematic::add_cell_logic(library, logic);

        LoadResult result;
        const Root &root = view.root();
        std::vector<std::string> in_order;
        for (const auto &built : builds)
            for (const LibraryBuild &library : built->libraries)
                in_order.push_back(library.data.name);
        for (const std::string &name : in_order)
        {
            const LibertyLibraryId old = root.get_liberty_library_by_name(name);
            if (!root.get_liberty_library(old))
                continue;
            if (!view.delete_liberty_library(old))
                return std::unexpected(std::vector<Error>{{"LIB-013", std::format("library {} couldn't be deleted", name)}});
            result.replaced.push_back(name);
        }
        for (auto &built : builds)
            for (LibraryBuild &library : built->libraries)
            {
                auto id = create_library(view, std::move(library));
                if (!id)
                {
                    // Libraries aren't undoable: remove those this call made.
                    for (LibertyLibraryId made : result.libraries)
                        (void)view.delete_liberty_library(made);
                    return std::unexpected(std::vector<Error>{id.error()});
                }
                result.libraries.push_back(*id);
            }
        if (logic != view.cell_logic())
            view.set_cell_logic(std::move(logic));
        return result;
    }
}
