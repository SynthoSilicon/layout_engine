#include "routes.hpp"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace le::schematic
{
    namespace
    {
        // The pins of the blocks a net leaves on its way from `net` up to the
        // occurrence `depth` Instances down, innermost first. Ends early at a
        // block that the net doesn't leave.
        std::vector<OccurrenceOf<PinId>> pins_above(const Root &root, OccurrenceOf<NetId> net, std::size_t depth)
        {
            std::vector<OccurrenceOf<PinId>> pins;
            while (net.occurrence.path.size() > depth)
            {
                const InstanceId block = net.occurrence.path.back();
                net.occurrence.path.pop_back();
                PinId found;
                // The Nets that `assign`s join to it have its Ports too.
                std::vector<NetId> joined{net.id};
                for (std::size_t i = 0; i < joined.size() && !found.valid(); ++i)
                {
                    const NetData *data = root.get_net(joined[i]);
                    if (!data)
                        continue;
                    for (const PortId port : net_ports(root, joined[i]))
                        for (const PinId pin : root.get_instance_pins(block))
                            if (!found.valid() && root.get_pin(pin)->name == root.get_port(port)->name)
                                found = pin;
                    std::vector<NetId> others = root.get_net_joined_nets(joined[i]);
                    others.push_back(data->joined_to);
                    for (const NetId other : others)
                        if (std::ranges::find(joined, other) == joined.end())
                            joined.push_back(other);
                }
                if (!found.valid())
                    break;
                pins.push_back({found, net.occurrence});
                net.id = root.get_pin(found)->net;
            }
            return pins;
        }

        std::size_t common_depth(const Occurrence &a, const Occurrence &b)
        {
            return static_cast<std::size_t>(std::ranges::mismatch(a.path, b.path).in1 - a.path.begin());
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
                contents.add(OccurrenceOf<InstanceId>{data->instance, pin->occurrence});
                contents.group(pin->occurrence, {data->instance}); // alone: out of its group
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
            if (i > 0 && here != before)
            {
                const std::size_t depth = common_depth(before, here);
                const std::vector<OccurrenceOf<PinId>> out = pins_above(root, {before_net, before}, depth);
                const std::vector<OccurrenceOf<PinId>> in = pins_above(root, {net, here}, depth);
                path.insert(path.end(), out.begin(), out.end());
                path.insert(path.end(), in.rbegin(), in.rend());
            }
            if (pin)
                path.push_back(*pin);
            before = std::move(here);
            before_net = net;
        }
        contents.set_path(std::move(path));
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
                        contents.add(connectivity.leaf_occurrence(pin.leaf));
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
                contents.add(cell);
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
