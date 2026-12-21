#pragma once

// The connectivity of one top Design across its hierarchy: which (occurrence,
// Net) segments are one electrical net, and which leaf pins and top ports are
// on it. Built from the database alone, then immutable: shared freely and
// read without a view. Everything is a dense index, so a tool can keep
// per-pin or per-net arrays alongside; the lookups map occurrences (paths
// from the top Design's Schematic) to indices and back.

#include "database.hpp"
#include "occurrence.hpp"

#include <cstdint>
#include <expected>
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
            /// @brief The Placement in the top Design's Layout that places it, if any.
            PlacementId placement;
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

        /// @brief Segments joined through hierarchical Pins and Ports.
        struct Net
        {
            /// @brief The segment that names it: the highest one, the first
            /// by Net name among several in one Schematic.
            Segment canonical;
            /// @brief A POWER or GROUND net: a segment Net, a top Port or a
            /// leaf pin says so.
            bool supply = false;
        };

        /// @brief Flattens `top`. Errors: `top` has no Schematic, or a
        /// Design is instantiated inside itself.
        static std::expected<std::shared_ptr<const FlatConnectivity>, std::string> build(const Root &root, DesignId top,
                                                                                          const ConnectivityOptions &options = {});

        DesignId top() const { return top_; }
        std::span<const Hier> hiers() const { return hiers_; }
        std::span<const Leaf> leaves() const { return leaves_; }
        std::span<const Pin> pins() const { return pins_; }
        std::span<const Port> ports() const { return ports_; }
        /// @brief Signal nets first, then supply nets from supply_net_begin().
        std::span<const Net> nets() const { return nets_; }
        Index supply_net_begin() const { return supply_net_begin_; }

        /// @brief Every segment of `net`, its canonical one first.
        std::span<const Segment> segments(Index net) const { return span_of(segments_, segment_offsets_, net); }
        /// @brief The leaf pins on `net`, as indices into pins().
        std::span<const Index> net_pins(Index net) const { return span_of(net_pins_, net_pin_offsets_, net); }
        /// @brief The top ports on `net`, as indices into ports().
        std::span<const Index> net_ports(Index net) const { return span_of(net_ports_, net_port_offsets_, net); }

        // Occurrences to indices: none when it isn't in this snapshot.
        Index hier(const Occurrence &occurrence) const;
        Index leaf(const OccurrenceOf<InstanceId> &instance) const;
        Index pin(const OccurrenceOf<PinId> &pin) const;
        /// @brief The merged net a segment is part of.
        Index net(const OccurrenceOf<NetId> &net) const;
        Index port(PortId port) const;
        Index placement_leaf(PlacementId placement) const;

        // Indices to occurrences.
        Occurrence path(Index hier) const;
        OccurrenceOf<InstanceId> leaf_occurrence(Index leaf) const;
        OccurrenceOf<PinId> pin_occurrence(Index pin) const;
        OccurrenceOf<NetId> segment_occurrence(const Segment &segment) const;
        /// @brief Its canonical segment's occurrence.
        OccurrenceOf<NetId> net_occurrence(Index net) const { return segment_occurrence(nets_[net].canonical); }

    private:
        friend class FlatConnectivityBuilder;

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
        Index supply_net_begin_ = 0;
        std::vector<Segment> segments_;
        std::vector<Index> segment_offsets_;
        std::vector<Index> net_pins_;
        std::vector<Index> net_pin_offsets_;
        std::vector<Index> net_ports_;
        std::vector<Index> net_port_offsets_;

        // (hierarchical occurrence, Instance index) -> hierarchical child or leaf.
        std::unordered_map<std::uint64_t, Index> hier_children_;
        std::unordered_map<std::uint64_t, Index> leaf_children_;
        // (hierarchical occurrence, Net index) -> merged net.
        std::unordered_map<std::uint64_t, Index> segment_nets_;
        // Pin index -> its Instance's index and its position among the
        // Instance's Pins, the same in every occurrence.
        struct PinPosition
        {
            std::uint32_t instance = 0;
            Index offset = 0;
        };
        std::unordered_map<std::uint32_t, PinPosition> pin_positions_;
        std::unordered_map<std::uint32_t, Index> port_indices_;
        std::unordered_map<std::uint32_t, Index> placement_leaves_;
    };
}
