#include "spef_writer.hpp"

#include "spef_names.hpp"

#include <fmt/format.h>
#include <fmt/ostream.h>

#include <algorithm>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace le
{
    namespace
    {
        using FlatIndex = FlatConnectivity::Index;

        // A `*CONN` entry.
        struct Conn
        {
            uint32_t node = 0;
            std::string name;
            bool port = false;
            char direction = 'B';
            FlatIndex pin = FlatConnectivity::none; // a leaf pin's index
        };

        char direction_letter(SignalDirection direction)
        {
            switch (direction)
            {
            case SignalDirection::INPUT:
                return 'I';
            case SignalDirection::OUTPUT:
            case SignalDirection::OUTPUT_TRISTATE:
                return 'O';
            default:
                return 'B';
            }
        }

        std::string segment_name(const Root &root, const FlatConnectivity &flat, const FlatConnectivity::Segment &segment)
        {
            const NetData *net = root.get_net(segment.net);
            return spef::below(spef::path_name(root, flat.path(segment.hier)), net ? net->name : "");
        }

        // Whether `name` can be written as it is: escaped as SPEF needs,
        // with nothing empty around a divider or delimiter.
        bool well_formed(std::string_view name)
        {
            bool empty = true;
            for (size_t i = 0; i < name.size(); ++i)
            {
                if (name[i] == '/' || name[i] == ':')
                {
                    if (empty)
                        return false;
                    empty = true;
                    continue;
                }
                if (name[i] == '\\')
                {
                    if (++i == name.size() || static_cast<unsigned char>(name[i]) <= ' ')
                        return false;
                }
                else if (!spef::plain(name[i]))
                    return false;
                empty = false;
            }
            return !empty;
        }

        // The object's pins and ports that exist, in node order.
        std::vector<Conn> conns_of(const Root &root, const FlatConnectivity &flat, const NetParasiticsData &data)
        {
            std::vector<Conn> conns;
            for (size_t i = 0; i < data.node_pins.size(); ++i)
            {
                const FlatIndex index = flat.pin(data.node_pins[i]);
                if (index == FlatConnectivity::none)
                    continue;
                const FlatConnectivity::Pin &pin = flat.pins()[index];
                const FlatConnectivity::Leaf &leaf = flat.leaves()[pin.leaf];
                const std::string instance = spef::below(spef::path_name(root, flat.path(leaf.hier)), root.get_instance(leaf.instance)->name);
                conns.push_back({data.node_pin_index[i], instance + ":" + spef::escape(root.get_pin(pin.pin)->name), false,
                                 direction_letter(pin.direction), index});
            }
            for (size_t i = 0; i < data.node_ports.size(); ++i)
            {
                const FlatIndex index = data.node_ports[i].occurrence.empty() ? flat.port(data.node_ports[i].id) : FlatConnectivity::none;
                if (index == FlatConnectivity::none)
                    continue;
                const FlatConnectivity::Port &port = flat.ports()[index];
                conns.push_back({data.node_port_index[i], spef::escape(root.get_port(port.port)->name), true, direction_letter(port.direction)});
            }
            std::ranges::stable_sort(conns, {}, &Conn::node);
            return conns;
        }

        // The second name of a coupling, which a reader tells from a ground
        // capacitance's value by its look: a net named `5` is written `\5`.
        std::string not_a_number(std::string_view name)
        {
            const bool digit = !name.empty() && name.front() >= '0' && name.front() <= '9';
            return std::string(digit ? "\\" : "") + std::string(name);
        }

        // One object's node names. A node with a pin or port has its name;
        // another keeps the one stored if it is a proper SPEF name for a
        // node of this net, else gets `net:N`. A node that only couplings
        // name must start with the net's own name, not another segment's:
        // that is all that tells a reader which end is this net's.
        struct NodeNames
        {
            std::string net;
            std::vector<std::string> names;
            // Nodes with neither a pin nor a port, but named like one: a
            // file's *CONN entry that matched nothing in the design.
            std::vector<uint32_t> unmatched;
        };

        NodeNames name_nodes(const Root &root, const FlatConnectivity &flat, FlatIndex net, const NetParasiticsData &data, const std::vector<Conn> &conns,
                             bool located)
        {
            NodeNames out{.net = segment_name(root, flat, flat.nets()[net].canonical), .names = {}, .unmatched = {}};
            const auto count = static_cast<uint32_t>(data.node_count);
            out.names.resize(count);
            std::unordered_set<std::string> used;
            for (const Conn &conn : conns)
            {
                if (out.names[conn.node].empty())
                    out.names[conn.node] = conn.name;
                used.insert(conn.name);
            }
            std::vector<std::string> segments;
            const auto on_net = [&](std::string_view name) {
                if (name == out.net)
                    return true;
                if (segments.empty())
                    for (const FlatConnectivity::Segment &segment : flat.segments(net))
                        segments.push_back(segment_name(root, flat, segment));
                return std::ranges::find(segments, name) != segments.end();
            };
            std::vector<bool> listed(count, located);
            for (const auto *nodes : {&data.res_a, &data.res_b, &data.cap_node})
                for (size_t i = 0; i < nodes->size(); ++i)
                    listed[(*nodes)[i]] = true;
            const bool from_spef = data.source.starts_with("spef:");
            for (uint32_t node = 0; node < count && !data.node_names.empty(); ++node)
            {
                const std::string &name = data.node_names[node];
                if (!out.names[node].empty() || !well_formed(name))
                    continue;
                const auto parts = spef::split_node(name);
                const bool internal = parts && on_net(parts->first);
                if (internal ? !listed[node] && parts->first != out.net : !from_spef)
                    continue;
                if (!used.insert(name).second)
                    continue;
                out.names[node] = name;
                if (!internal)
                    out.unmatched.push_back(node);
            }
            for (uint32_t node = 0; node < count; ++node)
                for (uint32_t n = node + 1; out.names[node].empty(); n += count)
                    if (std::string name = fmt::format("{}:{}", out.net, n); used.insert(name).second)
                        out.names[node] = std::move(name);
            return out;
        }
    }

    SpefWriteCounts write_spef(std::ostream &out, const Root &root, const FlatConnectivity &flat, RcCornerId corner, std::optional<double> dbu_per_um)
    {
        SpefWriteCounts counts;
        const DesignData *design = root.get_design(flat.top());
        std::string title = design ? design->name : "";
        std::erase_if(title, [](char c) { return c == '"' || c == '\n'; }); // a SPEF string can't hold them
        fmt::print(out,
                   "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"{}\"\n*DATE \"\"\n*VENDOR \"\"\n*PROGRAM \"Layout Engine\"\n*VERSION \"\"\n"
                   "*DESIGN_FLOW \"PIN_CAP NONE\"\n*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n"
                   "*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n",
                   title);

        // The newest object of each net, as readers take.
        std::map<FlatIndex, NetParasiticsId> objects;
        for (const NetParasiticsId id : root.get_rc_corner_net_parasitics(corner))
        {
            const FlatIndex net = flat.net(root.get_net_parasitics(id)->net);
            if (net == FlatConnectivity::none)
                ++counts.skipped;
            else
                objects[net] = id;
        }
        // Named up front: a coupling names a node of another object.
        std::unordered_map<NetParasiticsId, NodeNames> named;
        for (const auto &[net, id] : objects)
        {
            const NetParasiticsData &data = *root.get_net_parasitics(id);
            named.emplace(id, name_nodes(root, flat, net, data, conns_of(root, flat, data), dbu_per_um && !data.node_x.empty()));
        }

        const auto ff = [](double farads) { return farads * 1e15; };
        for (const auto &[net, id] : objects)
        {
            const NetParasiticsData &data = *root.get_net_parasitics(id);
            const NodeNames &nodes = named.at(id);
            const std::vector<std::string> &names = nodes.names;
            const bool reduced = data.c1 && data.r && data.c2 && data.res_a.empty() && data.cap_node.empty() && data.cc_node.empty();

            double total = reduced ? *data.c1 + *data.c2 : 0;
            for (const double farads : data.cap_farads)
                total += farads;
            for (const double farads : data.cc_farads)
                total += farads;
            fmt::print(out, "\n*{} {} {}\n*CONN\n", reduced ? "R_NET" : "D_NET", nodes.net, ff(total));

            std::vector<Conn> conns = conns_of(root, flat, data);
            for (const uint32_t node : nodes.unmatched)
                conns.push_back({node, names[node], !spef::split_node(names[node])});
            std::ranges::stable_sort(conns, {}, &Conn::node);
            const bool located = dbu_per_um && !data.node_x.empty();
            const auto location = [&](uint32_t node) {
                return fmt::format(" *C {} {}", static_cast<double>(data.node_x[node]) / *dbu_per_um, static_cast<double>(data.node_y[node]) / *dbu_per_um);
            };
            std::vector<bool> connected(names.size(), false);
            for (const Conn &conn : conns)
            {
                fmt::print(out, "*{} {} {}{}\n", conn.port ? 'P' : 'I', conn.name, conn.direction, located ? location(conn.node) : "");
                connected[conn.node] = true;
            }
            if (located)
                for (uint32_t node = 0; node < names.size(); ++node)
                    if (!connected[node])
                        fmt::print(out, "*N {}{}\n", names[node], location(node));

            if (reduced)
            {
                // What drives the net: an output pin, or the design's input.
                const auto driver = std::ranges::find_if(conns, [](const Conn &conn) { return conn.direction == (conn.port ? 'I' : 'O'); });
                const Conn *from = driver != conns.end() ? &*driver : conns.empty() ? nullptr : &conns.front();
                fmt::print(out, "*DRIVER {}\n", from ? from->name : names.empty() ? nodes.net + ":1" : names.front());
                if (const DesignData *cell = from && from->pin != FlatConnectivity::none
                                                 ? root.get_design(flat.leaves()[flat.pins()[from->pin].leaf].design)
                                                 : nullptr)
                    fmt::print(out, "*CELL {}\n", spef::escape(cell->name));
                fmt::print(out, "*C2_R1_C1 {} {} {}\n*END\n", ff(*data.c1), *data.r, ff(*data.c2));
                ++counts.nets;
                continue;
            }

            size_t element = 0;
            if (!data.cap_node.empty() || !data.cc_node.empty())
                fmt::print(out, "*CAP\n");
            for (size_t i = 0; i < data.cap_node.size(); ++i)
                fmt::print(out, "{} {} {}\n", ++element, names[data.cap_node[i]], ff(data.cap_farads[i]));
            for (size_t i = 0; i < data.cc_node.size(); ++i)
            {
                const auto other = named.find(data.cc_other[i]);
                if (other == named.end())
                {
                    ++counts.grounded_couplings;
                    fmt::print(out, "{} {} {}\n", ++element, names[data.cc_node[i]], ff(data.cc_farads[i]));
                }
                else
                    fmt::print(out, "{} {} {} {}\n", ++element, names[data.cc_node[i]], not_a_number(other->second.names[data.cc_other_node[i]]),
                               ff(data.cc_farads[i]));
            }

            // Another pin on a node is a node of its own in SPEF: shorted.
            element = 0;
            const auto shorted = [&](const Conn &conn) { return conn.name != names[conn.node]; };
            if (!data.res_a.empty() || std::ranges::any_of(conns, shorted))
                fmt::print(out, "*RES\n");
            for (size_t i = 0; i < data.res_a.size(); ++i)
                fmt::print(out, "{} {} {} {}\n", ++element, names[data.res_a[i]], names[data.res_b[i]], data.res_ohms[i]);
            for (const Conn &conn : conns)
                if (shorted(conn))
                    fmt::print(out, "{} {} {} 0\n", ++element, names[conn.node], conn.name);
            fmt::print(out, "*END\n");
            ++counts.nets;
        }
        return counts;
    }
}
