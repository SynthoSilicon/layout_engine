#pragma once
// The net endpoint index and the lines drawn from it, apart from
// flightlines.hpp's geometry: every file that includes the session handle
// includes this one, and Boost.Geometry is slow to compile.
#include "../database/database.hpp"
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace le
{
    /// @brief One flightline - a straight
    /// dbu-space segment between two connected pins.
    struct Flightline
    {
        Point from;
        Point to;
    };

    /// @brief Every placed endpoint of every net in one Layout - built once
    /// per Root mutation (not per selection change), since it walks the
    /// whole Layout. Connectivity comes from `link`: a Placement's own
    /// `instance` Pins (Pin.net), plus top-level PhysicalPorts (PhysicalPort.net).
    /// Neither Pin.net nor PhysicalPort.net has a reverse index in Root,
    /// hence this one.
    class NetEndpointIndex
    {
    public:
        struct Endpoint
        {
            PlacementId placement; // valid for a placed instance pin...
            PinId pin;             // ...naming which of its pins
            PhysicalPortId port;   // valid instead for a top-level pin
        };

        NetEndpointIndex() = default;
        NetEndpointIndex(const Root &root, LayoutId layout_id)
        {
            for (const PlacementId placement_id : root.get_layout_placements(layout_id))
            {
                const PlacementData *placement = root.get_placement(placement_id);
                if (!placement || !placement->instance.valid() || !placement->location)
                    continue;
                for (const PinId pin_id : root.get_instance_pins(placement->instance))
                    if (const PinData *pin = root.get_pin(pin_id); pin && pin->net.valid())
                        by_net_[pin->net].push_back(Endpoint{.placement = placement_id, .pin = pin_id, .port = {}});
            }
            for (const PhysicalPortId port_id : root.get_layout_physical_ports(layout_id))
                if (const PhysicalPortData *port = root.get_physical_port(port_id); port && port->net.valid())
                    by_net_[port->net].push_back(Endpoint{.placement = {}, .pin = {}, .port = port_id});
        }

        std::span<const Endpoint> endpoints(NetId net) const
        {
            const auto it = by_net_.find(net);
            return it == by_net_.end() ? std::span<const Endpoint>{} : std::span<const Endpoint>(it->second);
        }

    private:
        std::unordered_map<NetId, std::vector<Endpoint>> by_net_;
    };
}
