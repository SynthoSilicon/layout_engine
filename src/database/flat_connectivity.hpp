#pragma once

// The connectivity of one top Design across its hierarchy: which (occurrence,
// Net) segments are one electrical net, and which leaf pins and top ports are
// on it. Built from Schematics (Instances, Pins, Nets, Ports) plus a leaf
// cell's LEF Terminals for its pins' direction and use, never Placements or
// Layouts. Everything is a dense index, so a tool can keep per-pin or per-net
// arrays alongside; the lookups map occurrences (paths from the top Design's
// Schematic) to indices and back.
//
// update() patches it from Root's change log: new leaves, pins and nets are
// appended and removed ones stay as dead slots, so an index keeps naming the
// same object until a rebuild. version() and changes_since() say what an
// update changed.

#include "database.hpp"
#include "occurrence.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace le
{
    struct ConnectivityOptions
    {
        /// @brief Designs that are leaves even with a netlist below them (a
        /// macro, or a cell with a gate-level or stub netlist). Otherwise a
        /// leaf is an Instance of a Design with no Schematic, or one with no
        /// Instances, or a placeholder.
        std::vector<DesignId> leaf_designs;
    };

    /// @brief The Net a Port is on: its own, else the one of its name in its
    /// Schematic, as Verilog has it. Invalid for none.
    NetId port_net(const Root &root, PortId port);

    /// @brief The Ports on `net`, by port_net().
    std::vector<PortId> net_ports(const Root &root, NetId net);

    /// @brief Whether two Nets, each in its occurrence under one top
    /// Schematic, are segments of one net of its FlatConnectivity. For a check
    /// inside an edit, which has a Root and no view: it builds nothing and
    /// walks from Net to Net, mostly only up from each. For more than a few,
    /// use a FlatConnectivity. `is_leaf` says which Designs are leaves even
    /// with a netlist below them; none are when it is null.
    bool same_net(const Root &root, const OccurrenceOf<NetId> &a, const OccurrenceOf<NetId> &b,
                  const std::function<bool(DesignId)> &is_leaf = nullptr);

    class FlatConnectivity
    {
    public:
        using Index = std::uint32_t;
        static constexpr Index none = std::numeric_limits<Index>::max();

        /// @brief A hierarchical occurrence: the top (index 0) or an
        /// Instance whose Design's Schematic is walked into.
        struct Hier
        {
            Index parent = none;
            /// @brief The Instance it occurs as; invalid for the top.
            InstanceId instance;
            DesignId design;
            SchematicId schematic;
            std::uint32_t depth = 0;
        };

        /// @brief A leaf occurrence: an Instance not walked into.
        struct Leaf
        {
            Index hier = 0;
            InstanceId instance;
            /// @brief Invalid for a placeholder.
            DesignId design;
            /// @brief Its pins: pins()[first_pin, first_pin + pin_count).
            Index first_pin = 0;
            Index pin_count = 0;
            /// @brief Its Instance was deleted; its pins are unconnected.
            bool removed = false;
        };

        /// @brief A leaf occurrence's Pin. Direction and use are the Pin's
        /// own, else the same-named Terminal's of the leaf Design's Abstract,
        /// else the same-named Port's of its Schematic.
        struct Pin
        {
            Index leaf = 0;
            PinId pin;
            SignalDirection direction = SignalDirection::NONE;
            SignalUse use = SignalUse::SIGNAL;
            /// @brief none when unconnected.
            Index net = none;
            /// @brief Deleted, or moved to a new slot with its leaf's
            /// other pins when a Pin was added to or removed from its
            /// Instance; unconnected.
            bool removed = false;
        };

        /// @brief One of the top Schematic's Ports.
        struct Port
        {
            PortId port;
            SignalDirection direction = SignalDirection::NONE;
            SignalUse use = SignalUse::SIGNAL;
            Index net = none;
        };

        /// @brief One Net in one hierarchical occurrence.
        struct Segment
        {
            Index hier = 0;
            NetId net;

            friend bool operator==(const Segment &, const Segment &) = default;
        };

        /// @brief Segments joined through hierarchical Pins and Ports, and by
        /// Net.joined_to.
        struct Net
        {
            /// @brief The segment that names it: the highest one. Among
            /// several in one Schematic, a Port's Net, then the first by name.
            Segment canonical;
            /// @brief A POWER or GROUND net: a segment Net, a top Port or a
            /// leaf pin says so.
            bool supply = false;
            /// @brief Its Net was deleted.
            bool removed = false;
        };

        /// @brief What changed since a version(): every index whose object
        /// was added, removed or changed (a net's pins, a leaf's Design, a
        /// pin's net, direction or use), sorted. `all` when it can't say
        /// (it was rebuilt, renumbering everything, or the version is too
        /// old).
        struct Changes
        {
            bool all = false;
            std::vector<Index> nets;
            std::vector<Index> leaves;
            std::vector<Index> pins;
        };

        /// @brief Flattens `top`. Errors: `top` has no Schematic, or a
        /// Design is instantiated inside itself.
        static std::expected<std::shared_ptr<FlatConnectivity>, std::string> build(const Root &root, DesignId top,
                                                                                    const ConnectivityOptions &options = {});

        /// @brief Applies Root's changes from sequence `since` on. False
        /// when the log no longer covers `since` or a change can't be
        /// patched - it changes how segments merge (a Port, a Net joined to
        /// another, a hierarchical Instance or Pin, a walked Schematic
        /// losing its last Instance), is in a Schematic walked more than
        /// once, is a BULK entry, or touches a leaf Design's Schematic or
        /// its Ports - and this must be rebuilt: it may be partly updated.
        bool update(const Root &root, const ChangeLog &log, std::uint64_t since);

        /// @brief Numbers this, a rebuild, as the version after
        /// `previous`, so changes_since() an earlier version is `all`.
        void succeed(const FlatConnectivity &previous);

        /// @brief Bumped by every update() that changed something.
        std::uint64_t version() const { return version_; }
        Changes changes_since(std::uint64_t version) const;

        DesignId top() const { return top_; }
        std::span<const Hier> hiers() const { return hiers_; }
        std::span<const Leaf> leaves() const { return leaves_; }
        std::span<const Pin> pins() const { return pins_; }
        std::span<const Port> ports() const { return ports_; }
        /// @brief Removed ones included, as in leaves() and pins().
        std::span<const Net> nets() const { return nets_; }

        /// @brief Every segment of `net`, its canonical one first.
        std::span<const Segment> segments(Index net) const { return span_of(segments_, segment_offsets_, net); }
        /// @brief The leaf pins on `net`, as indices into pins(), in no order.
        std::span<const Index> net_pins(Index net) const { return {net_pins_.data() + pin_lists_[net].first, pin_lists_[net].count}; }
        /// @brief The top ports on `net`, as indices into ports().
        std::span<const Index> net_ports(Index net) const { return span_of(net_ports_, net_port_offsets_, net); }

        // Occurrences to indices: none when it isn't in this snapshot.
        Index hier(const Occurrence &occurrence) const;
        Index leaf(const OccurrenceOf<InstanceId> &instance) const;
        Index pin(const OccurrenceOf<PinId> &pin) const;
        /// @brief The merged net a segment is part of.
        Index net(const OccurrenceOf<NetId> &net) const;
        /// @brief The same for a Net in hiers()[hier].
        Index net(Index hier, NetId net) const;
        Index port(PortId port) const;

        // Indices to occurrences.
        Occurrence path(Index hier) const;
        OccurrenceOf<InstanceId> leaf_occurrence(Index leaf) const;
        OccurrenceOf<PinId> pin_occurrence(Index pin) const;
        OccurrenceOf<NetId> segment_occurrence(const Segment &segment) const;
        /// @brief Its canonical segment's occurrence.
        OccurrenceOf<NetId> net_occurrence(Index net) const { return segment_occurrence(nets_[net].canonical); }

    private:
        friend class FlatConnectivityBuilder;
        friend class FlatConnectivityPatcher;

        // A Schematic placed by more than one hierarchical occurrence.
        static constexpr Index kMany = none - 1;

        // An Index by a pool index, in pages made when first written: a small
        // block of a large Root takes only the pages its objects are in.
        class PoolMap
        {
        public:
            Index get(std::uint32_t at) const
            {
                const std::size_t page = at >> kPageBits;
                return page < pages_.size() && !pages_[page].empty() ? pages_[page][at & kPageMask] : none;
            }
            void set(std::uint32_t at, Index value)
            {
                const std::size_t page = at >> kPageBits;
                if (page >= pages_.size())
                    pages_.resize(page + 1);
                if (pages_[page].empty())
                    pages_[page].assign(kPageMask + 1, none);
                pages_[page][at & kPageMask] = value;
            }

        private:
            static constexpr std::uint32_t kPageBits = 12;
            static constexpr std::uint32_t kPageMask = (1u << kPageBits) - 1;
            std::vector<std::vector<Index>> pages_;
        };

        static std::uint64_t key(Index hier, std::uint32_t index) { return (std::uint64_t{hier} << 32) | index; }
        template <typename T>
        static std::span<const T> span_of(const std::vector<T> &values, const std::vector<Index> &offsets, Index at)
        {
            return std::span<const T>(values).subspan(offsets[at], offsets[at + 1] - offsets[at]);
        }

        DesignId top_;
        std::vector<Hier> hiers_;
        std::vector<Leaf> leaves_;
        std::vector<Pin> pins_;
        std::vector<Port> ports_;
        std::vector<Net> nets_;
        std::vector<Segment> segments_;
        std::vector<Index> segment_offsets_;
        // Each net's pins: pin_lists_[net] says where in net_pins_. One that
        // outgrows its room moves to the end.
        struct PinList
        {
            Index first = 0;
            Index count = 0;
            Index capacity = 0;
        };
        std::vector<PinList> pin_lists_;
        std::vector<Index> net_pins_;
        // Each pin's position in its net's list.
        std::vector<Index> pin_net_slots_;
        std::vector<Index> net_ports_;
        std::vector<Index> net_port_offsets_;

        // (hierarchical occurrence, Instance index) -> hierarchical child.
        std::unordered_map<std::uint64_t, Index> hier_children_;

        // A Schematic's leaves, their pins and its Nets take consecutive
        // indices in each of its occurrences, in the same order: an object is
        // at its occurrence's first index plus its position, which is the same
        // in all of them. What update() adds is last, in a Schematic with one
        // occurrence, so that holds for it too. The object found is compared
        // with the one looked up, as a position may be a deleted object's or
        // another Schematic's.
        struct HierFirst
        {
            Index leaf = 0;
            Index pin = 0;
            Index slot = 0;
        };
        std::vector<HierFirst> hier_first_;
        PoolMap leaf_positions_; // by Instance
        PoolMap pin_positions_;  // by Pin
        PoolMap net_positions_;  // by Net
        // One Net in one hierarchical occurrence: its merged net, and where
        // it is in segments_.
        struct Slot
        {
            Index net = none;
            Index segment = 0;
        };
        std::vector<Slot> slots_;

        // The leaf (perhaps removed) and the pin an object is in `hier`; none
        // when it isn't there.
        Index leaf_in(Index hier, InstanceId instance) const;
        Index pin_in(Index hier, PinId pin) const;

        std::unordered_map<std::uint32_t, Index> port_indices_;

        // Sorted.
        std::vector<DesignId> leaf_designs_;
        // How many live leaves are of each Design.
        std::unordered_map<DesignId, Index> design_leaves_;
        // Each walked Schematic's hierarchical occurrence, or kMany.
        std::unordered_map<SchematicId, Index> schematic_hiers_;

        static constexpr std::uint8_t kNetChange = 0;
        static constexpr std::uint8_t kLeafChange = 1;
        static constexpr std::uint8_t kPinChange = 2;
        struct Change
        {
            std::uint64_t version = 0;
            std::uint8_t kind = 0;
            Index index = 0;
        };
        std::uint64_t version_ = 0;
        // changes_since() answers for any version from this one on.
        std::uint64_t oldest_version_ = 0;
        std::vector<Change> changes_;
    };
}
