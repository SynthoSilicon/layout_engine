#include "collapse.hpp"

#include "bit_names.hpp"
#include "flat_connectivity.hpp"
#include "routes.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace le::schematic
{
    namespace
    {
        const CellLogic *logic_of(const Root &root, const CellLogicLibrary &logic, InstanceId instance)
        {
            const InstanceData *data = root.get_instance(instance);
            const DesignData *design = data ? root.get_design(data->reference_design) : nullptr;
            const auto it = design ? logic.find(design->name) : logic.end();
            return it == logic.end() ? nullptr : &it->second;
        }

        struct Buffer
        {
            PinId input, output;
            bool inverts = false;
        };

        // A buffer or an inverter that always drives.
        std::optional<Buffer> buffer_of(const Root &root, const CellLogicLibrary &logic, InstanceId instance)
        {
            const CellLogic *cell = logic_of(root, logic, instance);
            if (!cell || cell->kind != CellLogic::Kind::GATES || cell->gates.shape != Gate::Shape::BUFFER || !cell->enable.empty())
                return std::nullopt;
            Buffer buffer{.inverts = cell->gates.inverted};
            for (const PinId pin : root.get_instance_pins(instance))
                if (const std::string &name = root.get_pin(pin)->name; name == cell->output)
                    buffer.output = pin;
                else if (name == cell->gates.inputs.front().pin)
                    buffer.input = pin;
            return root.get_pin(buffer.input) && root.get_pin(buffer.output) ? std::optional(buffer) : std::nullopt;
        }

        // The one other pin on the net of `from`, when nothing else is on it.
        PinId only_other(const Root &root, PinId from)
        {
            const NetId net = root.get_pin(from)->net;
            const NetData *data = root.get_net(net);
            if (!data || root.get_net(data->joined_to) || !root.get_net_joined_nets(net).empty() || !net_ports(root, net).empty())
                return {};
            const auto &pins = root.get_net_pins(net);
            if (pins.size() != 2)
                return {};
            return *pins.begin() == from ? *std::next(pins.begin()) : *pins.begin();
        }

        // The buffer that is all `from` drives.
        InstanceId next_buffer(const Root &root, const CellLogicLibrary &logic, const Buffer &from)
        {
            const PinId pin = only_other(root, from.output);
            if (!root.get_pin(pin))
                return {};
            const InstanceId cell = root.get_pin(pin)->instance;
            const auto buffer = buffer_of(root, logic, cell);
            return buffer && buffer->input == pin ? cell : InstanceId{};
        }

        void collapse_buffers(const Root &root, const CellLogicLibrary &logic, const std::set<InstanceId> &cells, std::vector<std::set<InstanceId>> &groups)
        {
            std::map<InstanceId, InstanceId> next;
            std::set<InstanceId> entered;
            for (const InstanceId cell : cells)
                if (const auto buffer = buffer_of(root, logic, cell))
                    if (const InstanceId to = next_buffer(root, logic, *buffer); to != cell && cells.contains(to))
                    {
                        next.emplace(cell, to);
                        entered.insert(to);
                    }
            // From each first one; a ring has none and stays.
            for (const auto &[first, second] : next)
            {
                if (entered.contains(first))
                    continue;
                std::vector<InstanceId> chain{first};
                for (auto it = next.find(first); it != next.end(); it = next.find(it->second))
                    chain.push_back(it->second);
                std::vector<std::size_t> inverters;
                for (std::size_t i = 0; i < chain.size(); ++i)
                    if (buffer_of(root, logic, chain[i])->inverts)
                        inverters.push_back(i);
                // An inversion stays in sight: an odd inverter on its own, the
                // first or the last, whichever leaves the longer part.
                std::size_t alone = chain.size();
                if (inverters.size() % 2 != 0)
                    alone = chain.size() - 1 - inverters.front() > inverters.back() ? inverters.front() : inverters.back();
                const auto group = [&](std::size_t from, std::size_t to)
                {
                    if (from + 1 < to)
                        groups.emplace_back(chain.begin() + static_cast<std::ptrdiff_t>(from), chain.begin() + static_cast<std::ptrdiff_t>(to));
                };
                group(0, alone);
                group(alone + 1, chain.size());
            }
        }

        void collapse_registers(const Root &root, const CellLogicLibrary &logic, const RegisterSplit &split, const std::set<InstanceId> &cells,
                                std::vector<std::set<InstanceId>> &groups)
        {
            // By name, kind, and the net of each pin that keeps bits apart.
            using Controls = std::map<std::string, NetId>;
            // Nets that are joined are one: the lowest stands for them.
            std::map<NetId, NetId> signals;
            const auto signal_of = [&](NetId net)
            {
                if (!root.get_net(net))
                    return net;
                const auto [it, added] = signals.emplace(net, net);
                if (added)
                    it->second = std::ranges::min(joined_nets(root, net));
                return it->second;
            };
            std::map<std::tuple<std::string, CellLogic::Kind, Controls>, std::set<InstanceId>> registers;
            for (const InstanceId cell : cells)
            {
                const CellLogic *does = logic_of(root, logic, cell);
                if (!does || (does->kind != CellLogic::Kind::FLOP && does->kind != CellLogic::Kind::LATCH))
                    continue;
                const std::optional<BitName> bit = bit_name(root.get_instance(cell)->name, true);
                if (!bit)
                    continue;
                Controls controls;
                for (const PinId pin : root.get_instance_pins(cell))
                    if (const PinData &data = *root.get_pin(pin);
                        (split.clock && data.name == does->clock) || (split.set && does->sets.contains(data.name)) || (split.reset && does->resets.contains(data.name)))
                        controls.emplace(data.name, signal_of(data.net));
                registers[{bit->base, does->kind, std::move(controls)}].insert(cell);
            }
            for (auto &[key, bits] : registers)
                groups.push_back(std::move(bits));
        }
    }

    std::optional<BufferChain> buffer_chain(const Root &root, const CellLogicLibrary &logic, const std::vector<InstanceId> &cells)
    {
        std::map<InstanceId, InstanceId> next;
        std::map<InstanceId, Buffer> buffers;
        std::set<InstanceId> firsts(cells.begin(), cells.end());
        for (const InstanceId cell : cells)
        {
            const auto buffer = buffer_of(root, logic, cell);
            if (!buffer)
                return std::nullopt;
            buffers.emplace(cell, *buffer);
            if (const InstanceId to = next_buffer(root, logic, *buffer); std::ranges::find(cells, to) != cells.end())
            {
                next.emplace(cell, to);
                firsts.erase(to);
            }
        }
        if (firsts.size() != 1 || next.size() + 1 != cells.size())
            return std::nullopt;
        BufferChain chain{.cells = {*firsts.begin()}};
        for (auto it = next.find(chain.cells.back()); it != next.end(); it = next.find(chain.cells.back()))
            chain.cells.push_back(it->second);
        for (const auto &[cell, buffer] : buffers)
            chain.inverts ^= buffer.inverts;
        chain.input = buffers.at(chain.cells.front()).input;
        chain.output = buffers.at(chain.cells.back()).output;
        return chain;
    }

    void collapse(const Root &root, const CellLogicLibrary &logic, Contents &contents, const CollapseOptions &options)
    {
        if (options.buses)
            contents.set_joins_buses(true);
        for (const Occurrence &occurrence : contents.occurrences())
        {
            std::unordered_set<InstanceId> stays, on_path;
            for (const OccurrenceOf<PinId> &pin : contents.path())
                if (const PinData *data = root.get_pin(pin.id); data && pin.occurrence == occurrence)
                    on_path.insert(data->instance);
            // The path starts at a buffer's output, or ends at one's input.
            if (!contents.path().empty())
                for (const bool start : {true, false})
                    if (const OccurrenceOf<PinId> &end = start ? contents.path().front() : contents.path().back(); root.get_pin(end.id) && end.occurrence == occurrence)
                        if (const InstanceId cell = root.get_pin(end.id)->instance; const auto buffer = buffer_of(root, logic, cell))
                            if (end.id == (start ? buffer->output : buffer->input))
                                stays.insert(cell);
            for (const std::set<InstanceId> &group : contents.groups(occurrence))
                stays.insert(group.begin(), group.end());
            std::set<InstanceId> cells;
            for (const InstanceId cell : contents.instances(occurrence))
                if (root.get_instance(cell) && !stays.contains(cell))
                    cells.insert(cell);
            std::vector<std::set<InstanceId>> groups;
            // A chain is on the path or off it, so that the path's ends stay
            // the ends of a chain.
            std::set<InstanceId> path_cells;
            for (const InstanceId cell : cells)
                if (on_path.contains(cell))
                    path_cells.insert(cell);
            std::erase_if(cells, [&](const InstanceId cell) { return path_cells.contains(cell); });
            if (options.buffers)
                for (const std::set<InstanceId> *each : {&path_cells, &cells})
                    collapse_buffers(root, logic, *each, groups);
            if (options.registers)
                collapse_registers(root, logic, options.split, cells, groups);
            contents.group_all(occurrence, std::move(groups));
        }
    }
}
