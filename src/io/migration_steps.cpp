#include "migration_steps.hpp"

#include <string>
#include <unordered_map>
#include <unordered_set>

namespace le::persistence::migration_steps
{
    void copy_route_is_special_to_wiring(StepData &data)
    {
        const std::vector<uint8_t> special = data.dropped_bools("Route", "is_special");
        auto is_special = [&](RouteId route) { return route.valid() && route.index < special.size() && special[route.index] != 0; };
        Root &root = data.root;
        root.for_each_wire_id([&](WireId id) {
            WireData *wire = root.get_wire(id);
            wire->is_special = is_special(wire->route);
        });
        root.for_each_shape_id([&](ShapeId id) {
            ShapeData *shape = root.get_shape(id);
            shape->is_special = is_special(shape->route());
        });
    }

    void rename_duplicate_pins(StepData &data)
    {
        Root &root = data.root;
        // Rows in stored order: the first Pin of a name keeps it.
        std::unordered_map<InstanceId, std::unordered_set<std::string>> names;
        std::vector<PinId> repeated;
        root.for_each_pin_id([&](PinId id) {
            const PinData *pin = root.get_pin(id);
            if (!names[pin->instance].insert(pin->name).second)
                repeated.push_back(id);
        });
        for (const PinId id : repeated)
        {
            PinData *pin = root.get_pin(id);
            std::unordered_set<std::string> &taken = names[pin->instance];
            for (int n = 2;; ++n)
            {
                std::string name = pin->name + "$dup" + std::to_string(n);
                if (taken.insert(name).second)
                {
                    pin->name = std::move(name);
                    break;
                }
            }
        }
    }
}
