#include "contents.hpp"

#include <algorithm>

namespace le::schematic
{
    namespace
    {
        bool starts_with(const Occurrence &occurrence, const Occurrence &prefix)
        {
            return occurrence.path.size() >= prefix.path.size() && std::equal(prefix.path.begin(), prefix.path.end(), occurrence.path.begin());
        }
    }

    SchematicId inside(const Root &root, InstanceId instance)
    {
        const InstanceData *data = root.get_instance(instance);
        if (!data || !root.get_design(data->reference_design))
            return {};
        const SchematicId schematic = root.get_design_schematic(data->reference_design);
        return root.get_schematic(schematic) && !root.get_schematic_instances(schematic).empty() ? schematic : SchematicId{};
    }

    Occurrence Contents::within(const OccurrenceOf<InstanceId> &block)
    {
        Occurrence occurrence = block.occurrence;
        occurrence.path.push_back(block.id);
        return occurrence;
    }

    void Contents::add(const OccurrenceOf<InstanceId> &instance)
    {
        instances_[instance.occurrence].insert(instance.id);
        Occurrence at = instance.occurrence;
        while (!at.empty())
        {
            opened_.insert(at);
            const InstanceId block = at.path.back();
            at.path.pop_back();
            instances_[at].insert(block);
        }
    }

    void Contents::add_all(const Root &root)
    {
        if (!root.get_schematic(top_))
            return;
        for (const InstanceId instance : root.get_schematic_instances(top_))
            add({instance, {}});
        for (const PortId port : root.get_schematic_ports(top_))
            add(port);
    }

    void Contents::remove(const OccurrenceOf<InstanceId> &instance)
    {
        if (const auto it = instances_.find(instance.occurrence); it != instances_.end())
        {
            it->second.erase(instance.id);
            if (it->second.empty())
                instances_.erase(it);
        }
        // Occurrences that start alike are next to each other.
        const Occurrence block = within(instance);
        for (auto it = instances_.lower_bound(block); it != instances_.end() && starts_with(it->first, block);)
            it = instances_.erase(it);
        for (auto it = opened_.lower_bound(block); it != opened_.end() && starts_with(*it, block);)
            it = opened_.erase(it);
    }

    bool Contents::open(const Root &root, const OccurrenceOf<InstanceId> &block)
    {
        const SchematicId schematic = inside(root, block.id);
        if (!schematic.valid())
            return false;
        add(block);
        const Occurrence occurrence = within(block);
        opened_.insert(occurrence);
        if (instances(occurrence).empty())
        {
            const auto &all = root.get_schematic_instances(schematic);
            instances_[occurrence].insert(all.begin(), all.end());
        }
        return true;
    }

    bool Contents::shows(const OccurrenceOf<InstanceId> &instance) const
    {
        // Something inside a closed block is remembered, not shown.
        for (Occurrence at = instance.occurrence; !at.empty(); at.path.pop_back())
            if (!opened_.contains(at))
                return false;
        return instances(instance.occurrence).contains(instance.id);
    }

    const std::set<InstanceId> &Contents::instances(const Occurrence &occurrence) const
    {
        static const std::set<InstanceId> none;
        const auto it = instances_.find(occurrence);
        return it == instances_.end() ? none : it->second;
    }
}
