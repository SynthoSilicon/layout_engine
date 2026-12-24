#pragma once
// Building a net's RC network for the core NetParasitics class
// (docs/PARASITICS.md): nodes, the pins and ports on them, resistors,
// ground and coupling capacitances. Values are SI (ohms, farads).
//
//     le::ext::ParasiticsBuilder rc;
//     const uint32_t a = rc.add_node(), b = rc.add_node();
//     rc.add_pin(a, driver_pin);           // an le::OccurrenceOf<le::PinId>
//     rc.add_resistor(a, b, 12.5);
//     rc.add_capacitor(b, 2e-15);
//     const auto id = rc.create(view, corner, net, "my_extractor");
//
// data(view.root(), ...) gives the NetParasiticsData instead, for create_net_parasitics_batch
// or update_net_parasitics.

#include "le/extension.hpp"
#include "edit_ops.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace le::ext
{
    class ParasiticsBuilder
    {
    public:
        /// @brief A new node; its index. Give every node a location (dbu)
        /// or none, and likewise a name.
        uint32_t add_node(std::optional<Point> location = std::nullopt, std::string name = {})
        {
            locations_.push_back(location);
            names_.push_back(std::move(name));
            return static_cast<uint32_t>(locations_.size() - 1);
        }

        /// @brief Pin `pin` (in its occurrence) is on `node`.
        void add_pin(uint32_t node, OccurrenceOf<PinId> pin)
        {
            data_.node_pins.push_back(std::move(pin));
            pin_nodes_.push_back(node);
        }

        /// @brief Port `port` (in its occurrence) is on `node`.
        void add_port(uint32_t node, OccurrenceOf<PortId> port)
        {
            data_.node_ports.push_back(std::move(port));
            port_nodes_.push_back(node);
        }

        /// @brief A resistor between two nodes, in ohms.
        void add_resistor(uint32_t a, uint32_t b, double ohms)
        {
            res_a_.push_back(a);
            res_b_.push_back(b);
            res_ohms_.push_back(ohms);
        }

        /// @brief A capacitance from `node` to ground, in farads.
        void add_capacitor(uint32_t node, double farads)
        {
            cap_node_.push_back(node);
            cap_farads_.push_back(farads);
        }

        /// @brief A coupling capacitance from `node` to node `other_node` of
        /// another net's parasitics at the same corner, in farads. Give it
        /// on one side or both; readers merge the pair.
        void add_coupling(uint32_t node, NetParasiticsId other, uint32_t other_node, double farads)
        {
            cc_node_.push_back(node);
            data_.cc_other.push_back(other);
            cc_other_node_.push_back(other_node);
            cc_farads_.push_back(farads);
        }

        /// @brief A coupling capacitance from `node` to neighbours that aren't
        /// known, as before routing.
        void add_coupling(uint32_t node, double farads) { add_coupling(node, NetParasiticsId{}, 0, farads); }

        /// @brief A reduced pi model (SPEF *R_NET): near capacitance,
        /// resistance, far capacitance.
        void set_reduced(double c1, double r, double c2)
        {
            data_.c1 = c1;
            data_.r = r;
            data_.c2 = c2;
        }

        /// @brief The network as a NetParasiticsData of `net` (in its
        /// occurrence) at `corner`, made by `source`; an error if its shape
        /// breaks docs/PARASITICS.md (le::edit::check_net_parasitics). `root`
        /// is a view's (`view.root()`), for the coupled nets' node counts.
        std::expected<NetParasiticsData, std::string> data(const Root &root, RcCornerId corner, OccurrenceOf<NetId> net, std::string source) const
        {
            NetParasiticsData data = data_;
            data.rc_corner = corner;
            data.net = std::move(net);
            data.source = std::move(source);
            data.node_count = static_cast<int>(locations_.size());
            data.node_pin_index = SharedArray<unsigned int>(pin_nodes_);
            data.node_port_index = SharedArray<unsigned int>(port_nodes_);
            data.res_a = SharedArray<unsigned int>(res_a_);
            data.res_b = SharedArray<unsigned int>(res_b_);
            data.res_ohms = SharedArray<double>(res_ohms_);
            data.cap_node = SharedArray<unsigned int>(cap_node_);
            data.cap_farads = SharedArray<double>(cap_farads_);
            data.cc_node = SharedArray<unsigned int>(cc_node_);
            data.cc_other_node = SharedArray<unsigned int>(cc_other_node_);
            data.cc_farads = SharedArray<double>(cc_farads_);
            std::vector<int64_t> xs, ys;
            for (const std::optional<Point> &location : locations_)
                if (location)
                {
                    xs.push_back(location->x);
                    ys.push_back(location->y);
                }
            if (!xs.empty() && xs.size() != locations_.size())
                return std::unexpected("give every node a location, or none");
            data.node_x = SharedArray<int64_t>(xs);
            data.node_y = SharedArray<int64_t>(ys);
            for (const std::string &name : names_)
                if (!name.empty())
                {
                    data.node_names = names_;
                    break;
                }
            if (std::optional<std::string> error = edit::check_net_parasitics(root, data))
                return std::unexpected(*error);
            return data;
        }

        /// @brief data(), created as one undoable edit.
        std::expected<NetParasiticsId, std::string> create(WriteView &view, RcCornerId corner, OccurrenceOf<NetId> net, std::string source) const
        {
            std::expected<NetParasiticsData, std::string> built = data(view.root(), corner, std::move(net), std::move(source));
            if (!built)
                return std::unexpected(built.error());
            return view.create_net_parasitics(std::move(*built));
        }

    private:
        NetParasiticsData data_{};
        std::vector<std::optional<Point>> locations_;
        std::vector<std::string> names_;
        std::vector<unsigned int> pin_nodes_, port_nodes_, res_a_, res_b_, cap_node_, cc_node_, cc_other_node_;
        std::vector<double> res_ohms_, cap_farads_, cc_farads_;
    };
}
