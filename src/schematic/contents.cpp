#include "contents.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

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
        leave_groups(instance.occurrence, {instance.id});
        // Occurrences that start alike are next to each other.
        const Occurrence block = within(instance);
        for (auto it = instances_.lower_bound(block); it != instances_.end() && starts_with(it->first, block);)
            it = instances_.erase(it);
        for (auto it = opened_.lower_bound(block); it != opened_.end() && starts_with(*it, block);)
            it = opened_.erase(it);
        for (auto it = groups_.lower_bound(block); it != groups_.end() && starts_with(it->first, block);)
            it = groups_.erase(it);
    }

    void Contents::leave_groups(const Occurrence &occurrence, const std::set<InstanceId> &instances)
    {
        const auto it = groups_.find(occurrence);
        if (it == groups_.end())
            return;
        for (std::set<InstanceId> &group : it->second)
            std::erase_if(group, [&](InstanceId member) { return instances.contains(member); });
        std::erase_if(it->second, [](const std::set<InstanceId> &group) { return group.size() < 2; });
        if (it->second.empty())
            groups_.erase(it);
    }

    void Contents::group(const Occurrence &occurrence, std::set<InstanceId> members)
    {
        std::vector<std::set<InstanceId>> one;
        one.push_back(std::move(members));
        group_all(occurrence, std::move(one));
    }

    void Contents::group_all(const Occurrence &occurrence, std::vector<std::set<InstanceId>> groups)
    {
        std::set<InstanceId> all;
        for (const std::set<InstanceId> &group : groups)
            all.insert(group.begin(), group.end());
        leave_groups(occurrence, all);
        std::erase_if(groups, [](const std::set<InstanceId> &group) { return group.size() < 2; });
        if (groups.empty())
            return;
        std::vector<std::set<InstanceId>> &to = groups_[occurrence];
        std::ranges::move(groups, std::back_inserter(to));
    }

    void Contents::ungroup(const OccurrenceOf<InstanceId> &member)
    {
        for (const std::set<InstanceId> &group : groups(member.occurrence))
            if (group.contains(member.id))
                return leave_groups(member.occurrence, std::set<InstanceId>(group));
    }

    const std::vector<std::set<InstanceId>> &Contents::groups(const Occurrence &occurrence) const
    {
        static const std::vector<std::set<InstanceId>> none;
        const auto it = groups_.find(occurrence);
        return it == groups_.end() ? none : it->second;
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

    std::size_t Contents::size() const
    {
        std::size_t count = ports_.size();
        for (const Occurrence &occurrence : occurrences())
            count += instances(occurrence).size();
        return count;
    }

    std::vector<Occurrence> Contents::occurrences() const
    {
        std::vector<Occurrence> found;
        for (const auto &[occurrence, shown] : instances_)
            if (!shown.empty() && shows({*shown.begin(), occurrence}))
                found.push_back(occurrence);
        return found;
    }

    const std::set<InstanceId> &Contents::instances(const Occurrence &occurrence) const
    {
        static const std::set<InstanceId> none;
        const auto it = instances_.find(occurrence);
        return it == instances_.end() ? none : it->second;
    }
}
