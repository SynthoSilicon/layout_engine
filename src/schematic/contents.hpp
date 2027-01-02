#pragma once

// What a schematic view shows of a netlist: which Instances and top Ports, and
// which blocks are opened to show what is inside them in place. It holds ids
// only; what has been deleted since is left out when the scene is built.

#include "database.hpp"
#include "occurrence.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <utility>
#include <vector>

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

        /// @brief Shows Instances of one occurrence, such as a clock buffer's
        /// registers, as one symbol. Takes them out of the groups they are in.
        /// Says nothing of whether they are shown.
        void group(const Occurrence &occurrence, std::set<InstanceId> members);
        /// @brief The same for many groups that have no member in common.
        void group_all(const Occurrence &occurrence, std::vector<std::set<InstanceId>> groups);
        /// @brief Shows the members of an Instance's group each on its own.
        void ungroup(const OccurrenceOf<InstanceId> &member);
        /// @brief The groups in one occurrence, each of two or more.
        const std::vector<std::set<InstanceId>> &groups(const Occurrence &occurrence) const;

        /// @brief Shows each member of every group on its own, and each bit of a
        /// bus too.
        void ungroup_all()
        {
            groups_.clear();
            joins_buses_ = false;
        }
        /// @brief Draws the bits of a bus as one port, pin and wire, with
        /// branches where some go elsewhere.
        void set_joins_buses(bool joins) { joins_buses_ = joins; }
        bool joins_buses() const { return joins_buses_; }

        /// @brief Draws the cells of a path, such as a timing path, in one row
        /// with the rest around them: the pins it goes through, in order, with
        /// a block's own where it goes into and out of one. Says nothing of
        /// whether they are shown; {} for none.
        void set_path(std::vector<OccurrenceOf<PinId>> pins) { path_ = std::move(pins); }
        const std::vector<OccurrenceOf<PinId>> &path() const { return path_; }

        /// @brief The Instances shown in one occurrence of a Schematic.
        const std::set<InstanceId> &instances(const Occurrence &occurrence) const;
        const std::set<PortId> &ports() const { return ports_; }
        /// @brief The occurrences that show Instances: the top and open blocks.
        std::vector<Occurrence> occurrences() const;
        /// @brief How many Instances and Ports are shown, a group's members
        /// each counted.
        std::size_t size() const;

        friend bool operator==(const Contents &, const Contents &) = default;

    private:
        /// @brief Takes Instances out of their groups, and drops those left
        /// with fewer than two.
        void leave_groups(const Occurrence &occurrence, const std::set<InstanceId> &instances);
        /// @brief The occurrence of what is inside `block`.
        static Occurrence within(const OccurrenceOf<InstanceId> &block);

        SchematicId top_;
        std::map<Occurrence, std::set<InstanceId>> instances_;
        std::set<Occurrence> opened_;
        std::map<Occurrence, std::vector<std::set<InstanceId>>> groups_;
        std::set<PortId> ports_;
        std::vector<OccurrenceOf<PinId>> path_;
        bool joins_buses_ = false;
    };
}
