#include "flat_connectivity.hpp"

#include <algorithm>
#include <format>
#include <numeric>
#include <unordered_set>

namespace le
{
    namespace
    {
        bool is_supply(SignalUse use) { return use == SignalUse::POWER || use == SignalUse::GROUND; }

        FlatConnectivity::Pin make_leaf_pin(const Root &root_, FlatConnectivity::Index leaf, PinId pin_id, DesignId design)
        {
            FlatConnectivity::Pin pin{.leaf = leaf, .pin = pin_id};
            const PinData *data = root_.get_pin(pin_id);
            if (!data)
                return pin;
            // A cell has no Schematic: its LEF Terminals say what its pins
            // are. FlatConnectivityPatcher follows everything read here.
            const TerminalData *terminal = nullptr;
            const PortData *port = nullptr;
            if (design.valid())
            {
                if (const AbstractId abstract = root_.get_design_abstract(design); abstract.valid())
                    terminal = root_.get_terminal(root_.get_terminal_by_name(abstract, data->name));
                if (const SchematicId schematic = root_.get_design_schematic(design); schematic.valid())
                    port = root_.get_port(root_.get_port_by_name(schematic, data->name));
            }
            pin.direction = data->direction ? *data->direction
                            : terminal      ? terminal->direction
                            : port          ? port->direction
                                            : SignalDirection::NONE;
            pin.use = terminal ? terminal->use.value_or(SignalUse::SIGNAL) : port ? port->use.value_or(SignalUse::SIGNAL) : SignalUse::SIGNAL;
            return pin;
        }

        // The Schematic an Instance of `design` is walked into; invalid for a leaf.
        SchematicId walked_into(const Root &root, DesignId design, std::span<const DesignId> leaf_designs)
        {
            if (!design.valid() || std::ranges::binary_search(leaf_designs, design))
                return {};
            const SchematicId schematic = root.get_design_schematic(design);
            if (!schematic.valid() || root.get_schematic_instances(schematic).empty())
                return {};
            return schematic;
        }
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

        std::expected<std::shared_ptr<FlatConnectivity>, std::string> build()
        {
            const DesignData *top = root_.get_design(top_);
            if (!top)
                return std::unexpected("no such Design");
            const SchematicId top_schematic = root_.get_design_schematic(top_);
            if (!top_schematic.valid())
                return std::unexpected(std::format("Design {} has no Schematic", top->name));
            out_ = std::make_shared<FlatConnectivity>();
            out_->top_ = top_;
            out_->leaf_designs_.assign(leaf_designs_.begin(), leaf_designs_.end());
            std::ranges::sort(out_->leaf_designs_);
            out_->hiers_.push_back({.parent = none, .design = top_, .schematic = top_schematic});
            if (auto walked = walk(); !walked)
                return std::unexpected(walked.error());
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
            {
                const auto [it, inserted] = out_->schematic_hiers_.try_emplace(out_->hiers_[hier].schematic, hier);
                if (!inserted)
                    it->second = FlatConnectivity::kMany;
            }
            join();
            make_nets();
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
                    ++out_->design_leaves_[instance->reference_design];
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

        SchematicId walked_into(DesignId design) const { return le::walked_into(root_, design, out_->leaf_designs_); }

        FlatConnectivity::Pin leaf_pin(Index leaf, PinId pin_id, DesignId design) const { return make_leaf_pin(root_, leaf, pin_id, design); }

        // A union-find slot per (hierarchical occurrence, Net): base_[hier]
        // plus the Net's position in its Schematic.
        void join()
        {
            base_.reserve(out_->hiers_.size() + 1);
            Index slots = 0;
            std::unordered_set<SchematicId> positioned;
            for (const FlatConnectivity::Hier &hier : out_->hiers_)
            {
                const auto &nets = root_.get_schematic_nets(hier.schematic);
                base_.push_back(slots);
                slots += Index(nets.size());
                if (positioned.insert(hier.schematic).second)
                    for (Index at = 0; at < nets.size(); ++at)
                    {
                        if (nets[at].index >= positions_.size())
                            positions_.resize(nets[at].index + 1, none);
                        positions_[nets[at].index] = at;
                    }
            }
            parent_.resize(slots);
            std::iota(parent_.begin(), parent_.end(), Index(0));

            // Nets one Schematic says are one signal.
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
                for (const NetId net : root_.get_schematic_nets(out_->hiers_[hier].schematic))
                    if (const NetData *data = root_.get_net(net); data && data->joined_to.valid())
                        if (const Index other = slot(hier, data->joined_to); other != none)
                            unite(slot(hier, net), other);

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

        bool on_port(NetId net) const
        {
            if (!root_.get_net_ports(net).empty())
                return true;
            const NetData *data = root_.get_net(net);
            return port_net(data->schematic, root_.get_port_by_name(data->schematic, data->name)) == net;
        }

        // The slot of `net` in `hier`; none for an unset Net or one of another Schematic.
        Index slot(Index hier, NetId net) const
        {
            const NetData *data = root_.get_net(net);
            if (!data || data->schematic != out_->hiers_[hier].schematic)
                return none;
            return net.index < positions_.size() && positions_[net.index] != none ? base_[hier] + positions_[net.index] : none;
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
        // canonical first.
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
            // Of two segments in one Schematic, whether `a` names their net:
            // a Port's Net does before one that isn't, then the first by name.
            const auto names_before = [&](const FlatConnectivity::Segment &a, const FlatConnectivity::Segment &b) {
                const bool a_port = on_port(a.net), b_port = on_port(b.net);
                return a_port != b_port ? a_port : root_.get_net(a.net)->name < root_.get_net(b.net)->name;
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

            std::vector<Index> net_of_root(slots, none);
            out_->nets_.reserve(roots.size());
            out_->segment_offsets_.reserve(roots.size() + 1);
            out_->segments_.reserve(slots);
            out_->segment_nets_.reserve(slots);
            for (Index r : roots)
            {
                const Index net = Index(out_->nets_.size());
                net_of_root[r] = net;
                const std::span<const Index> slots_of(members.data() + count[r], count[r + 1] - count[r]);
                // The highest segment (fewest Instances above it), then
                // names_before() among several in one Schematic.
                Index best = slots_of.front();
                for (Index s : slots_of)
                {
                    const Index a = slot_hier[s], b = slot_hier[best];
                    if (out_->hiers_[a].depth < out_->hiers_[b].depth ||
                        (a == b && names_before(segment_of(s), segment_of(best))))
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

            out_->net_pins_.resize(out_->nets_.size());
            out_->pin_net_slots_.assign(out_->pins_.size(), none);
            for (Index pin = 0; pin < out_->pins_.size(); ++pin)
                if (const Index net = out_->pins_[pin].net; net != none)
                {
                    out_->pin_net_slots_[pin] = Index(out_->net_pins_[net].size());
                    out_->net_pins_[net].push_back(pin);
                }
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

        const Root &root_;
        DesignId top_;
        std::unordered_set<DesignId> leaf_designs_;
        std::shared_ptr<FlatConnectivity> out_;
        std::vector<Index> base_;
        std::vector<Index> parent_;
        // A Net's position in its Schematic, by Net index (one Schematic
        // per Net, whichever occurrence).
        std::vector<Index> positions_;
    };

    // Applies change-log entries to a FlatConnectivity: first the Nets
    // they name, then each touched leaf's Instance as a whole, so the order
    // of entries (an Instance before or after its Pins) doesn't matter.
    class FlatConnectivityPatcher
    {
    public:
        using Index = FlatConnectivity::Index;
        static constexpr Index none = FlatConnectivity::none;

        FlatConnectivityPatcher(const Root &root, FlatConnectivity &out) : root_(root), out_(out), version_(out.version_ + 1) {}

        bool apply(const ChangeLog &log, std::uint64_t since)
        {
            if (!log.covers(since))
                return false;
            bool ok = true;
            log.for_each_since(since, [&](const ChangeLogEntry &entry) { ok = ok && note(entry); });
            if (!ok || !resolve_pins())
                return false;
            // Deleted ones first: a new object may reuse a deleted one's
            // slot, and so its (occurrence, index) key.
            for (const bool alive : {false, true})
            {
                for (const auto &[net, hier] : nets_)
                    if ((root_.get_net(net) != nullptr) == alive && !patch_net(net, hier))
                        return false;
            }
            for (const bool alive : {false, true})
            {
                for (const auto &[instance, hier] : instances_)
                    if ((root_.get_instance(instance) != nullptr) == alive && !patch_leaf(instance, hier))
                        return false;
            }
            refresh_cells();
            for (Index net : supply_dirty_)
                recompute_supply(net);
            if (changed_)
            {
                out_.version_ = version_;
                trim();
            }
            return true;
        }

    private:
        // The hierarchical occurrence walking `schematic`: none when none
        // does, FlatConnectivity::kMany when several do.
        Index hier_of(SchematicId schematic) const
        {
            const auto it = out_.schematic_hiers_.find(schematic);
            return it == out_.schematic_hiers_.end() ? none : it->second;
        }

        bool is_leaf_design(DesignId design) const
        {
            const auto it = out_.design_leaves_.find(design);
            return it != out_.design_leaves_.end() && it->second > 0;
        }

        // A Schematic no occurrence walks still matters when it is a leaf
        // Design's: its Ports give pin directions, and an Instance added
        // to it makes its Design hierarchical.
        bool is_leaf_designs(SchematicId schematic) const
        {
            const SchematicData *data = root_.get_schematic(schematic);
            return data && is_leaf_design(data->design);
        }

        static SchematicId parent_schematic(const ChangeLogEntry &entry)
        {
            return entry.parent.klass == ChangeKlass::Schematic ? SchematicId{entry.parent.index, entry.parent.generation} : SchematicId{};
        }

        // Collects what an entry touches; false when it can't be patched.
        bool note(const ChangeLogEntry &entry)
        {
            if (entry.op == ChangeOp::BULK)
                return false;
            switch (entry.klass)
            {
            case ChangeKlass::Schematic: {
                const SchematicId id{entry.index, entry.generation};
                if (hier_of(id) != none)
                    return false;
                const DesignId design = entry.parent.klass == ChangeKlass::Design ? DesignId{entry.parent.index, entry.parent.generation} : DesignId{};
                return !is_leaf_design(design);
            }
            case ChangeKlass::Port: {
                const SchematicId schematic = parent_schematic(entry);
                return hier_of(schematic) == none && !is_leaf_designs(schematic);
            }
            case ChangeKlass::Net: {
                const Index hier = hier_of(parent_schematic(entry));
                if (hier == FlatConnectivity::kMany)
                    return false;
                if (hier != none)
                    nets_.try_emplace(NetId{entry.index, entry.generation}, hier);
                return true;
            }
            case ChangeKlass::Instance: {
                const SchematicId schematic = parent_schematic(entry);
                const Index hier = hier_of(schematic);
                if (hier == FlatConnectivity::kMany)
                    return false;
                if (hier == none)
                    return !is_leaf_designs(schematic);
                // Moved between two walked Schematics.
                const auto [it, inserted] = instances_.try_emplace(InstanceId{entry.index, entry.generation}, hier);
                return inserted || it->second == hier;
            }
            case ChangeKlass::Pin:
                if (entry.parent.klass == ChangeKlass::Instance)
                    pin_instances_.insert(InstanceId{entry.parent.index, entry.parent.generation});
                return true;
            // A move to another parent logs an entry for each.
            case ChangeKlass::Abstract:
                if (entry.parent.klass == ChangeKlass::Design)
                    cells_.insert(DesignId{entry.parent.index, entry.parent.generation});
                return true;
            case ChangeKlass::Terminal:
                // An Abstract already gone has an entry of its own.
                if (entry.parent.klass == ChangeKlass::Abstract)
                    if (const AbstractData *abstract = root_.get_abstract(AbstractId{entry.parent.index, entry.parent.generation}))
                        cells_.insert(abstract->design);
                return true;
            default:
                return true;
            }
        }

        // A changed Pin touches its Instance. One already gone was deleted
        // with it (and so is in instances_) or before this update.
        bool resolve_pins()
        {
            for (InstanceId instance : pin_instances_)
            {
                if (instances_.contains(instance))
                    continue;
                const InstanceData *data = root_.get_instance(instance);
                if (!data)
                    continue;
                const Index hier = hier_of(data->schematic);
                if (hier == FlatConnectivity::kMany)
                    return false;
                if (hier != none)
                    instances_.emplace(instance, hier);
            }
            return true;
        }

        // A Port of `schematic` with no Net of its own takes the Net named
        // like it, so naming a Net so joins them.
        bool implicit_port(SchematicId schematic, const std::string &name) const
        {
            const PortData *port = root_.get_port(root_.get_port_by_name(schematic, name));
            return port && !root_.get_net(port->net);
        }

        // Whether a Net is one signal with another, by either's joined_to.
        bool joined(NetId id, const NetData &data) const
        {
            return root_.get_net(data.joined_to) || !root_.get_net_joined_nets(id).empty();
        }

        bool patch_net(NetId id, Index hier)
        {
            const SchematicId schematic = out_.hiers_[hier].schematic;
            const NetData *data = root_.get_net(id);
            const bool alive = data && data->schematic == schematic;
            const std::uint64_t key = FlatConnectivity::key(hier, id.index);
            const auto it = out_.segment_nets_.find(key);
            if (it != out_.segment_nets_.end() && out_.nets_[it->second].canonical.net == id)
            {
                const Index net = it->second;
                // Joined to others through hierarchy, or to a top Port.
                if (out_.segments(net).size() != 1 || !out_.net_ports(net).empty())
                    return false;
                if (!alive)
                {
                    for (const Index pin : std::vector<Index>(out_.net_pins_[net]))
                        disconnect(pin);
                    out_.nets_[net].removed = true;
                    out_.segment_nets_.erase(it);
                    record(FlatConnectivity::kNetChange, net);
                    return true;
                }
                if (implicit_port(schematic, data->name) || joined(id, *data))
                    return false;
                supply_dirty_.insert(net);
                record(FlatConnectivity::kNetChange, net);
                return true;
            }
            // One of a merged net's other segments.
            if (it != out_.segment_nets_.end() &&
                std::ranges::find(out_.segments(it->second), FlatConnectivity::Segment{.hier = hier, .net = id}) != out_.segments(it->second).end())
                return false;
            if (!alive)
                return true;
            // Deleting a Net leaves the Ports, Pins and Nets on it naming it,
            // so one restored by undo is joined to them again.
            if (implicit_port(schematic, data->name) || joined(id, *data) || !root_.get_net_ports(id).empty())
                return false;
            for (const PinId pin : root_.get_net_pins(id))
            {
                const PinData *pin_data = root_.get_pin(pin);
                const InstanceData *instance = pin_data ? root_.get_instance(pin_data->instance) : nullptr;
                if (instance && instance->schematic == schematic)
                    instances_.try_emplace(pin_data->instance, hier);
            }
            const Index net = Index(out_.nets_.size());
            const FlatConnectivity::Segment segment{.hier = hier, .net = id};
            out_.nets_.push_back({.canonical = segment, .supply = data->use && is_supply(*data->use)});
            out_.segments_.push_back(segment);
            out_.segment_offsets_.push_back(Index(out_.segments_.size()));
            out_.net_port_offsets_.push_back(out_.net_port_offsets_.back());
            out_.net_pins_.emplace_back();
            out_.segment_nets_.insert_or_assign(key, net);
            record(FlatConnectivity::kNetChange, net);
            return true;
        }

        bool patch_leaf(InstanceId id, Index hier)
        {
            const SchematicId schematic = out_.hiers_[hier].schematic;
            const InstanceData *data = root_.get_instance(id);
            const bool alive = data && data->schematic == schematic;
            const std::uint64_t key = FlatConnectivity::key(hier, id.index);
            if (const auto child = out_.hier_children_.find(key); child != out_.hier_children_.end() && out_.hiers_[child->second].instance == id)
                return false;
            const auto it = out_.leaf_children_.find(key);
            const Index existing = it != out_.leaf_children_.end() && out_.leaves_[it->second].instance == id ? it->second : none;
            if (!alive)
            {
                if (existing != none && !out_.leaves_[existing].removed)
                {
                    remove_pins(existing);
                    count_leaf(out_.leaves_[existing].design, -1);
                    out_.leaves_[existing].removed = true;
                    record(FlatConnectivity::kLeafChange, existing);
                }
                // A walked Schematic left with no Instances is a leaf now.
                return hier == 0 || !root_.get_schematic_instances(schematic).empty();
            }
            if (walked_into(root_, data->reference_design, out_.leaf_designs_).valid())
                return false;

            const auto &pins = root_.get_instance_pins(id);
            if (existing == none)
            {
                const Index leaf = Index(out_.leaves_.size());
                out_.leaves_.push_back({.hier = hier, .instance = id, .design = data->reference_design});
                out_.leaf_children_.insert_or_assign(key, leaf);
                count_leaf(data->reference_design, 1);
                record(FlatConnectivity::kLeafChange, leaf);
                add_pins(leaf, pins);
                return true;
            }
            FlatConnectivity::Leaf &leaf = out_.leaves_[existing];
            const bool was_removed = leaf.removed;
            if (was_removed || leaf.design != data->reference_design)
            {
                if (!was_removed)
                    count_leaf(leaf.design, -1);
                count_leaf(data->reference_design, 1);
                leaf.design = data->reference_design;
                leaf.removed = false;
                record(FlatConnectivity::kLeafChange, existing);
            }
            const bool same_pins = !was_removed && pins.size() == leaf.pin_count &&
                                   std::ranges::equal(pins, std::span(out_.pins_).subspan(leaf.first_pin, leaf.pin_count),
                                                      [](PinId pin, const FlatConnectivity::Pin &have) { return pin == have.pin; });
            if (same_pins)
            {
                for (Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
                    refresh_pin(pin);
                return true;
            }
            // Its pins move to new slots together, keeping a leaf's pins
            // contiguous.
            remove_pins(existing);
            add_pins(existing, pins);
            return true;
        }

        // The pins of every leaf of a Design whose Abstract or Terminals
        // changed, in one pass over the leaves.
        void refresh_cells()
        {
            std::erase_if(cells_, [&](DesignId design) { return !is_leaf_design(design); });
            if (cells_.empty())
                return;
            for (const FlatConnectivity::Leaf &leaf : out_.leaves_)
                if (!leaf.removed && cells_.contains(leaf.design))
                    for (Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
                        refresh_pin(pin);
        }

        void count_leaf(DesignId design, int delta)
        {
            Index &count = out_.design_leaves_[design];
            count = Index(int(count) + delta);
        }

        void add_pins(Index leaf, const std::vector<PinId> &pins)
        {
            const Index first = Index(out_.pins_.size());
            out_.leaves_[leaf].first_pin = first;
            out_.leaves_[leaf].pin_count = Index(pins.size());
            const InstanceId instance = out_.leaves_[leaf].instance;
            for (Index offset = 0; offset < pins.size(); ++offset)
            {
                out_.pins_.push_back(make_leaf_pin(root_, leaf, pins[offset], out_.leaves_[leaf].design));
                out_.pin_net_slots_.push_back(none);
                out_.pin_positions_.insert_or_assign(pins[offset].index, FlatConnectivity::PinPosition{instance.index, offset});
                connect(first + offset, net_of(first + offset));
                record(FlatConnectivity::kPinChange, first + offset);
            }
        }

        void remove_pins(Index leaf)
        {
            const FlatConnectivity::Leaf &data = out_.leaves_[leaf];
            for (Index pin = data.first_pin; pin < data.first_pin + data.pin_count; ++pin)
                if (!out_.pins_[pin].removed)
                {
                    disconnect(pin);
                    out_.pins_[pin].removed = true;
                    record(FlatConnectivity::kPinChange, pin);
                }
        }

        // Its direction, use and net, from Root.
        void refresh_pin(Index pin)
        {
            FlatConnectivity::Pin &have = out_.pins_[pin];
            const FlatConnectivity::Pin fresh = make_leaf_pin(root_, have.leaf, have.pin, out_.leaves_[have.leaf].design);
            const Index net = net_of(pin);
            if (fresh.direction == have.direction && fresh.use == have.use && net == have.net)
                return;
            disconnect(pin);
            have.direction = fresh.direction;
            have.use = fresh.use;
            connect(pin, net);
            record(FlatConnectivity::kPinChange, pin);
        }

        // The merged net a pin's Net is part of, in its leaf's occurrence.
        Index net_of(Index pin) const
        {
            const PinData *data = root_.get_pin(out_.pins_[pin].pin);
            const Index hier = out_.leaves_[out_.pins_[pin].leaf].hier;
            if (!data)
                return none;
            const NetData *net = root_.get_net(data->net);
            if (!net || net->schematic != out_.hiers_[hier].schematic)
                return none;
            const auto it = out_.segment_nets_.find(FlatConnectivity::key(hier, data->net.index));
            if (it == out_.segment_nets_.end())
                return none;
            const FlatConnectivity::Segment segment{.hier = hier, .net = data->net};
            return out_.nets_[it->second].canonical == segment || std::ranges::find(out_.segments(it->second), segment) != out_.segments(it->second).end()
                       ? it->second
                       : none;
        }

        void connect(Index pin, Index net)
        {
            out_.pins_[pin].net = net;
            if (net == none)
                return;
            out_.pin_net_slots_[pin] = Index(out_.net_pins_[net].size());
            out_.net_pins_[net].push_back(pin);
            if (is_supply(out_.pins_[pin].use))
                supply_dirty_.insert(net);
            record(FlatConnectivity::kNetChange, net);
        }

        // Swap-removes it from its net's pins.
        void disconnect(Index pin)
        {
            const Index net = out_.pins_[pin].net;
            if (net == none)
                return;
            std::vector<Index> &pins = out_.net_pins_[net];
            const Index slot = out_.pin_net_slots_[pin];
            pins[slot] = pins.back();
            out_.pin_net_slots_[pins[slot]] = slot;
            pins.pop_back();
            out_.pin_net_slots_[pin] = none;
            out_.pins_[pin].net = none;
            if (is_supply(out_.pins_[pin].use))
                supply_dirty_.insert(net);
            record(FlatConnectivity::kNetChange, net);
            record(FlatConnectivity::kPinChange, pin);
        }

        void recompute_supply(Index net)
        {
            FlatConnectivity::Net &data = out_.nets_[net];
            if (data.removed)
                return;
            bool supply = false;
            for (const FlatConnectivity::Segment &segment : out_.segments(net))
                if (const NetData *segment_net = root_.get_net(segment.net); segment_net && segment_net->use && is_supply(*segment_net->use))
                    supply = true;
            for (Index port : out_.net_ports(net))
                supply = supply || is_supply(out_.ports_[port].use);
            for (Index pin : out_.net_pins_[net])
                supply = supply || is_supply(out_.pins_[pin].use);
            if (supply != data.supply)
            {
                data.supply = supply;
                record(FlatConnectivity::kNetChange, net);
            }
        }

        void record(std::uint8_t kind, Index index)
        {
            out_.changes_.push_back({.version = version_, .kind = kind, .index = index});
            changed_ = true;
        }

        // Keeps the change history to about the size of the netlist,
        // dropping whole versions from the front.
        void trim()
        {
            std::vector<FlatConnectivity::Change> &changes = out_.changes_;
            const std::size_t limit = std::max<std::size_t>(1u << 16, out_.pins_.size() + out_.leaves_.size() + out_.nets_.size());
            if (changes.size() <= limit)
                return;
            auto cut = changes.begin() + std::ptrdiff_t(changes.size() - limit / 2);
            const std::uint64_t dropped = (cut - 1)->version;
            cut = std::ranges::upper_bound(changes, dropped, {}, &FlatConnectivity::Change::version);
            changes.erase(changes.begin(), cut);
            out_.oldest_version_ = dropped;
        }

        const Root &root_;
        FlatConnectivity &out_;
        std::uint64_t version_;
        bool changed_ = false;
        std::unordered_map<NetId, Index> nets_;
        std::unordered_map<InstanceId, Index> instances_;
        std::unordered_set<InstanceId> pin_instances_;
        std::unordered_set<DesignId> cells_; // whose Abstract or Terminals changed
        std::unordered_set<Index> supply_dirty_;
    };

    bool FlatConnectivity::update(const Root &root, const ChangeLog &log, std::uint64_t since)
    {
        return FlatConnectivityPatcher(root, *this).apply(log, since);
    }

    void FlatConnectivity::succeed(const FlatConnectivity &previous)
    {
        version_ = previous.version_ + 1;
        oldest_version_ = version_;
    }

    FlatConnectivity::Changes FlatConnectivity::changes_since(std::uint64_t version) const
    {
        Changes changes;
        if (version < oldest_version_)
        {
            changes.all = true;
            return changes;
        }
        for (auto it = std::ranges::upper_bound(changes_, version, {}, &Change::version); it != changes_.end(); ++it)
            (it->kind == kNetChange ? changes.nets : it->kind == kLeafChange ? changes.leaves : changes.pins).push_back(it->index);
        for (std::vector<Index> *list : {&changes.nets, &changes.leaves, &changes.pins})
        {
            std::ranges::sort(*list);
            list->erase(std::ranges::unique(*list).begin(), list->end());
        }
        return changes;
    }

    std::expected<std::shared_ptr<FlatConnectivity>, std::string> FlatConnectivity::build(const Root &root, DesignId top,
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
        return it == leaf_children_.end() || leaves_[it->second].instance != instance.id || leaves_[it->second].removed ? none : it->second;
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
        if (position->second.offset >= leaf.pin_count || pins_[leaf.first_pin + position->second.offset].pin != pin.id ||
            pins_[leaf.first_pin + position->second.offset].removed)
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
