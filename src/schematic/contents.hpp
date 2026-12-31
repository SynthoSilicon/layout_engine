#pragma once

// What a schematic view shows of a netlist: which Instances and top Ports, and
// which blocks are opened to show what is inside them in place. It holds ids
// only; what has been deleted since is left out when the scene is built.

#include "database.hpp"
#include "occurrence.hpp"

#include <map>
#include <set>

namespace le::schematic
{
    /// @brief The Schematic a block opens to; invalid for an Instance that has
    /// nothing inside (a cell, a placeholder, an unread module).
    SchematicId inside(const Root &root, InstanceId instance);

    class Contents
    {
    public:
        explicit Contents(SchematicId top = {}) : top_(top) {}

        /// @brief The Schematic every Occurrence starts from.
        SchematicId top() const { return top_; }

        /// @brief Shows an Instance, and opens the blocks it is in.
        void add(const OccurrenceOf<InstanceId> &instance);
        /// @brief Shows one of top()'s Ports.
        void add(PortId port) { ports_.insert(port); }
        /// @brief Shows all of top()'s Instances and Ports.
        void add_all(const Root &root);
        /// @brief Hides an Instance, and forgets what was shown inside it.
        void remove(const OccurrenceOf<InstanceId> &instance);
        void remove(PortId port) { ports_.erase(port); }

        /// @brief Shows a block's inside in place: what was shown there when
        /// it was last open, else all of it. False when it has none.
        bool open(const Root &root, const OccurrenceOf<InstanceId> &block);
        /// @brief Shows a block as one symbol again.
        void close(const OccurrenceOf<InstanceId> &block) { opened_.erase(within(block)); }

        bool shows(const OccurrenceOf<InstanceId> &instance) const;
        bool is_open(const OccurrenceOf<InstanceId> &block) const { return opened_.contains(within(block)); }

        /// @brief The Instances shown in one occurrence of a Schematic.
        const std::set<InstanceId> &instances(const Occurrence &occurrence) const;
        const std::set<PortId> &ports() const { return ports_; }

        friend bool operator==(const Contents &, const Contents &) = default;

    private:
        /// @brief The occurrence of what is inside `block`.
        static Occurrence within(const OccurrenceOf<InstanceId> &block);

        SchematicId top_;
        std::map<Occurrence, std::set<InstanceId>> instances_;
        std::set<Occurrence> opened_;
        std::set<PortId> ports_;
    };
}
