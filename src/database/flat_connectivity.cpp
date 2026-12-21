#include "flat_connectivity.hpp"

#include "hierarchical_resolver.hpp"

#include <algorithm>
#include <format>
#include <numeric>
#include <unordered_set>

namespace le
{
    namespace
    {
        bool is_supply(SignalUse use) { return use == SignalUse::POWER || use == SignalUse::GROUND; }
    }

    class FlatConnectivityBuilder
    {
    public:
        using Index = FlatConnectivity::Index;
        static constexpr Index none = FlatConnectivity::none;

        FlatConnectivityBuilder(const Root &root, DesignId top, const ConnectivityOptions &options)
            : root_(root), top_(top), leaf_designs_(options.leaf_designs.begin(), options.leaf_designs.end())
        {
        }

        std::expected<std::shared_ptr<const FlatConnectivity>, std::string> build()
        {
            const DesignData *top = root_.get_design(top_);
            if (!top)
                return std::unexpected("no such Design");
            const SchematicId top_schematic = root_.get_design_schematic(top_);
            if (!top_schematic.valid())
                return std::unexpected(std::format("Design {} has no Schematic", top->name));
            out_ = std::make_shared<FlatConnectivity>();
            out_->top_ = top_;
            out_->hiers_.push_back({.parent = none, .design = top_, .schematic = top_schematic});
            if (auto walked = walk(); !walked)
                return std::unexpected(walked.error());
            join();
            make_nets();
            place();
            return out_;
        }

    private:
        // Each hierarchical occurrence's Instances, in breadth-first order so
        // a lower Hier index is never deeper.
        std::expected<void, std::string> walk()
        {
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
            {
                const FlatConnectivity::Hier parent = out_->hiers_[hier];
                for (InstanceId instance_id : root_.get_schematic_instances(parent.schematic))
                {
                    const InstanceData *instance = root_.get_instance(instance_id);
                    if (!instance)
                        continue;
                    const SchematicId child = walked_into(instance->reference_design);
                    if (child.valid())
                    {
                        for (Index ancestor = hier; ancestor != none; ancestor = out_->hiers_[ancestor].parent)
                            if (out_->hiers_[ancestor].design == instance->reference_design)
                                return std::unexpected(std::format("Design {} is instantiated inside itself",
                                                                   root_.get_design(instance->reference_design)->name));
                        out_->hier_children_.emplace(FlatConnectivity::key(hier, instance_id.index), Index(out_->hiers_.size()));
                        out_->hiers_.push_back({.parent = hier,
                                                .instance = instance_id,
                                                .design = instance->reference_design,
                                                .schematic = child,
                                                .depth = parent.depth + 1});
                        continue;
                    }
                    const Index leaf = Index(out_->leaves_.size());
                    out_->leaf_children_.emplace(FlatConnectivity::key(hier, instance_id.index), leaf);
                    const auto &pins = root_.get_instance_pins(instance_id);
                    out_->leaves_.push_back({.hier = hier,
                                             .instance = instance_id,
                                             .design = instance->reference_design,
                                             .first_pin = Index(out_->pins_.size()),
                                             .pin_count = Index(pins.size())});
                    for (Index offset = 0; offset < pins.size(); ++offset)
                    {
                        out_->pins_.push_back(leaf_pin(leaf, pins[offset], instance->reference_design));
                        out_->pin_positions_.try_emplace(pins[offset].index, FlatConnectivity::PinPosition{instance_id.index, offset});
                    }
                }
            }
            return {};
        }

        // The Schematic an Instance of `design` is walked into; invalid for a leaf.
        SchematicId walked_into(DesignId design) const
        {
            if (!design.valid() || leaf_designs_.contains(design))
                return {};
            const SchematicId schematic = root_.get_design_schematic(design);
            if (!schematic.valid() || root_.get_schematic_instances(schematic).empty())
                return {};
            return schematic;
        }

        FlatConnectivity::Pin leaf_pin(Index leaf, PinId pin_id, DesignId design) const
        {
            FlatConnectivity::Pin pin{.leaf = leaf, .pin = pin_id};
            const PinData *data = root_.get_pin(pin_id);
            if (!data)
                return pin;
            std::optional<SignalDirection> direction = data->direction;
            std::optional<SignalUse> use;
            if (design.valid())
            {
                if (const AbstractId abstract = root_.get_design_abstract(design); abstract.valid())
                    if (const TerminalData *terminal = root_.get_terminal(root_.get_terminal_by_name(abstract, data->name)))
                    {
                        if (!direction)
                            direction = terminal->direction;
                        use = terminal->use;
                    }
                if (const SchematicId schematic = root_.get_design_schematic(design); schematic.valid() && (!direction || !use))
                    if (const PortData *port = root_.get_port(root_.get_port_by_name(schematic, data->name)))
                    {
                        if (!direction)
                            direction = port->direction;
                        if (!use)
                            use = port->use;
                    }
            }
            pin.direction = direction.value_or(SignalDirection::NONE);
            pin.use = use.value_or(SignalUse::SIGNAL);
            return pin;
        }

        // A union-find slot per (hierarchical occurrence, Net): base_[hier]
        // plus the Net's position in its Schematic.
        void join()
        {
            base_.reserve(out_->hiers_.size() + 1);
            Index slots = 0;
            for (const FlatConnectivity::Hier &hier : out_->hiers_)
            {
                base_.push_back(slots);
                slots += Index(root_.get_schematic_nets(hier.schematic).size());
            }
            parent_.resize(slots);
            std::iota(parent_.begin(), parent_.end(), Index(0));

            // A hierarchical Instance's Pins join their nets to its Design's
            // same-named Ports' nets.
            for (Index hier = 1; hier < out_->hiers_.size(); ++hier)
            {
                const FlatConnectivity::Hier &child = out_->hiers_[hier];
                for (PinId pin_id : root_.get_instance_pins(child.instance))
                {
                    const PinData *pin = root_.get_pin(pin_id);
                    if (!pin)
                        continue;
                    const Index outer = slot(child.parent, pin->net);
                    const Index inner = slot(hier, port_net(child.schematic, root_.get_port_by_name(child.schematic, pin->name)));
                    if (outer != none && inner != none)
                        unite(outer, inner);
                }
            }
        }

        // A Port's net: its own, else the same-named Net (Verilog gives every
        // port an implicit net of its name).
        NetId port_net(SchematicId schematic, PortId port_id) const
        {
            const PortData *port = root_.get_port(port_id);
            if (!port)
                return {};
            if (root_.get_net(port->net))
                return port->net;
            return root_.get_net_by_name(schematic, port->name);
        }

        // The slot of `net` in `hier`; none for an unset Net or one of another Schematic.
        Index slot(Index hier, NetId net) const
        {
            const NetData *data = root_.get_net(net);
            if (!data || data->schematic != out_->hiers_[hier].schematic)
                return none;
            const auto &positions = net_positions(data->schematic);
            const auto it = positions.find(net.index);
            return it == positions.end() ? none : base_[hier] + it->second;
        }

        const std::unordered_map<std::uint32_t, Index> &net_positions(SchematicId schematic) const
        {
            auto [it, inserted] = positions_.try_emplace(schematic.index);
            if (inserted)
            {
                const auto &nets = root_.get_schematic_nets(schematic);
                it->second.reserve(nets.size());
                for (Index at = 0; at < nets.size(); ++at)
                    it->second.emplace(nets[at].index, at);
            }
            return it->second;
        }

        Index find(Index slot)
        {
            while (parent_[slot] != slot)
            {
                parent_[slot] = parent_[parent_[slot]];
                slot = parent_[slot];
            }
            return slot;
        }

        void unite(Index a, Index b)
        {
            a = find(a);
            b = find(b);
            if (a != b)
                parent_[std::max(a, b)] = std::min(a, b);
        }

        // One merged net per union-find root. Its segments are listed
        // canonical first; signal nets come before supply nets.
        void make_nets()
        {
            const Index slots = Index(parent_.size());
            std::vector<Index> slot_hier(slots);
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
                std::fill(slot_hier.begin() + base_[hier], slot_hier.begin() + (hier + 1 < base_.size() ? base_[hier + 1] : slots), hier);

            // Slots of each root, gathered by counting sort.
            std::vector<Index> root_of(slots);
            std::vector<Index> count(slots + 1, 0);
            for (Index s = 0; s < slots; ++s)
                ++count[(root_of[s] = find(s)) + 1];
            std::vector<Index> roots;
            for (Index s = 0; s < slots; ++s)
                if (root_of[s] == s)
                    roots.push_back(s);
            std::inclusive_scan(count.begin(), count.end(), count.begin());
            std::vector<Index> members(slots);
            {
                std::vector<Index> next(count.begin(), count.end() - 1);
                for (Index s = 0; s < slots; ++s)
                    members[next[root_of[s]]++] = s;
            }

            const auto segment_of = [&](Index s) {
                const FlatConnectivity::Hier &hier = out_->hiers_[slot_hier[s]];
                return FlatConnectivity::Segment{.hier = slot_hier[s], .net = root_.get_schematic_nets(hier.schematic)[s - base_[slot_hier[s]]]};
            };
            const auto net_name = [&](const FlatConnectivity::Segment &segment) -> const std::string & {
                return root_.get_net(segment.net)->name;
            };

            // Which root's nets are supplies, from Net.use; ports and leaf
            // pins add to it below.
            std::vector<char> supply(slots, 0);
            for (Index s = 0; s < slots; ++s)
                if (const NetData *net = root_.get_net(segment_of(s).net); net && net->use && is_supply(*net->use))
                    supply[root_of[s]] = 1;
            for (const FlatConnectivity::Pin &pin : out_->pins_)
                if (is_supply(pin.use))
                    if (const Index s = pin_slot(pin); s != none)
                        supply[root_of[s]] = 1;
            for (PortId port_id : root_.get_schematic_ports(out_->hiers_[0].schematic))
                if (const PortData *port = root_.get_port(port_id); port && port->use && is_supply(*port->use))
                    if (const Index s = slot(0, port_net(out_->hiers_[0].schematic, port_id)); s != none)
                        supply[root_of[s]] = 1;

            std::stable_partition(roots.begin(), roots.end(), [&](Index r) { return !supply[r]; });
            out_->supply_net_begin_ = Index(std::find_if(roots.begin(), roots.end(), [&](Index r) { return supply[r]; }) - roots.begin());

            std::vector<Index> net_of_root(slots, none);
            out_->nets_.reserve(roots.size());
            out_->segment_offsets_.reserve(roots.size() + 1);
            out_->segments_.reserve(slots);
            for (Index r : roots)
            {
                const Index net = Index(out_->nets_.size());
                net_of_root[r] = net;
                const std::span<const Index> slots_of(members.data() + count[r], count[r + 1] - count[r]);
                // The highest segment (fewest Instances above it), the first
                // by Net name among several in one Schematic.
                Index best = slots_of.front();
                for (Index s : slots_of)
                {
                    const Index a = slot_hier[s], b = slot_hier[best];
                    if (out_->hiers_[a].depth < out_->hiers_[b].depth ||
                        (a == b && net_name(segment_of(s)) < net_name(segment_of(best))))
                        best = s;
                }
                out_->nets_.push_back({.canonical = segment_of(best), .supply = supply[r] != 0});
                out_->segment_offsets_.push_back(Index(out_->segments_.size()));
                out_->segments_.push_back(segment_of(best));
                for (Index s : slots_of)
                    if (s != best)
                        out_->segments_.push_back(segment_of(s));
                for (Index s : slots_of)
                    out_->segment_nets_.emplace(FlatConnectivity::key(slot_hier[s], segment_of(s).net.index), net);
            }
            out_->segment_offsets_.push_back(Index(out_->segments_.size()));

            for (FlatConnectivity::Pin &pin : out_->pins_)
                if (const Index s = pin_slot(pin); s != none)
                    pin.net = net_of_root[root_of[s]];
            for (PortId port_id : root_.get_schematic_ports(out_->hiers_[0].schematic))
            {
                const PortData *port = root_.get_port(port_id);
                if (!port)
                    continue;
                const Index s = slot(0, port_net(out_->hiers_[0].schematic, port_id));
                out_->port_indices_.emplace(port_id.index, Index(out_->ports_.size()));
                out_->ports_.push_back({.port = port_id,
                                        .direction = port->direction,
                                        .use = port->use.value_or(SignalUse::SIGNAL),
                                        .net = s == none ? none : net_of_root[root_of[s]]});
            }

            group(out_->pins_, out_->net_pins_, out_->net_pin_offsets_);
            group(out_->ports_, out_->net_ports_, out_->net_port_offsets_);
        }

        Index pin_slot(const FlatConnectivity::Pin &pin) const
        {
            const PinData *data = root_.get_pin(pin.pin);
            return data ? slot(out_->leaves_[pin.leaf].hier, data->net) : none;
        }

        // Indices of `items` by their net, as one array and per-net offsets.
        template <typename T>
        void group(const std::vector<T> &items, std::vector<Index> &grouped, std::vector<Index> &offsets) const
        {
            offsets.assign(out_->nets_.size() + 1, 0);
            for (const T &item : items)
                if (item.net != none)
                    ++offsets[item.net + 1];
            std::inclusive_scan(offsets.begin(), offsets.end(), offsets.begin());
            grouped.resize(offsets.back());
            std::vector<Index> next(offsets.begin(), offsets.end() - 1);
            for (Index at = 0; at < items.size(); ++at)
                if (items[at].net != none)
                    grouped[next[items[at].net]++] = at;
        }

        // The leaf each Placement of the top Design's Layout places: its name
        // is the path of Instances, as DEF names a flattened component, else
        // its own Instance at the top.
        void place()
        {
            const LayoutId layout = root_.get_design_layout(top_);
            if (!layout.valid())
                return;
            for (PlacementId placement_id : root_.get_layout_placements(layout))
            {
                const PlacementData *placement = root_.get_placement(placement_id);
                if (!placement || placement->physical_only)
                    continue;
                Index leaf = leaf_by_path(hierarchy::split_path(placement->name));
                if (leaf == none && placement->instance.valid())
                    leaf = out_->leaf(OccurrenceOf<InstanceId>{.id = placement->instance});
                if (leaf == none || out_->leaves_[leaf].placement.valid())
                    continue;
                out_->leaves_[leaf].placement = placement_id;
                out_->placement_leaves_.emplace(placement_id.index, leaf);
            }
        }

        Index leaf_by_path(const std::vector<std::string> &segments) const
        {
            if (segments.empty())
                return none;
            Index hier = 0;
            for (std::size_t at = 0; at + 1 < segments.size(); ++at)
            {
                const InstanceId instance = root_.get_instance_by_name(out_->hiers_[hier].schematic, segments[at]);
                const auto it = out_->hier_children_.find(FlatConnectivity::key(hier, instance.index));
                if (!instance.valid() || it == out_->hier_children_.end())
                    return none;
                hier = it->second;
            }
            const InstanceId instance = root_.get_instance_by_name(out_->hiers_[hier].schematic, segments.back());
            const auto it = out_->leaf_children_.find(FlatConnectivity::key(hier, instance.index));
            return instance.valid() && it != out_->leaf_children_.end() ? it->second : none;
        }

        const Root &root_;
        DesignId top_;
        std::unordered_set<DesignId> leaf_designs_;
        std::shared_ptr<FlatConnectivity> out_;
        std::vector<Index> base_;
        std::vector<Index> parent_;
        mutable std::unordered_map<std::uint32_t, std::unordered_map<std::uint32_t, Index>> positions_;
    };

    std::expected<std::shared_ptr<const FlatConnectivity>, std::string> FlatConnectivity::build(const Root &root, DesignId top,
                                                                                                 const ConnectivityOptions &options)
    {
        return FlatConnectivityBuilder(root, top, options).build();
    }

    FlatConnectivity::Index FlatConnectivity::hier(const Occurrence &occurrence) const
    {
        Index hier = 0;
        for (InstanceId instance : occurrence.path)
        {
            const auto it = hier_children_.find(key(hier, instance.index));
            if (it == hier_children_.end() || hiers_[it->second].instance != instance)
                return none;
            hier = it->second;
        }
        return hier;
    }

    FlatConnectivity::Index FlatConnectivity::leaf(const OccurrenceOf<InstanceId> &instance) const
    {
        const Index parent = hier(instance.occurrence);
        if (parent == none)
            return none;
        const auto it = leaf_children_.find(key(parent, instance.id.index));
        return it == leaf_children_.end() || leaves_[it->second].instance != instance.id ? none : it->second;
    }

    FlatConnectivity::Index FlatConnectivity::pin(const OccurrenceOf<PinId> &pin) const
    {
        // The occurrence names the Pin's Schematic, which its Instance is in.
        const Index parent = hier(pin.occurrence);
        const auto position = pin_positions_.find(pin.id.index);
        if (parent == none || position == pin_positions_.end())
            return none;
        const auto it = leaf_children_.find(key(parent, position->second.instance));
        if (it == leaf_children_.end())
            return none;
        const Leaf &leaf = leaves_[it->second];
        if (position->second.offset >= leaf.pin_count || pins_[leaf.first_pin + position->second.offset].pin != pin.id)
            return none;
        return leaf.first_pin + position->second.offset;
    }

    FlatConnectivity::Index FlatConnectivity::net(const OccurrenceOf<NetId> &net) const
    {
        const Index parent = hier(net.occurrence);
        if (parent == none)
            return none;
        const auto it = segment_nets_.find(key(parent, net.id.index));
        if (it == segment_nets_.end())
            return none;
        const std::span<const Segment> all = segments(it->second);
        return std::ranges::find(all, Segment{.hier = parent, .net = net.id}) == all.end() ? none : it->second;
    }

    FlatConnectivity::Index FlatConnectivity::port(PortId port) const
    {
        const auto it = port_indices_.find(port.index);
        return it == port_indices_.end() || ports_[it->second].port != port ? none : it->second;
    }

    FlatConnectivity::Index FlatConnectivity::placement_leaf(PlacementId placement) const
    {
        const auto it = placement_leaves_.find(placement.index);
        return it == placement_leaves_.end() || leaves_[it->second].placement != placement ? none : it->second;
    }

    Occurrence FlatConnectivity::path(Index hier) const
    {
        Occurrence occurrence;
        for (; hier != 0 && hier != none; hier = hiers_[hier].parent)
            occurrence.path.push_back(hiers_[hier].instance);
        std::reverse(occurrence.path.begin(), occurrence.path.end());
        return occurrence;
    }

    OccurrenceOf<InstanceId> FlatConnectivity::leaf_occurrence(Index leaf) const
    {
        return {.id = leaves_[leaf].instance, .occurrence = path(leaves_[leaf].hier)};
    }

    OccurrenceOf<PinId> FlatConnectivity::pin_occurrence(Index pin) const
    {
        return {.id = pins_[pin].pin, .occurrence = path(leaves_[pins_[pin].leaf].hier)};
    }

    OccurrenceOf<NetId> FlatConnectivity::segment_occurrence(const Segment &segment) const
    {
        return {.id = segment.net, .occurrence = path(segment.hier)};
    }
}
