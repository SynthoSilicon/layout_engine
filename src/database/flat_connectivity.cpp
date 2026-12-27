#include "flat_connectivity.hpp"

#include <tbb/blocked_range.h>
#include <tbb/enumerable_thread_specific.h>
#include <tbb/parallel_for.h>
#include <tbb/task_arena.h>

#include <algorithm>
#include <format>
#include <numeric>
#include <set>
#include <unordered_set>

namespace le
{
    namespace
    {
        bool is_supply(SignalUse use) { return use == SignalUse::POWER || use == SignalUse::GROUND; }

        // What a leaf's Design says of its pin called `name`. A cell has no
        // Schematic: its LEF Terminals say what its pins are.
        // FlatConnectivityPatcher follows everything read here.
        struct CellPin
        {
            SignalDirection direction = SignalDirection::NONE;
            SignalUse use = SignalUse::SIGNAL;
        };
        CellPin cell_pin(const Root &root, DesignId design, const std::string &name)
        {
            if (!design.valid())
                return {};
            if (const AbstractId abstract = root.get_design_abstract(design); abstract.valid())
                if (const TerminalData *terminal = root.get_terminal(root.get_terminal_by_name(abstract, name)))
                    return {terminal->direction, terminal->use.value_or(SignalUse::SIGNAL)};
            if (const SchematicId schematic = root.get_design_schematic(design); schematic.valid())
                if (const PortData *port = root.get_port(root.get_port_by_name(schematic, name)))
                    return {port->direction, port->use.value_or(SignalUse::SIGNAL)};
            return {};
        }

        FlatConnectivity::Pin make_leaf_pin(const Root &root, FlatConnectivity::Index leaf, PinId pin_id, DesignId design)
        {
            FlatConnectivity::Pin pin{.leaf = leaf, .pin = pin_id};
            if (const PinData *data = root.get_pin(pin_id))
            {
                const CellPin cell = cell_pin(root, design, data->name);
                pin.direction = data->direction.value_or(cell.direction);
                pin.use = cell.use;
            }
            return pin;
        }

        // Calls fn(begin, end) for parts of [0, count), in parallel.
        template <typename Fn>
        void in_parts(FlatConnectivity::Index count, const Fn &fn)
        {
            constexpr FlatConnectivity::Index part = 4096;
            if (count <= part)
                fn(FlatConnectivity::Index(0), count);
            else
                tbb::parallel_for(tbb::blocked_range<FlatConnectivity::Index>(0, count, part), [&](const auto &range) { fn(range.begin(), range.end()); });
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

    NetId port_net(const Root &root, PortId port)
    {
        const PortData *data = root.get_port(port);
        if (!data)
            return {};
        return root.get_net(data->net) ? data->net : root.get_net_by_name(data->schematic, data->name);
    }

    std::vector<PortId> net_ports(const Root &root, NetId net)
    {
        const auto &own = root.get_net_ports(net);
        std::vector<PortId> ports(own.begin(), own.end());
        if (const NetData *data = root.get_net(net))
            if (const PortId named = root.get_port_by_name(data->schematic, data->name); root.get_port(named) && !root.get_net(root.get_port(named)->net))
                ports.push_back(named);
        return ports;
    }

    namespace
    {
        // Steps between the segments of one net.
        class SegmentWalk
        {
        public:
            using Segment = OccurrenceOf<NetId>;

            SegmentWalk(const Root &root, const std::function<bool(DesignId)> &is_leaf) : root_(root), is_leaf_(is_leaf) {}

            // The highest segment that Ports alone lead to. An occurrence's
            // path only gets shorter, so it ends.
            Segment highest(Segment at) const
            {
                for (bool up = true; up;)
                {
                    up = false;
                    for (const PortId port : net_ports(root_, at.id))
                        if (Segment next = above(at, port); next.id.valid())
                        {
                            at = std::move(next);
                            up = true;
                            break;
                        }
                }
                return at;
            }

            void each_next(const Segment &at, const auto &visit) const
            {
                const auto go = [&](Segment next) {
                    if (next.id.valid())
                        visit(std::move(next));
                };
                const NetData &net = *root_.get_net(at.id);
                go({in(net.joined_to, net.schematic), at.occurrence});
                for (const NetId joined : root_.get_net_joined_nets(at.id))
                    go({in(joined, net.schematic), at.occurrence});
                for (const PortId port : net_ports(root_, at.id))
                    go(above(at, port));
                for (const PinId pin : root_.get_net_pins(at.id))
                    go(below(at, pin));
            }

        private:
            // `net`, if it is one of `schematic`: only those are segments there.
            NetId in(NetId net, SchematicId schematic) const
            {
                const NetData *data = root_.get_net(net);
                return data && data->schematic == schematic ? net : NetId{};
            }

            // The Net outside the block, on the Pin that a Port of it is.
            Segment above(const Segment &at, PortId port) const
            {
                if (at.occurrence.path.empty())
                    return {};
                const InstanceId block = at.occurrence.path.back();
                const PinData *pin = root_.get_pin(root_.get_pin_by_name(block, root_.get_port(port)->name));
                if (!pin)
                    return {};
                Segment out{in(pin->net, root_.get_instance(block)->schematic), at.occurrence};
                out.occurrence.path.pop_back();
                return out;
            }

            // The Net inside a block, on the Port that a Pin of the block is.
            Segment below(const Segment &at, PinId id) const
            {
                const PinData *pin = root_.get_pin(id);
                const InstanceData *instance = pin ? root_.get_instance(pin->instance) : nullptr;
                if (!instance || (is_leaf_ && is_leaf_(instance->reference_design)))
                    return {};
                const SchematicId inside = walked_into(root_, instance->reference_design, {});
                if (!inside.valid())
                    return {};
                Segment out{in(port_net(root_, root_.get_port_by_name(inside, pin->name)), inside), at.occurrence};
                out.occurrence.path.push_back(pin->instance);
                return out;
            }

            const Root &root_;
            const std::function<bool(DesignId)> &is_leaf_;
        };
    }

    bool same_net(const Root &root, const OccurrenceOf<NetId> &a, const OccurrenceOf<NetId> &b, const std::function<bool(DesignId)> &is_leaf)
    {
        if (!root.get_net(a.id) || !root.get_net(b.id))
            return false;
        const SegmentWalk walk(root, is_leaf);
        // Nearly always they meet at the highest Net each is part of.
        if (a == b || walk.highest(a) == walk.highest(b))
            return true;
        // Else along joined Nets, or through a block and out again.
        std::set<OccurrenceOf<NetId>> seen{a};
        std::vector<OccurrenceOf<NetId>> work{a};
        while (!work.empty())
        {
            const OccurrenceOf<NetId> at = std::move(work.back());
            work.pop_back();
            if (at == b)
                return true;
            walk.each_next(at, [&](OccurrenceOf<NetId> next) {
                if (seen.insert(next).second)
                    work.push_back(std::move(next));
            });
        }
        return false;
    }

    class FlatConnectivityBuilder
    {
    public:
        using Index = FlatConnectivity::Index;
        static constexpr Index none = FlatConnectivity::none;

        FlatConnectivityBuilder(const Root &root, DesignId top, const ConnectivityOptions &options)
            : root_(root), top_(top), leaf_designs_(options.leaf_designs)
        {
            std::ranges::sort(leaf_designs_);
            leaf_designs_.erase(std::ranges::unique(leaf_designs_).begin(), leaf_designs_.end());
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
            out_->leaf_designs_ = leaf_designs_;
            out_->hiers_.push_back({.parent = none, .design = top_, .schematic = top_schematic});
            if (auto walked = walk(); !walked)
                return std::unexpected(walked.error());
            list_nets();
            join();
            make_nets();
            connect_ports();
            connect_pins();
            return out_;
        }

    private:
        // What Instances of one Design are.
        struct Cell
        {
            DesignId design;
            SchematicId schematic; // walked into; invalid for a leaf
            Index leaves = 0;
        };

        // Each hierarchical occurrence's Instances, in breadth-first order so
        // a lower Hier index is never deeper. connect_pins() fills the pins.
        std::expected<void, std::string> walk()
        {
            FlatConnectivity::PoolMap cell_of_design;
            std::vector<Cell> cells;
            const auto cell_of = [&](DesignId design) -> Cell & {
                // All placeholders' Design is the same invalid one.
                if (!design.valid())
                    return placeholders_;
                Index at = cell_of_design.get(design.index);
                if (at == none || cells[at].design != design)
                {
                    at = Index(cells.size());
                    cell_of_design.set(design.index, at);
                    cells.push_back({.design = design, .schematic = walked_into(root_, design, leaf_designs_)});
                }
                return cells[at];
            };

            // What the walk reads of each Instance, gathered in parallel: most
            // of its time is waiting for them to come from memory.
            struct Read
            {
                DesignId design;
                Index pins = none; // when the Instance is gone
            };
            std::vector<Read> reads;

            Index pin_count = 0;
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
            {
                const FlatConnectivity::Hier parent = out_->hiers_[hier];
                const FlatConnectivity::HierFirst first{.leaf = Index(out_->leaves_.size()), .pin = pin_count};
                out_->hier_first_.push_back(first);
                // Its positions are the same in every occurrence.
                const auto [seen, is_first] = out_->schematic_hiers_.try_emplace(parent.schematic, hier);
                if (!is_first)
                    seen->second = FlatConnectivity::kMany;
                first_of_schematic_.push_back(is_first);
                const auto &instances = root_.get_schematic_instances(parent.schematic);
                if (hier == 0)
                    out_->leaves_.reserve(instances.size());
                reads.assign(instances.size(), {});
                in_parts(Index(instances.size()), [&](Index begin, Index end) {
                    for (Index at = begin; at < end; ++at)
                        if (const InstanceData *instance = root_.get_instance(instances[at]))
                            reads[at] = {instance->reference_design, Index(root_.get_instance_pins(instances[at]).size())};
                });
                for (std::size_t at = 0; at < instances.size(); ++at)
                {
                    const InstanceId instance_id = instances[at];
                    const auto [design, count] = reads[at];
                    if (count == none)
                        continue;
                    Cell &cell = cell_of(design);
                    if (cell.schematic.valid())
                    {
                        for (Index ancestor = hier; ancestor != none; ancestor = out_->hiers_[ancestor].parent)
                            if (out_->hiers_[ancestor].design == design)
                                return std::unexpected(std::format("Design {} is instantiated inside itself", root_.get_design(design)->name));
                        out_->hier_children_.emplace(FlatConnectivity::key(hier, instance_id.index), Index(out_->hiers_.size()));
                        out_->hiers_.push_back({.parent = hier,
                                                .instance = instance_id,
                                                .design = design,
                                                .schematic = cell.schematic,
                                                .depth = parent.depth + 1});
                        continue;
                    }
                    ++cell.leaves;
                    if (is_first)
                        out_->leaf_positions_.set(instance_id.index, Index(out_->leaves_.size()) - first.leaf);
                    out_->leaves_.push_back({.hier = hier,
                                             .instance = instance_id,
                                             .design = design,
                                             .first_pin = pin_count,
                                             .pin_count = count});
                    pin_count += count;
                }
            }
            out_->pins_.resize(pin_count);
            cells.push_back(placeholders_);
            for (const Cell &cell : cells)
                if (cell.leaves)
                    out_->design_leaves_[cell.design] += cell.leaves;
            return {};
        }

        // A slot per (hierarchical occurrence, Net): the occurrence's first,
        // plus the Net's position in its Schematic.
        void list_nets()
        {
            Index slots = 0;
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
            {
                const auto &nets = root_.get_schematic_nets(out_->hiers_[hier].schematic);
                out_->hier_first_[hier].slot = slots;
                if (first_of_schematic_[hier])
                    for (Index at = 0; at < nets.size(); ++at)
                        out_->net_positions_.set(nets[at].index, at);
                slots += Index(nets.size());
            }
            segment_of_.resize(slots);
            Index at = 0;
            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
                for (const NetId net : root_.get_schematic_nets(out_->hiers_[hier].schematic))
                    segment_of_[at++] = {.hier = hier, .net = net};
        }

        // Unites the slots of one signal, and finds those of supply Nets.
        void join()
        {
            const Index slots = Index(segment_of_.size());
            parent_.resize(slots);
            std::iota(parent_.begin(), parent_.end(), Index(0));
            supply_.assign(slots, 0);

            // Nets one Schematic says are one signal.
            tbb::enumerable_thread_specific<std::vector<std::pair<Index, Index>>> joined;
            in_parts(slots, [&](Index begin, Index end) {
                for (Index s = begin; s < end; ++s)
                {
                    const NetData *net = root_.get_net(segment_of_[s].net);
                    if (!net)
                        continue;
                    supply_[s] = net->use && is_supply(*net->use);
                    if (net->joined_to.valid())
                        if (const Index other = slot(segment_of_[s].hier, net->joined_to); other != none)
                            joined.local().emplace_back(s, other);
                }
            });
            // A set's root is its lowest slot, whatever order they come in.
            for (const auto &pairs : joined)
                for (const auto &[a, b] : pairs)
                    unite(a, b);

            // A hierarchical Instance's Pins join their nets to its Design's
            // same-named Ports' nets. A Design's Instances mostly have the
            // same Pins in the same order: each looks at what the one before
            // found.
            struct PortNet
            {
                const std::string *name = nullptr;
                NetId net;
            };
            std::unordered_map<SchematicId, std::vector<PortNet>> port_nets;
            for (Index hier = 1; hier < out_->hiers_.size(); ++hier)
            {
                const FlatConnectivity::Hier &child = out_->hiers_[hier];
                const auto &pins = root_.get_instance_pins(child.instance);
                std::vector<PortNet> &found = port_nets[child.schematic];
                if (found.size() < pins.size())
                    found.resize(pins.size());
                for (std::size_t at = 0; at < pins.size(); ++at)
                {
                    const PinData *pin = root_.get_pin(pins[at]);
                    if (!pin)
                        continue;
                    if (!found[at].name || *found[at].name != pin->name)
                        found[at] = {&pin->name, port_net(root_, root_.get_port_by_name(child.schematic, pin->name))};
                    const Index outer = slot(child.parent, pin->net);
                    const Index inner = slot(hier, found[at].net);
                    if (outer != none && inner != none)
                        unite(outer, inner);
                }
            }
        }

        // The slot of `net` in `hier`; none for an unset Net or one of another Schematic.
        Index slot(Index hier, NetId net) const
        {
            const Index position = net.valid() ? out_->net_positions_.get(net.index) : none;
            if (position == none)
                return none;
            const std::size_t at = std::size_t{out_->hier_first_[hier].slot} + position;
            return at < segment_of_.size() && segment_of_[at] == FlatConnectivity::Segment{.hier = hier, .net = net} ? Index(at) : none;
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

        // One merged net per union-find root, in the roots' order. Its
        // segments are listed canonical first.
        void make_nets()
        {
            const Index slots = Index(segment_of_.size());
            // Each net's first segment, by counting sort of its slots.
            std::vector<Index> &offsets = out_->segment_offsets_;
            out_->slots_.resize(slots);
            offsets.reserve(std::size_t{slots} + 1);
            offsets.push_back(0);
            for (Index s = 0; s < slots; ++s)
            {
                // A root comes before the rest of its set.
                const Index root = find(s);
                const Index net = root == s ? Index(offsets.size()) - 1 : out_->slots_[root].net;
                out_->slots_[s].net = net;
                if (root == s)
                    offsets.push_back(0);
                ++offsets[net + 1];
            }
            std::inclusive_scan(offsets.begin(), offsets.end(), offsets.begin());
            out_->segments_.resize(slots);
            out_->nets_.resize(offsets.size() - 1);
            std::vector<Index> next(offsets.begin(), offsets.end() - 1);
            for (Index s = 0; s < slots; ++s)
            {
                const Index net = out_->slots_[s].net;
                out_->slots_[s].segment = next[net];
                out_->segments_[next[net]++] = segment_of_[s];
                if (supply_[s])
                    out_->nets_[net].supply = true;
            }

            // Of two segments in one Schematic, whether `a` names their net:
            // a Port's Net does before one that isn't, then the first by name.
            const auto names_before = [&](const FlatConnectivity::Segment &a, const FlatConnectivity::Segment &b) {
                const bool a_port = !net_ports(root_, a.net).empty(), b_port = !net_ports(root_, b.net).empty();
                return a_port != b_port ? a_port : root_.get_net(a.net)->name < root_.get_net(b.net)->name;
            };
            in_parts(Index(out_->nets_.size()), [&](Index begin, Index end) {
                for (Index net = begin; net < end; ++net)
                {
                    // The highest segment (fewest Instances above it), then
                    // names_before() among several in one Schematic.
                    const std::span segments(out_->segments_.data() + offsets[net], offsets[net + 1] - offsets[net]);
                    std::size_t best = 0;
                    for (std::size_t at = 1; at < segments.size(); ++at)
                    {
                        const Index a = segments[at].hier, b = segments[best].hier;
                        if (out_->hiers_[a].depth < out_->hiers_[b].depth || (a == b && names_before(segments[at], segments[best])))
                            best = at;
                    }
                    std::rotate(segments.begin(), segments.begin() + std::ptrdiff_t(best), segments.begin() + std::ptrdiff_t(best) + 1);
                    out_->nets_[net].canonical = segments.front();
                    for (std::size_t at = 0; best != 0 && at <= best; ++at)
                        out_->slots_[slot(segments[at].hier, segments[at].net)].segment = Index(offsets[net] + at);
                }
            });
        }

        void connect_ports()
        {
            const SchematicId schematic = out_->hiers_[0].schematic;
            for (PortId port_id : root_.get_schematic_ports(schematic))
            {
                const PortData *port = root_.get_port(port_id);
                if (!port)
                    continue;
                const Index net = out_->net(0, port_net(root_, port_id));
                out_->port_indices_.emplace(port_id.index, Index(out_->ports_.size()));
                out_->ports_.push_back({.port = port_id, .direction = port->direction, .use = port->use.value_or(SignalUse::SIGNAL), .net = net});
                if (net != none && is_supply(out_->ports_.back().use))
                    out_->nets_[net].supply = true;
            }
            std::vector<Index> &offsets = out_->net_port_offsets_;
            offsets.assign(out_->nets_.size() + 1, 0);
            for (const FlatConnectivity::Port &port : out_->ports_)
                if (port.net != none)
                    ++offsets[port.net + 1];
            std::inclusive_scan(offsets.begin(), offsets.end(), offsets.begin());
            out_->net_ports_.resize(offsets.back());
            std::vector<Index> next(offsets.begin(), offsets.end() - 1);
            for (Index at = 0; at < out_->ports_.size(); ++at)
                if (const Index net = out_->ports_[at].net; net != none)
                    out_->net_ports_[next[net]++] = at;
        }

        void connect_pins()
        {
            // A cell's Instances mostly have the same Pins in the same order:
            // each looks at what the one before found, by Design and position.
            struct Known
            {
                const std::string *name = nullptr;
                CellPin pin;
            };
            tbb::enumerable_thread_specific<std::unordered_map<DesignId, std::vector<Known>>> cells;
            in_parts(Index(out_->leaves_.size()), [&](Index begin, Index end) {
                auto &known_cells = cells.local();
                for (Index at = begin; at < end; ++at)
                {
                    const FlatConnectivity::Leaf &leaf = out_->leaves_[at];
                    std::vector<Known> &known = known_cells[leaf.design];
                    if (known.size() < leaf.pin_count)
                        known.resize(leaf.pin_count);
                    const auto &pins = root_.get_instance_pins(leaf.instance);
                    for (Index offset = 0; offset < leaf.pin_count; ++offset)
                    {
                        FlatConnectivity::Pin &pin = out_->pins_[leaf.first_pin + offset];
                        pin.leaf = at;
                        pin.pin = pins[offset];
                        const PinData *data = root_.get_pin(pins[offset]);
                        if (!data)
                            continue;
                        if (!known[offset].name || *known[offset].name != data->name)
                            known[offset] = {&data->name, cell_pin(root_, leaf.design, data->name)};
                        pin.direction = data->direction.value_or(known[offset].pin.direction);
                        pin.use = known[offset].pin.use;
                        pin.net = out_->net(leaf.hier, data->net);
                    }
                }
            });

            for (Index hier = 0; hier < out_->hiers_.size(); ++hier)
                if (first_of_schematic_[hier])
                {
                    const Index first = out_->hier_first_[hier].pin;
                    const Index end = hier + 1 < out_->hiers_.size() ? out_->hier_first_[hier + 1].pin : Index(out_->pins_.size());
                    for (Index at = first; at < end; ++at)
                        out_->pin_positions_.set(out_->pins_[at].pin.index, at - first);
                }

            out_->pin_lists_.resize(out_->nets_.size());
            for (const FlatConnectivity::Pin &pin : out_->pins_)
            {
                if (pin.net == none)
                    continue;
                ++out_->pin_lists_[pin.net].capacity;
                if (is_supply(pin.use))
                    out_->nets_[pin.net].supply = true;
            }
            Index first = 0;
            for (FlatConnectivity::PinList &list : out_->pin_lists_)
            {
                list.first = first;
                first += list.capacity;
            }
            out_->net_pins_.resize(first);
            out_->pin_net_slots_.assign(out_->pins_.size(), none);
            for (Index at = 0; at < out_->pins_.size(); ++at)
                if (const Index net = out_->pins_[at].net; net != none)
                {
                    FlatConnectivity::PinList &list = out_->pin_lists_[net];
                    out_->pin_net_slots_[at] = list.count;
                    out_->net_pins_[list.first + list.count++] = at;
                }
        }

        const Root &root_;
        DesignId top_;
        std::vector<DesignId> leaf_designs_; // sorted
        std::shared_ptr<FlatConnectivity> out_;
        Cell placeholders_;
        // By hierarchical occurrence: whether it is its Schematic's first.
        std::vector<bool> first_of_schematic_;
        // By slot: the segment it is, its union-find parent, and whether its
        // Net is a supply.
        std::vector<FlatConnectivity::Segment> segment_of_;
        std::vector<Index> parent_;
        std::vector<char> supply_;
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
            const Index net = out_.net(hier, id);
            if (net != none && out_.nets_[net].canonical.net == id)
            {
                // Joined to others through hierarchy, or to a top Port.
                if (out_.segments(net).size() != 1 || !out_.net_ports(net).empty())
                    return false;
                if (!alive)
                {
                    while (!out_.net_pins(net).empty())
                        disconnect(out_.net_pins(net).back());
                    out_.nets_[net].removed = true;
                    out_.net_positions_.set(id.index, none);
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
            if (net != none)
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
            const Index added = Index(out_.nets_.size());
            const FlatConnectivity::Segment segment{.hier = hier, .net = id};
            out_.nets_.push_back({.canonical = segment, .supply = data->use && is_supply(*data->use)});
            out_.net_positions_.set(id.index, Index(out_.slots_.size()) - out_.hier_first_[hier].slot);
            out_.slots_.push_back({.net = added, .segment = Index(out_.segments_.size())});
            out_.segments_.push_back(segment);
            out_.segment_offsets_.push_back(Index(out_.segments_.size()));
            out_.net_port_offsets_.push_back(out_.net_port_offsets_.back());
            out_.pin_lists_.push_back({.first = Index(out_.net_pins_.size())});
            record(FlatConnectivity::kNetChange, added);
            return true;
        }

        bool patch_leaf(InstanceId id, Index hier)
        {
            const SchematicId schematic = out_.hiers_[hier].schematic;
            const InstanceData *data = root_.get_instance(id);
            const bool alive = data && data->schematic == schematic;
            if (const auto child = out_.hier_children_.find(FlatConnectivity::key(hier, id.index)); child != out_.hier_children_.end() && out_.hiers_[child->second].instance == id)
                return false;
            const Index existing = out_.leaf_in(hier, id);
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
                out_.leaf_positions_.set(id.index, leaf - out_.hier_first_[hier].leaf);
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
            const Index hier_first = out_.hier_first_[out_.leaves_[leaf].hier].pin;
            for (Index offset = 0; offset < pins.size(); ++offset)
            {
                out_.pins_.push_back(make_leaf_pin(root_, leaf, pins[offset], out_.leaves_[leaf].design));
                out_.pin_net_slots_.push_back(none);
                out_.pin_positions_.set(pins[offset].index, first + offset - hier_first);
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
            return data && root_.get_net(data->net) ? out_.net(out_.leaves_[out_.pins_[pin].leaf].hier, data->net) : none;
        }

        void connect(Index pin, Index net)
        {
            out_.pins_[pin].net = net;
            if (net == none)
                return;
            FlatConnectivity::PinList &list = out_.pin_lists_[net];
            if (list.count == list.capacity)
            {
                const Index first = Index(out_.net_pins_.size());
                list.capacity = std::max<Index>(4, 2 * list.capacity);
                out_.net_pins_.resize(first + std::size_t{list.capacity});
                std::copy_n(out_.net_pins_.begin() + list.first, list.count, out_.net_pins_.begin() + first);
                list.first = first;
            }
            out_.pin_net_slots_[pin] = list.count;
            out_.net_pins_[list.first + list.count++] = pin;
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
            FlatConnectivity::PinList &list = out_.pin_lists_[net];
            Index *pins = out_.net_pins_.data() + list.first;
            const Index slot = out_.pin_net_slots_[pin];
            pins[slot] = pins[--list.count];
            out_.pin_net_slots_[pins[slot]] = slot;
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
            for (Index pin : out_.net_pins(net))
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
        // Alone, a thread waiting for its parts could take up work that asks
        // for connectivity too, and wait for a lock that this caller holds.
        return tbb::this_task_arena::isolate([&] { return FlatConnectivityBuilder(root, top, options).build(); });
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
        const Index leaf = leaf_in(parent, instance.id);
        return leaf == none || leaves_[leaf].removed ? none : leaf;
    }

    FlatConnectivity::Index FlatConnectivity::pin(const OccurrenceOf<PinId> &pin) const
    {
        // The occurrence names the Pin's Schematic, which its Instance is in.
        const Index parent = hier(pin.occurrence);
        return parent == none ? none : pin_in(parent, pin.id);
    }

    FlatConnectivity::Index FlatConnectivity::net(const OccurrenceOf<NetId> &net) const
    {
        const Index parent = hier(net.occurrence);
        return parent == none ? none : this->net(parent, net.id);
    }

    FlatConnectivity::Index FlatConnectivity::leaf_in(Index hier, InstanceId instance) const
    {
        const Index position = leaf_positions_.get(instance.index);
        const std::size_t leaf = std::size_t{hier_first_[hier].leaf} + position;
        return position != none && leaf < leaves_.size() && leaves_[leaf].hier == hier && leaves_[leaf].instance == instance ? Index(leaf) : none;
    }

    FlatConnectivity::Index FlatConnectivity::pin_in(Index hier, PinId pin) const
    {
        const Index position = pin_positions_.get(pin.index);
        const std::size_t at = std::size_t{hier_first_[hier].pin} + position;
        return position != none && at < pins_.size() && pins_[at].pin == pin && !pins_[at].removed && leaves_[pins_[at].leaf].hier == hier ? Index(at)
                                                                                                                                      : none;
    }

    FlatConnectivity::Index FlatConnectivity::net(Index hier, NetId net) const
    {
        const Index position = net_positions_.get(net.index);
        const std::size_t slot = std::size_t{hier_first_[hier].slot} + position;
        return position != none && slot < slots_.size() && segments_[slots_[slot].segment] == Segment{.hier = hier, .net = net} ? slots_[slot].net : none;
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
