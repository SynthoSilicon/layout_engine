#include "collapse.hpp"

#include "bit_names.hpp"
#include "flat_connectivity.hpp"
#include "routes.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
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

        // Nets that are joined are one signal: the lowest stands for them.
        class Signals
        {
        public:
            explicit Signals(const Root &root) : root_(root) {}

            NetId of(NetId net)
            {
                if (!root_.get_net(net))
                    return {};
                const auto [it, added] = signals_.emplace(net, net);
                if (added)
                    it->second = std::ranges::min(joined_nets(root_, net));
                return it->second;
            }

        private:
            const Root &root_;
            std::unordered_map<NetId, NetId> signals_;
        };

        // Buffers and inverters by the signals they are between. One that isn't
        // connected on both sides isn't there.
        struct BufferNets
        {
            struct Cell
            {
                Buffer buffer;
                NetId from, to;
            };
            std::map<InstanceId, Cell> cells;
            std::map<NetId, std::vector<InstanceId>> fed_by, driven_by;

            BufferNets(const Root &root, const CellLogicLibrary &logic, Signals &signals, const auto &of)
            {
                for (const InstanceId cell : of)
                    if (const auto buffer = buffer_of(root, logic, cell))
                        if (const Cell each{*buffer, signals.of(root.get_pin(buffer->input)->net), signals.of(root.get_pin(buffer->output)->net)}; each.from.valid() && each.to.valid())
                        {
                            cells.emplace(cell, each);
                            fed_by[each.from].push_back(cell);
                            driven_by[each.to].push_back(cell);
                        }
            }
        };

        // What buffers lead to from some signals, level by level.
        struct Reached
        {
            struct At
            {
                std::size_t level = 0;
                bool inverted = false;
            };
            std::map<NetId, At> signals;
            std::vector<NetId> order; // but for those it starts at
            std::set<InstanceId> cells;
        };

        // Nothing when a signal is reached in two ways that differ: a loop, or
        // drivers that aren't side by side.
        std::optional<Reached> reach(const BufferNets &nets, const std::vector<NetId> &from)
        {
            Reached reached;
            std::vector<NetId> next = from;
            for (const NetId signal : from)
                reached.signals.emplace(signal, Reached::At{});
            for (std::size_t i = 0; i < next.size(); ++i)
            {
                const auto fed = nets.fed_by.find(next[i]);
                if (fed == nets.fed_by.end())
                    continue;
                const Reached::At at = reached.signals.at(next[i]);
                for (const InstanceId id : fed->second)
                {
                    const BufferNets::Cell &cell = nets.cells.at(id);
                    reached.cells.insert(id);
                    const Reached::At out{at.level + 1, at.inverted != cell.buffer.inverts};
                    const auto [it, added] = reached.signals.emplace(cell.to, out);
                    if (added)
                    {
                        next.push_back(cell.to);
                        reached.order.push_back(cell.to);
                    }
                    else if (it->second.level != out.level || it->second.inverted != out.inverted)
                        return std::nullopt;
                }
            }
            return reached;
        }

        // Whether anything but `cells` is on a signal.
        bool leads_out(const Root &root, NetId signal, const std::set<InstanceId> &cells)
        {
            return std::ranges::any_of(joined_nets(root, signal), [&](NetId net)
                                       {
                                           return !net_ports(root, net).empty() ||
                                                  std::ranges::any_of(root.get_net_pins(net), [&](PinId pin)
                                                                      { return root.get_pin(pin) && !cells.contains(root.get_pin(pin)->instance); });
                                       });
        }

        // Groups of buffers, each an even number of inverters deep or only
        // inverters beside each other, and the registers they clock, of those
        // in `takes`.
        class TreeCollapser
        {
        public:
            TreeCollapser(const Root &root, const CellLogicLibrary &logic, const std::set<InstanceId> &buffers, const std::set<InstanceId> &takes, std::vector<std::set<InstanceId>> &groups)
                : root_(root), logic_(logic), signals_(root), nets_(root, logic, signals_, buffers), takes_(takes), groups_(groups)
            {
            }

            void collapse()
            {
                // From each signal that no buffer drives; a ring has none.
                std::vector<std::vector<NetId>> starts;
                for (const auto &[signal, cells] : nets_.fed_by)
                    if (!nets_.driven_by.contains(signal))
                        starts.push_back({signal});
                while (!starts.empty())
                {
                    const std::vector<NetId> from = std::move(starts.back());
                    starts.pop_back();
                    collapse_from(from, starts);
                }
            }

        private:
            // What is before the inverters `out`, and those, apart when they are
            // on the signals it starts at.
            struct Cut
            {
                std::set<InstanceId> before, at_start, after;
            };
            Cut cut(const std::vector<NetId> &from, const std::set<InstanceId> &out) const
            {
                Cut parts;
                const std::set<NetId> start(from.begin(), from.end());
                std::vector<NetId> next = from;
                std::set<NetId> seen = start;
                for (std::size_t i = 0; i < next.size(); ++i)
                    if (const auto fed = nets_.fed_by.find(next[i]); fed != nets_.fed_by.end())
                        for (const InstanceId cell : fed->second)
                        {
                            if (out.contains(cell))
                            {
                                (start.contains(next[i]) ? parts.at_start : parts.after).insert(cell);
                                continue;
                            }
                            parts.before.insert(cell);
                            if (const NetId to = nets_.cells.at(cell).to; seen.insert(to).second)
                                next.push_back(to);
                        }
                return parts;
            }

            void collapse_from(const std::vector<NetId> &from, std::vector<std::vector<NetId>> &starts)
            {
                const std::optional<Reached> reached = reach(nets_, from);
                if (!reached || reached->cells.empty())
                    return;
                std::vector<NetId> inverted;
                bool any_even = false;
                for (const NetId signal : reached->order)
                    if (leads_out(root_, signal, reached->cells))
                    {
                        if (reached->signals.at(signal).inverted)
                            inverted.push_back(signal);
                        else
                            any_even = true;
                    }
                if (inverted.empty())
                    return add(reached->cells);

                // The last inverter before each signal that is inverted.
                std::set<InstanceId> last;
                std::set<NetId> seen(inverted.begin(), inverted.end());
                for (std::size_t i = 0; i < inverted.size(); ++i)
                    if (const auto drivers = nets_.driven_by.find(inverted[i]); drivers != nets_.driven_by.end())
                        for (const InstanceId id : drivers->second)
                            if (const BufferNets::Cell &cell = nets_.cells.at(id); cell.buffer.inverts)
                                last.insert(id);
                            else if (seen.insert(cell.from).second)
                                inverted.push_back(cell.from);
                Cut parts = cut(from, last);
                if (!any_even)
                {
                    // All are, so the first inverter of each branch does as well.
                    std::set<InstanceId> first;
                    for (const InstanceId id : reached->cells)
                        if (const BufferNets::Cell &cell = nets_.cells.at(id); cell.buffer.inverts && !reached->signals.at(cell.from).inverted && is_first(*reached, cell))
                            first.insert(id);
                    Cut other = cut(from, first);
                    const std::size_t after = reached->cells.size() - first.size() - other.before.size();
                    if (std::pair(first.size(), parts.before.size()) < std::pair(last.size(), after))
                        parts = std::move(other);
                }
                add(parts.before);
                for (const std::set<InstanceId> *inverters : {&parts.at_start, &parts.after})
                {
                    if (inverters->empty())
                        continue;
                    add(*inverters);
                    std::set<NetId> to;
                    for (const InstanceId cell : *inverters)
                        to.insert(nets_.cells.at(cell).to);
                    starts.emplace_back(to.begin(), to.end());
                }
            }

            bool is_first(const Reached &reached, const BufferNets::Cell &cell) const
            {
                for (NetId at = cell.from; reached.signals.at(at).level > 0;)
                {
                    const BufferNets::Cell &driver = nets_.cells.at(nets_.driven_by.at(at).front());
                    if (driver.buffer.inverts)
                        return false;
                    at = driver.from;
                }
                return true;
            }

            void add(const std::set<InstanceId> &cells)
            {
                // Two trees may drive one signal, whose buffers are the first's.
                if (cells.empty() || std::ranges::any_of(cells, [&](InstanceId cell) { return done_.contains(cell); }))
                    return;
                done_.insert(cells.begin(), cells.end());
                groups_.push_back(cells); // one alone leaves the group it was in
                if (cells.size() < 2)
                    return;
                std::set<NetId> to;
                for (const InstanceId cell : cells)
                    to.insert(nets_.cells.at(cell).to);
                // Registers and, as they are only there for their load, buffers
                // that drive nothing.
                std::map<DesignId, std::set<InstanceId>> loads;
                for (const NetId signal : to)
                    for (const NetId net : joined_nets(root_, signal))
                        for (const PinId pin : root_.get_net_pins(net))
                            if (const PinData *data = root_.get_pin(pin); data && takes_.contains(data->instance) && is_end(*data) && done_.insert(data->instance).second)
                                loads[root_.get_instance(data->instance)->reference_design].insert(data->instance);
                for (auto &[design, of_design] : loads)
                    groups_.push_back(std::move(of_design));
            }

            bool is_end(const PinData &pin) const
            {
                const CellLogic *does = logic_of(root_, logic_, pin.instance);
                if (!does)
                    return false;
                if (does->kind == CellLogic::Kind::FLOP || does->kind == CellLogic::Kind::LATCH)
                    return pin.name == does->clock;
                const auto buffer = buffer_of(root_, logic_, pin.instance);
                return buffer && !root_.get_net(root_.get_pin(buffer->output)->net);
            }

            const Root &root_;
            const CellLogicLibrary &logic_;
            Signals signals_;
            BufferNets nets_;
            const std::set<InstanceId> &takes_;
            std::set<InstanceId> done_;
            std::vector<std::set<InstanceId>> &groups_;
        };

        void collapse_registers(const Root &root, const CellLogicLibrary &logic, const RegisterSplit &split, const std::set<InstanceId> &cells,
                                std::vector<std::set<InstanceId>> &groups)
        {
            // By name, kind, and the net of each pin that keeps bits apart.
            using Controls = std::map<std::string, NetId>;
            Signals signals(root);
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
                        controls.emplace(data.name, signals.of(data.net));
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

    std::optional<BufferTree> buffer_tree(const Root &root, const CellLogicLibrary &logic, const std::vector<InstanceId> &cells)
    {
        // Most groups are registers.
        if (!std::ranges::all_of(cells, [&](InstanceId cell) { return buffer_of(root, logic, cell).has_value(); }))
            return std::nullopt;
        Signals signals(root);
        const BufferNets nets(root, logic, signals, cells);
        if (cells.empty() || nets.cells.size() != cells.size())
            return std::nullopt;
        BufferTree tree{.only_inverters = true};
        std::vector<NetId> from;
        for (const auto &[id, cell] : nets.cells)
        {
            tree.only_inverters &= cell.buffer.inverts;
            if (nets.driven_by.contains(cell.from))
                continue;
            tree.inputs.push_back(cell.buffer.input);
            from.push_back(cell.from);
        }
        std::ranges::sort(from);
        from.erase(std::ranges::unique(from).begin(), from.end());
        const std::optional<Reached> reached = reach(nets, from);
        if (!reached || reached->cells.size() != cells.size())
            return std::nullopt;
        std::set<bool> inverted;
        for (const NetId signal : reached->order)
        {
            if (!leads_out(root, signal, reached->cells))
                continue;
            const Reached::At &at = reached->signals.at(signal);
            tree.fewest_levels = tree.outputs.empty() ? at.level : std::min(tree.fewest_levels, at.level);
            tree.most_levels = std::max(tree.most_levels, at.level);
            tree.outputs.push_back(nets.cells.at(nets.driven_by.at(signal).front()).buffer.output);
            inverted.insert(at.inverted);
        }
        if (inverted.size() > 1)
            return std::nullopt;
        tree.inverts = inverted.contains(true);
        if (tree.outputs.empty())
            for (const NetId signal : reached->order)
                if (const std::size_t level = reached->signals.at(signal).level; !nets.fed_by.contains(signal))
                {
                    tree.fewest_levels = tree.fewest_levels == 0 ? level : std::min(tree.fewest_levels, level);
                    tree.most_levels = std::max(tree.most_levels, level);
                }
        return tree;
    }

    void keep_trees(const Root &root, const CellLogicLibrary &logic, const Contents &before, Contents &contents)
    {
        for (const Occurrence &occurrence : before.occurrences())
        {
            const std::vector<std::set<InstanceId>> &groups = before.groups(occurrence);
            const std::vector<std::set<InstanceId>> &now = contents.groups(occurrence);
            if (std::ranges::any_of(groups, [&](const std::set<InstanceId> &group)
                                    {
                                        const std::vector<InstanceId> cells(group.begin(), group.end());
                                        return std::ranges::find(now, group) == now.end() && !buffer_chain(root, logic, cells) && buffer_tree(root, logic, cells);
                                    }))
                contents.group_all(occurrence, groups);
        }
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
            std::set<InstanceId> off_path; // in a group or not
            for (const InstanceId cell : contents.instances(occurrence))
                if (root.get_instance(cell) && !stays.contains(cell) && !on_path.contains(cell))
                    off_path.insert(cell);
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
            {
                collapse_buffers(root, logic, path_cells, groups);
                if (!options.trees) // which have the chains too
                    collapse_buffers(root, logic, cells, groups);
            }
            if (options.registers)
                collapse_registers(root, logic, options.split, cells, groups);
            if (options.trees)
            {
                std::set<InstanceId> loads = off_path;
                for (const std::set<InstanceId> &group : groups)
                    for (const InstanceId cell : group)
                        loads.erase(cell);
                TreeCollapser(root, logic, off_path, loads, groups).collapse();
            }
            contents.group_all(occurrence, std::move(groups));
        }
    }
}
