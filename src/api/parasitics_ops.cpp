#include "edit_ops.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace le::edit
{
    namespace
    {
        template <typename List>
        std::optional<std::string> check_nodes(const List &nodes, std::string_view field, int64_t node_count)
        {
            for (size_t i = 0; i < nodes.size(); ++i)
                if (static_cast<int64_t>(nodes[i]) >= node_count)
                    return fmt::format("{}[{}] is node {}, but there are {} nodes", field, i, static_cast<int64_t>(nodes[i]), node_count);
            return std::nullopt;
        }

        std::optional<std::string> check_lengths(std::string_view what, std::initializer_list<std::pair<std::string_view, size_t>> lists)
        {
            const size_t first = lists.begin()->second;
            for (const auto &[name, size] : lists)
                if (size != first)
                    return fmt::format("{}: {} has {} entries, {} has {}", what, lists.begin()->first, first, name, size);
            return std::nullopt;
        }
    }

    std::optional<std::string> check_net_parasitics(const Root &root, const NetParasiticsData &data)
    {
        const int64_t nodes = data.node_count;
        if (nodes < 0)
            return fmt::format("node_count can't be negative, got {}", nodes);
        std::optional<std::string> error;
        if ((error = check_lengths("node pins", {{"node_pins", data.node_pins.size()}, {"node_pin_index", data.node_pin_index.size()}})) ||
            (error = check_lengths("node ports", {{"node_ports", data.node_ports.size()}, {"node_port_index", data.node_port_index.size()}})) ||
            (error = check_lengths("node locations", {{"node_x", data.node_x.size()}, {"node_y", data.node_y.size()}})) ||
            (error = check_lengths("resistors", {{"res_a", data.res_a.size()}, {"res_b", data.res_b.size()}, {"res_ohms", data.res_ohms.size()}})) ||
            (error = check_lengths("ground capacitances", {{"cap_node", data.cap_node.size()}, {"cap_farads", data.cap_farads.size()}})) ||
            (error = check_lengths("coupling capacitances", {{"cc_node", data.cc_node.size()},
                                                             {"cc_other", data.cc_other.size()},
                                                             {"cc_other_node", data.cc_other_node.size()},
                                                             {"cc_farads", data.cc_farads.size()}})))
            return error;
        if (!data.node_x.empty() && static_cast<int64_t>(data.node_x.size()) != nodes)
            return fmt::format("node_x and node_y need one entry per node ({}), or none; got {}", nodes, data.node_x.size());
        if (!data.node_names.empty() && static_cast<int64_t>(data.node_names.size()) != nodes)
            return fmt::format("node_names needs one entry per node ({}), or none; got {}", nodes, data.node_names.size());
        if ((error = check_nodes(data.node_pin_index, "node_pin_index", nodes)) || (error = check_nodes(data.node_port_index, "node_port_index", nodes)) ||
            (error = check_nodes(data.res_a, "res_a", nodes)) || (error = check_nodes(data.res_b, "res_b", nodes)) ||
            (error = check_nodes(data.cap_node, "cap_node", nodes)) || (error = check_nodes(data.cc_node, "cc_node", nodes)))
            return error;
        for (size_t i = 0; i < data.cc_other.size(); ++i)
            if (const NetParasiticsData *other = root.get_net_parasitics(data.cc_other[i]);
                other && static_cast<int64_t>(data.cc_other_node[i]) >= other->node_count)
                return fmt::format("cc_other_node[{}] is node {}, but the other net has {} nodes", i, data.cc_other_node[i], other->node_count);
        return std::nullopt;
    }
}
