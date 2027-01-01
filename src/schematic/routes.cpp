#include "routes.hpp"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace le::schematic
{
    namespace
    {
        std::size_t common_depth(const Occurrence &a, const Occurrence &b)
        {
            return static_cast<std::size_t>(std::ranges::mismatch(a.path, b.path).in1 - a.path.begin());
        }

        // `net` and those that `assign`s join to it, in its Schematic.
        std::vector<NetId> joined_nets(const Root &root, NetId net)
        {
            std::vector<NetId> joined;
            const auto add = [&](NetId other)
            {
                if (root.get_net(other) && std::ranges::find(joined, other) == joined.end())
                    joined.push_back(other);
            };
            add(net);
            for (std::size_t i = 0; i < joined.size(); ++i)
            {
                add(root.get_net(joined[i])->joined_to);
                for (const NetId other : root.get_net_joined_nets(joined[i]))
                    add(other);
            }
            return joined;
        }

        // One way of a net up out of the blocks it is in: their pins it leaves
        // by, innermost first, and the Net it is then on.
        struct Way
        {
            std::vector<OccurrenceOf<PinId>> pins;
            NetId net;
        };

        // The ways from `net` up to the occurrence `depth` Instances down. A
        // block with several Ports on it gives several.
        std::vector<Way> ways_up(const Root &root, NetId net, const Occurrence &from, std::size_t depth)
        {
            std::vector<Way> ways{{{}, net}};
            for (Occurrence at = from; at.path.size() > depth;)
            {
                const InstanceId block = at.path.back();
                at.path.pop_back();
                std::vector<Way> next;
                for (const Way &way : ways)
                    for (const NetId each : joined_nets(root, way.net))
                        for (const PortId port : net_ports(root, each))
                            for (const PinId pin : root.get_instance_pins(block))
                                if (root.get_pin(pin)->name == root.get_port(port)->name)
                                {
                                    next.push_back({way.pins, root.get_pin(pin)->net});
                                    next.back().pins.push_back({pin, at});
                                }
                ways = std::move(next);
            }
            return ways;
        }

        // The pins of the blocks between two points on one net; none when no
        // way leads from one to the other.
        std::vector<OccurrenceOf<PinId>> pins_between(const Root &root, NetId from, const Occurrence &from_at, NetId to, const Occurrence &to_at)
        {
            const std::size_t depth = common_depth(from_at, to_at);
            const std::vector<Way> in = ways_up(root, to, to_at, depth);
            for (Way &out : ways_up(root, from, from_at, depth))
            {
                const std::vector<NetId> meets = joined_nets(root, out.net);
                for (const Way &way : in)
                    if (std::ranges::find(meets, way.net) != meets.end())
                    {
                        out.pins.insert(out.pins.end(), way.pins.rbegin(), way.pins.rend());
                        return std::move(out.pins);
                    }
            }
            return {};
        }

        // Shows a cell, and takes it out of its group to be seen.
        void show_alone(Contents &contents, const OccurrenceOf<InstanceId> &cell)
        {
            contents.add(cell);
            contents.group(cell.occurrence, {cell.id});
        }

        bool is_output(SignalDirection direction) { return direction == SignalDirection::OUTPUT || direction == SignalDirection::OUTPUT_TRISTATE; }
        bool is_supply(SignalUse use) { return use == SignalUse::POWER || use == SignalUse::GROUND; }
    }

    void show_path(const Root &root, Contents &contents, std::span<const PathPoint> points)
    {
        std::vector<OccurrenceOf<PinId>> path;
        Occurrence before; // where the last point is; a Port is at the top
        NetId before_net;
        for (std::size_t i = 0; i < points.size(); ++i)
        {
            Occurrence here;
            NetId net;
            const auto *pin = std::get_if<OccurrenceOf<PinId>>(&points[i]);
            if (pin)
            {
                const PinData *data = root.get_pin(pin->id);
                if (!data)
                    continue;
                show_alone(contents, {data->instance, pin->occurrence});
                here = pin->occurrence;
                net = data->net;
            }
            else
            {
                const PortId port = std::get<PortId>(points[i]);
                if (!root.get_port(port))
                    continue;
                contents.add(port);
                net = port_net(root, port);
            }
            if (here != before)
            {
                const std::vector<OccurrenceOf<PinId>> between = pins_between(root, before_net, before, net, here);
                path.insert(path.end(), between.begin(), between.end());
            }
            if (pin)
                path.push_back(*pin);
            before = std::move(here);
            before_net = net;
        }
        contents.set_path(std::move(path));
    }

    void show_net(const Root &root, Contents &contents, const OccurrenceOf<NetId> &net, std::size_t group_over)
    {
        std::map<DesignId, std::set<InstanceId>> cells;
        std::size_t count = 0;
        for (const NetId each : joined_nets(root, net.id))
        {
            for (const PinId pin : root.get_net_pins(each))
                if (const PinData *data = root.get_pin(pin))
                    if (const InstanceData *instance = root.get_instance(data->instance))
                        count += cells[instance->reference_design].insert(data->instance).second;
            if (net.occurrence.empty())
                for (const PortId port : net_ports(root, each))
                    contents.add(port);
        }
        for (auto &[design, of_design] : cells)
        {
            if (count > group_over)
                std::erase_if(of_design, [&](InstanceId cell) { return contents.shows({cell, net.occurrence}); });
            for (const InstanceId cell : of_design)
                show_alone(contents, {cell, net.occurrence});
            if (count > group_over)
                contents.group(net.occurrence, std::move(of_design));
        }
    }

    void show_clock(const Root &root, const FlatConnectivity &connectivity, Contents &contents, std::span<const FlatConnectivity::Index> nets,
                    const ClockOptions &options)
    {
        using Index = FlatConnectivity::Index;
        const auto drives = [](const FlatConnectivity::Pin &pin) { return is_output(pin.direction); };
        const auto passes_on = [&](const FlatConnectivity::Leaf &leaf)
        {
            if (options.through.contains(leaf.design))
                return true;
            int inputs = 0;
            for (const FlatConnectivity::Pin &pin : connectivity.pins().subspan(leaf.first_pin, leaf.pin_count))
                inputs += !pin.removed && !drives(pin) && !is_supply(pin.use);
            return inputs == 1;
        };

        std::vector<Index> next;
        std::set<Index> reached;
        for (const Index net : nets)
            if (net != FlatConnectivity::none && reached.insert(net).second)
            {
                next.push_back(net);
                for (const Index at : connectivity.net_pins(net))
                    if (const FlatConnectivity::Pin &pin = connectivity.pins()[at]; drives(pin))
                        show_alone(contents, connectivity.leaf_occurrence(pin.leaf));
            }
        // The cells at the ends of one net in one occurrence, by Design.
        std::map<std::tuple<Index, Occurrence, DesignId>, std::set<InstanceId>> ends;
        for (std::size_t i = 0; i < next.size(); ++i)
        {
            for (const Index port : connectivity.net_ports(next[i]))
                contents.add(connectivity.ports()[port].port);
            for (const Index at : connectivity.net_pins(next[i]))
            {
                const FlatConnectivity::Pin &pin = connectivity.pins()[at];
                if (drives(pin) || is_supply(pin.use))
                    continue;
                const FlatConnectivity::Leaf &leaf = connectivity.leaves()[pin.leaf];
                const OccurrenceOf<InstanceId> cell = connectivity.leaf_occurrence(pin.leaf);
                show_alone(contents, cell);
                bool passed = false;
                if (passes_on(leaf))
                    for (const FlatConnectivity::Pin &out : connectivity.pins().subspan(leaf.first_pin, leaf.pin_count))
                        if (!out.removed && drives(out) && out.net != FlatConnectivity::none)
                        {
                            passed = true;
                            if (reached.insert(out.net).second)
                                next.push_back(out.net);
                        }
                if (!passed)
                    ends[{next[i], cell.occurrence, leaf.design}].insert(cell.id);
            }
        }
        if (options.group)
            for (auto &[key, cells] : ends)
                contents.group(std::get<Occurrence>(key), std::move(cells));
    }
}
