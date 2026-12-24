#include "edit_ops.hpp"

#include "../io/spef_names.hpp"
#include "../io/spef_reader.hpp"
#include "../io/spef_writer.hpp"
#include "api_internal.hpp"
#include "le_handle.hpp"
#include "object_tokens.hpp"

#include <fmt/format.h>
#include <spdlog/spdlog.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace le::edit
{
    namespace
    {
        using Index = FlatConnectivity::Index;

        std::unexpected<std::string> logged(std::string_view command, std::string error)
        {
            spdlog::error("{}: {}", command, error);
            return std::unexpected(std::move(error));
        }

        std::expected<std::string, std::string> read_file(const std::string &path)
        {
            // A directory opens, with a nonsense size.
            std::error_code error;
            if (std::filesystem::is_directory(path, error))
                return std::unexpected(fmt::format("'{}' is a directory", path));
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            const std::streamoff size = in ? static_cast<std::streamoff>(in.tellg()) : -1;
            if (size < 0)
                return std::unexpected(fmt::format("can't read '{}'", path));
            std::string text(static_cast<size_t>(size), '\0');
            in.seekg(0);
            if (!in.read(text.data(), size))
                return std::unexpected(fmt::format("can't read '{}'", path));
            return text;
        }

        std::expected<std::shared_ptr<const FlatConnectivity>, std::string> current_connectivity(const LeHandle &handle)
        {
            const SchematicData *schematic = handle.root.get_schematic(handle.current_schematic_id);
            if (!schematic)
                return std::unexpected("no current Schematic, which nets are named from (set one with current_schematic)");
            return handle.connectivity(schematic->design, {});
        }

        // Finds what SPEF names (spef_names.hpp's form) name below one
        // Schematic. A name is tried whole first, then split at each
        // divider: Instance and Net names may hold a "/" of their own,
        // which files write escaped or not.
        class NameResolver
        {
        public:
            NameResolver(const Root &root, SchematicId start, Occurrence base) : root_(root), start_(start), base_(std::move(base)) {}

            OccurrenceOf<NetId> net(std::string_view name) const
            {
                return find<NetId>(name, [&](SchematicId in, const std::string &leaf) { return root_.get_net_by_name(in, leaf); });
            }
            /// @brief `inst:pin`.
            OccurrenceOf<PinId> pin(std::string_view name) const
            {
                const auto parts = spef::split_node(name);
                if (!parts)
                    return {};
                OccurrenceOf<InstanceId> instance = find<InstanceId>(
                    parts->first, [&](SchematicId in, const std::string &leaf) { return root_.get_instance_by_name(in, leaf); });
                if (!instance.id.valid())
                    return {};
                return {root_.get_pin_by_name(instance.id, spef::unescape(parts->second)), std::move(instance.occurrence)};
            }

        private:
            template <typename IdT, typename ByName>
            OccurrenceOf<IdT> find(std::string_view name, ByName &&by_name) const
            {
                OccurrenceOf<IdT> found{IdT{}, base_};
                walk(start_, name, found, by_name);
                return found;
            }

            template <typename IdT, typename ByName>
            bool walk(SchematicId in, std::string_view name, OccurrenceOf<IdT> &found, const ByName &by_name) const
            {
                if (found.id = by_name(in, spef::unescape(name)); found.id.valid())
                    return true;
                for (size_t i = 0; i < name.size(); ++i)
                {
                    if (name[i] == '\\')
                    {
                        ++i;
                        continue;
                    }
                    if (name[i] != '/')
                        continue;
                    const InstanceId instance = root_.get_instance_by_name(in, spef::unescape(name.substr(0, i)));
                    const InstanceData *data = root_.get_instance(instance);
                    const SchematicId child = data ? root_.get_design_schematic(data->reference_design) : SchematicId{};
                    if (!child.valid())
                        continue;
                    found.occurrence.path.push_back(instance);
                    if (walk(child, name.substr(i + 1), found, by_name))
                        return true;
                    found.occurrence.path.pop_back();
                }
                return false;
            }

            const Root &root_;
            SchematicId start_;
            Occurrence base_;
        };

        constexpr uint32_t kNone = ~uint32_t{0};
        constexpr size_t kNoNet = ~size_t{0};

        // What one file gives of one net. A file describes a scope: the
        // design itself, or one Instance, from its pins inward.
        struct Part
        {
            struct Coupling
            {
                uint32_t node = 0;
                double farads = 0;
                // The other end, in the file being read (a net's index in
                // the file) or in an object already here (unset if its
                // neighbours aren't known). other_node is kNone for one that
                // isn't in the file.
                size_t file_net = kNoNet;
                NetParasiticsId object;
                uint32_t other_node = 0;
            };

            Occurrence scope;
            std::string path; // scope's path_name
            std::string source;
            // The file's sections in it: a net that leaves the scope and
            // comes back is several nets there.
            size_t sections = 1;
            std::vector<std::string> names;
            std::vector<int64_t> x, y; // both empty if not known
            std::vector<std::pair<uint32_t, OccurrenceOf<PinId>>> pins;
            std::vector<std::pair<uint32_t, OccurrenceOf<PortId>>> ports;
            std::vector<SpefNet::Resistor> resistors;
            std::vector<SpefNet::Capacitor> capacitors;
            std::vector<Coupling> couplings;
            std::optional<SpefNet::Reduced> reduced;
            // Nodes that are block pins, where another file's part joins.
            std::vector<uint32_t> block_pins;
            // Each node's number in the object it was split from; none in a
            // part being read.
            std::vector<uint32_t> old_nodes;
            // Each node's number in the joined network (number_nodes).
            std::vector<uint32_t> joined;
        };

        // One net of the file, matched to the design.
        struct Plan
        {
            Index net = FlatConnectivity::none; // none: skipped
            OccurrenceOf<NetId> segment;        // what the file calls it
            size_t target = 0;                  // its Target
            uint32_t first_node = 0;            // where its nodes start in the Target's part
            Part part;
            std::vector<std::string> unknown_pins;
        };

        // One net's object as it will be: the parts other files gave, and
        // the one being read.
        struct Target
        {
            NetParasiticsId id; // invalid: to be made
            Index net = FlatConnectivity::none;
            std::vector<Part> parts;       // by path, so outer scopes come first
            size_t file_part = kNoNet;     // the one being read, if any
            std::vector<uint32_t> renumbered; // the old object's nodes; kNone: gone
            NetParasiticsData data{};
            // data.cc_other, where the other object isn't made yet: a
            // Target's index, else kNoNet.
            std::vector<size_t> cc_targets;
            size_t grounded = 0;
            bool open = false; // a block pin of the read part joins nothing
        };

        // A few of the names a warning counts.
        class Names
        {
        public:
            void add(const std::string &name)
            {
                if (++count_ <= kShown)
                    text_ += (text_.empty() ? "" : ", ") + name;
            }
            size_t count() const { return count_; }
            std::string text() const { return count_ > kShown ? fmt::format("{} and {} more", text_, count_ - kShown) : text_; }

        private:
            static constexpr size_t kShown = 5;
            size_t count_ = 0;
            std::string text_;
        };

        std::string pin_name(const Root &root, const OccurrenceOf<PinId> &pin)
        {
            const PinData &data = *root.get_pin(pin.id);
            return spef::below(spef::path_name(root, pin.occurrence), root.get_instance(data.instance)->name) + ":" + spef::escape(data.name);
        }

        std::string net_name(const Root &root, const FlatConnectivity &flat, Index net)
        {
            const OccurrenceOf<NetId> at = flat.net_occurrence(net);
            return spef::below(spef::path_name(root, at.occurrence), root.get_net(at.id)->name);
        }

        // Finds the net, its pins and its ports, and names the nodes from
        // the current Schematic: two placements of a block don't share
        // names, and a block's port is named as its Instance's pin, which
        // is the name the file above gives it.
        void match(const Root &root, const FlatConnectivity &flat, const NameResolver &names, SchematicId schematic, const std::string &block,
                   const SpefNet &net, Plan &plan)
        {
            plan.segment = names.net(net.name);
            plan.net = plan.segment.id.valid() ? flat.net(plan.segment) : FlatConnectivity::none;
            if (plan.net == FlatConnectivity::none)
                return;
            Part &part = plan.part;
            part.names = net.nodes;
            if (!block.empty())
                for (std::string &name : part.names)
                    name = block + (spef::split_node(name) ? '/' : ':') + name;

            std::unordered_set<Index> pins, ports;
            std::unordered_set<std::string> block_pins;
            // Whether the node is a port, leaf pin or block pin on the net.
            // TAKEN: it is one that another node, spelled differently,
            // already is.
            enum class Match
            {
                YES,
                NO,
                TAKEN
            };
            const auto attach = [&](uint32_t node, bool is_port) {
                const std::string &name = net.nodes[node];
                if (is_port && !block.empty())
                {
                    part.block_pins.push_back(node);
                    return Match::YES;
                }
                if (is_port)
                {
                    const PortId port = root.get_port_by_name(schematic, spef::unescape(name));
                    const Index index = port.valid() ? flat.port(port) : FlatConnectivity::none;
                    if (index == FlatConnectivity::none || flat.ports()[index].net != plan.net)
                        return Match::NO;
                    if (!ports.insert(index).second)
                        return Match::TAKEN;
                    part.ports.emplace_back(node, OccurrenceOf<PortId>{port, {}});
                    return Match::YES;
                }
                OccurrenceOf<PinId> pin = names.pin(name);
                if (!pin.id.valid())
                    return Match::NO;
                std::string spelled = pin_name(root, pin);
                if (const Index index = flat.pin(pin); index != FlatConnectivity::none)
                {
                    if (flat.pins()[index].net != plan.net)
                        return Match::NO;
                    if (!pins.insert(index).second)
                        return Match::TAKEN;
                    part.pins.emplace_back(node, std::move(pin));
                }
                else
                {
                    // An Instance with a Schematic below it.
                    const NetId on = root.get_pin(pin.id)->net;
                    if (!on.valid() || flat.net({on, pin.occurrence}) != plan.net)
                        return Match::NO;
                    if (!block_pins.insert(spelled).second)
                        return Match::TAKEN;
                    part.block_pins.push_back(node);
                }
                part.names[node] = std::move(spelled);
                return Match::YES;
            };
            for (const SpefNet::Conn &conn : net.conns)
                if (attach(conn.node, conn.port) != Match::YES)
                    plan.unknown_pins.push_back(net.nodes[conn.node]);
            // *CONN is optional: the other nodes that aren't the net's own
            // (`net:3`) may be pins and ports too. *CONN's come first.
            const std::string own = net.name + ":";
            for (auto node = static_cast<uint32_t>(net.conns.size()); node < net.nodes.size(); ++node)
                if (!net.nodes[node].starts_with(own) && attach(node, !spef::split_node(net.nodes[node])) == Match::TAKEN)
                    plan.unknown_pins.push_back(net.nodes[node]);
        }

        using NodeOwners = std::unordered_map<std::string_view, std::pair<size_t, uint32_t>>;

        // The nodes couplings name (SpefNet::Coupling::other, which the keys
        // refer to): which of the file's nets has each, and its number;
        // kNoNet if none.
        NodeOwners coupled_nodes(const std::vector<SpefNet> &nets, const std::vector<Plan> &plans)
        {
            NodeOwners owners;
            for (const SpefNet &net : nets)
                for (const SpefNet::Coupling &c : net.couplings)
                    owners.try_emplace(c.other, kNoNet, 0);
            if (owners.empty())
                return owners;
            for (size_t i = 0; i < nets.size(); ++i)
                if (plans[i].net != FlatConnectivity::none)
                    for (uint32_t node = 0; node < nets[i].nodes.size(); ++node)
                        if (const auto at = owners.find(nets[i].nodes[node]); at != owners.end() && at->second.first == kNoNet)
                            at->second = {i, node};
            return owners;
        }

        // The rest of the read part: its elements, scaled, and locations.
        void fill(SpefNet &net, const NodeOwners &owners, const SpefReadOptions &options, std::optional<double> dbu, Part &part)
        {
            part.resistors = std::move(net.resistors);
            for (SpefNet::Resistor &r : part.resistors)
                r.ohms *= options.scale_res;
            part.capacitors = std::move(net.capacitors);
            for (SpefNet::Capacitor &c : part.capacitors)
                c.farads *= options.scale_cap;
            for (const SpefNet::Coupling &c : net.couplings)
            {
                const auto [other, other_node] = owners.at(c.other);
                part.couplings.push_back({.node = c.node,
                                          .farads = c.farads * options.scale_coupling,
                                          .file_net = other,
                                          .object = {},
                                          .other_node = other == kNoNet ? kNone : other_node});
            }
            if (net.reduced)
                part.reduced = SpefNet::Reduced{net.reduced->near * options.scale_cap, net.reduced->r * options.scale_res, net.reduced->far * options.scale_cap};
            // A block's file has its own origin, so its locations aren't kept.
            if (dbu && part.path.empty())
                for (const SpefNet::Location &location : net.locations)
                {
                    part.x.push_back(std::llround(location.x * *dbu));
                    part.y.push_back(std::llround(location.y * *dbu));
                }
        }

        // Adds another section of the same file to its part.
        void append(Part &part, Part section)
        {
            const auto offset = static_cast<uint32_t>(part.names.size());
            const bool located = part.x.size() == part.names.size() && section.x.size() == section.names.size();
            const auto move_to = [](auto &to, auto &from) { to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end())); };
            for (auto &[node, pin] : section.pins)
                node += offset;
            for (auto &[node, port] : section.ports)
                node += offset;
            for (SpefNet::Resistor &r : section.resistors)
                r = {r.a + offset, r.b + offset, r.ohms};
            for (SpefNet::Capacitor &c : section.capacitors)
                c.node += offset;
            for (Part::Coupling &c : section.couplings)
                c.node += offset;
            for (uint32_t &node : section.block_pins)
                node += offset;
            move_to(part.names, section.names);
            move_to(part.pins, section.pins);
            move_to(part.ports, section.ports);
            move_to(part.resistors, section.resistors);
            move_to(part.capacitors, section.capacitors);
            move_to(part.couplings, section.couplings);
            move_to(part.block_pins, section.block_pins);
            move_to(part.x, section.x);
            move_to(part.y, section.y);
            if (!located)
            {
                part.x.clear();
                part.y.clear();
            }
            if (section.reduced)
                part.reduced = section.reduced;
            ++part.sections;
        }

        // Whether `part_*` say how the object divides. Another tool's edit
        // may have left them behind.
        bool has_parts(const NetParasiticsData &data)
        {
            const size_t n = data.part_instances.size();
            const auto starts = [&](const SharedArray<unsigned int> &at, size_t size) {
                if (at.size() != n)
                    return false;
                for (size_t i = 0; i < n; ++i)
                    if (at[i] > size || (i > 0 && at[i] < at[i - 1]))
                        return false;
                return true;
            };
            return n > 0 && data.source.starts_with("spef:") && data.part_sources.size() == n &&
                   starts(data.part_node_start, static_cast<size_t>(data.node_count)) && starts(data.part_res_start, data.res_a.size()) &&
                   starts(data.part_cap_start, data.cap_node.size()) && starts(data.part_cc_start, data.cc_node.size());
        }

        // The object's parts, except `dropped`'s and those of Instances that
        // are gone. An object without part_* is all the design's own.
        std::vector<Part> split(const Root &root, const FlatConnectivity &flat, const NetParasiticsData &data, const Occurrence &dropped)
        {
            const size_t blocks = has_parts(data) ? data.part_instances.size() : 0;
            const auto range = [&](const SharedArray<unsigned int> &starts, size_t k, size_t size) {
                return std::pair<size_t, size_t>{k == 0 ? 0 : starts[k - 1], k < blocks ? starts[k] : size};
            };
            std::vector<Part> parts;
            for (size_t k = 0; k <= blocks; ++k) // 0: the design's own
            {
                const auto [node, node_end] = range(data.part_node_start, k, static_cast<size_t>(data.node_count));
                if (k == 0 && blocks > 0 && node == node_end)
                    continue;
                Part part;
                if (k > 0)
                {
                    part.scope = data.part_instances[k - 1].occurrence;
                    part.scope.path.push_back(data.part_instances[k - 1].id);
                    part.path = spef::path_name(root, part.scope);
                }
                if (part.scope == dropped || flat.hier(part.scope) == FlatConnectivity::none)
                    continue;
                part.source = k == 0 ? data.source : data.part_sources[k - 1];

                // Its own nodes, then those of outer parts it is joined to.
                std::vector<uint32_t> number(static_cast<size_t>(data.node_count), kNone);
                const auto use = [&](uint32_t old) {
                    if (number[old] == kNone)
                    {
                        number[old] = static_cast<uint32_t>(part.old_nodes.size());
                        part.old_nodes.push_back(old);
                        part.names.push_back(data.node_names.empty() ? std::string() : data.node_names[old]);
                        if (!data.node_x.empty())
                        {
                            part.x.push_back(data.node_x[old]);
                            part.y.push_back(data.node_y[old]);
                        }
                    }
                    return number[old];
                };
                for (size_t i = node; i < node_end; ++i)
                    use(static_cast<uint32_t>(i));
                const auto [res, res_end] = range(data.part_res_start, k, data.res_a.size());
                for (size_t i = res; i < res_end; ++i)
                {
                    const uint32_t from = use(data.res_a[i]);
                    part.resistors.push_back({from, use(data.res_b[i]), data.res_ohms[i]});
                }
                const auto [cap, cap_end] = range(data.part_cap_start, k, data.cap_node.size());
                for (size_t i = cap; i < cap_end; ++i)
                    part.capacitors.push_back({use(data.cap_node[i]), data.cap_farads[i]});
                const auto [cc, cc_end] = range(data.part_cc_start, k, data.cc_node.size());
                for (size_t i = cc; i < cc_end; ++i)
                    part.couplings.push_back({.node = use(data.cc_node[i]),
                                              .farads = data.cc_farads[i],
                                              .file_net = kNoNet,
                                              .object = data.cc_other[i],
                                              .other_node = data.cc_other_node[i]});
                for (size_t i = 0; i < data.node_pins.size(); ++i)
                    if (data.node_pin_index[i] >= node && data.node_pin_index[i] < node_end)
                        part.pins.emplace_back(number[data.node_pin_index[i]], data.node_pins[i]);
                for (size_t i = 0; i < data.node_ports.size(); ++i)
                    if (data.node_port_index[i] >= node && data.node_port_index[i] < node_end)
                        part.ports.emplace_back(number[data.node_port_index[i]], data.node_ports[i]);
                if (data.c1 && data.r && data.c2)
                    part.reduced = SpefNet::Reduced{*data.c1, *data.r, *data.c2};
                parts.push_back(std::move(part));
            }
            return parts;
        }

        // Why the net's parts can't be joined, if they can't. `scopes`:
        // every block with RC of its own at the corner. RC that goes inside
        // such a block, from a file extracted flat, would count twice.
        std::optional<std::string> check_joinable(const Root &root, const FlatConnectivity &flat, const std::set<std::vector<InstanceId>> &scopes,
                                                  const Target &target)
        {
            const auto what = [](const Part &part) { return part.path.empty() ? std::string("the design") : part.path; };
            const auto refuse = [&](const Part &outer, const Occurrence &inside) -> std::optional<std::string> {
                for (size_t n = outer.scope.path.size() + 1; n <= inside.path.size(); ++n)
                    if (const std::vector<InstanceId> prefix(inside.path.begin(), inside.path.begin() + static_cast<std::ptrdiff_t>(n)); scopes.contains(prefix))
                        return fmt::format("net {}: the RC of {} ({}) already goes inside {}, which has RC of its own; read a file for {} that stops at {}'s pins, or "
                                           "leave {}'s out",
                                           net_name(root, flat, target.net), what(outer), outer.source, spef::path_name(root, {prefix}), what(outer),
                                           spef::path_name(root, {prefix}), spef::path_name(root, {prefix}));
                return std::nullopt;
            };
            for (const Part &part : target.parts)
            {
                if (part.reduced && (target.parts.size() > 1 || part.sections > 1))
                    return fmt::format("net {}: {}'s RC is a reduced model (*R_NET), which can't be joined to other RC at a block pin",
                                       net_name(root, flat, target.net), what(part));
                if (scopes.empty())
                    continue;
                if (auto error = refuse(part, flat.net_occurrence(target.net).occurrence))
                    return error;
                for (const auto &[node, pin] : part.pins)
                    if (auto error = refuse(part, pin.occurrence))
                        return error;
            }
            return std::nullopt;
        }

        // Numbers the joined network's nodes: part by part, a name an outer
        // part has too being that node.
        void number_nodes(const Root &root, Target &target)
        {
            std::ranges::sort(target.parts, {}, &Part::path);
            uint32_t count = 0;
            std::unordered_map<std::string_view, uint32_t> named;
            const bool several = target.parts.size() > 1;
            for (Part &part : target.parts)
            {
                part.joined.reserve(part.names.size());
                for (const std::string &name : part.names)
                {
                    if (several && !name.empty())
                    {
                        const auto [at, added] = named.try_emplace(name, count);
                        count += added ? 1 : 0;
                        part.joined.push_back(at->second);
                    }
                    else
                        part.joined.push_back(count++);
                }
            }
            target.data.node_count = static_cast<int>(count);
            if (const NetParasiticsData *old = root.get_net_parasitics(target.id))
                target.renumbered.assign(static_cast<size_t>(std::max(old->node_count, 0)), kNone);
            for (const Part &part : target.parts)
                for (size_t i = 0; i < part.old_nodes.size(); ++i)
                    target.renumbered[part.old_nodes[i]] = part.joined[i];
        }

        // The object's data, but for data.cc_other's ids of objects not made
        // yet. Every Target's nodes are numbered.
        void join(const std::vector<Plan> &plans, const std::vector<Target> &targets, const std::unordered_map<NetParasiticsId, size_t> &target_of,
                  size_t self, Target &target)
        {
            NetParasiticsData &data = target.data;
            const auto count = static_cast<size_t>(data.node_count);
            data.node_names.assign(count, {});
            std::vector<unsigned int> pin_nodes, port_nodes, res_a, res_b, cap_node, cc_node, cc_other_node;
            std::vector<double> ohms, cap_farads, cc_farads;
            std::vector<unsigned int> node_start, res_start, cap_start, cc_start;
            std::vector<int64_t> x(count), y(count);
            bool located = true;
            uint32_t next_node = 0;
            for (Part &part : target.parts)
            {
                if (part.path.empty())
                    data.source = part.source;
                else
                {
                    if (data.source.empty())
                        data.source = part.source;
                    Occurrence above = part.scope;
                    above.path.pop_back();
                    data.part_instances.push_back({part.scope.path.back(), std::move(above)});
                    data.part_sources.push_back(part.source);
                    node_start.push_back(next_node);
                    res_start.push_back(static_cast<unsigned int>(res_a.size()));
                    cap_start.push_back(static_cast<unsigned int>(cap_node.size()));
                    cc_start.push_back(static_cast<unsigned int>(cc_node.size()));
                }
                located = located && part.x.size() == part.names.size();
                for (size_t i = 0; i < part.names.size(); ++i)
                {
                    const uint32_t node = part.joined[i];
                    if (node < next_node)
                        continue; // an outer part's
                    next_node = node + 1;
                    data.node_names[node] = part.names[i];
                    if (located)
                    {
                        x[node] = part.x[i];
                        y[node] = part.y[i];
                    }
                }
                for (auto &[node, pin] : part.pins)
                {
                    data.node_pins.push_back(std::move(pin));
                    pin_nodes.push_back(part.joined[node]);
                }
                for (auto &[node, port] : part.ports)
                {
                    data.node_ports.push_back(std::move(port));
                    port_nodes.push_back(part.joined[node]);
                }
                for (const SpefNet::Resistor &r : part.resistors)
                {
                    res_a.push_back(part.joined[r.a]);
                    res_b.push_back(part.joined[r.b]);
                    ohms.push_back(r.ohms);
                }
                for (const SpefNet::Capacitor &c : part.capacitors)
                {
                    cap_node.push_back(part.joined[c.node]);
                    cap_farads.push_back(c.farads);
                }
                for (const Part::Coupling &c : part.couplings)
                {
                    size_t other = kNoNet;
                    uint32_t other_node = kNone;
                    if (c.file_net != kNoNet)
                    {
                        other = plans[c.file_net].target;
                        const Target &t = targets[other];
                        other_node = t.parts[t.file_part].joined[plans[c.file_net].first_node + c.other_node];
                    }
                    else if (const auto at = target_of.find(c.object); at != target_of.end())
                    {
                        other = at->second;
                        if (c.other_node < targets[other].renumbered.size())
                            other_node = targets[other].renumbered[c.other_node];
                    }
                    else
                        other_node = c.other_node; // an object that stays as it is, or unknown neighbours
                    if (other_node == kNone || other == self)
                    {
                        ++target.grounded;
                        cap_node.push_back(part.joined[c.node]);
                        cap_farads.push_back(c.farads);
                        continue;
                    }
                    cc_node.push_back(part.joined[c.node]);
                    data.cc_other.push_back(c.object);
                    target.cc_targets.push_back(other);
                    cc_other_node.push_back(other_node);
                    cc_farads.push_back(c.farads);
                }
                if (part.reduced)
                {
                    data.c1 = part.reduced->near;
                    data.r = part.reduced->r;
                    data.c2 = part.reduced->far;
                }
            }
            if (std::ranges::all_of(data.node_names, &std::string::empty))
                data.node_names.clear();
            if (located)
            {
                data.node_x = x;
                data.node_y = y;
            }
            data.node_pin_index = pin_nodes;
            data.node_port_index = port_nodes;
            data.res_a = res_a;
            data.res_b = res_b;
            data.res_ohms = ohms;
            data.cap_node = cap_node;
            data.cap_farads = cap_farads;
            data.cc_node = cc_node;
            data.cc_other_node = cc_other_node;
            data.cc_farads = cc_farads;
            data.part_node_start = node_start;
            data.part_res_start = res_start;
            data.part_cap_start = cap_start;
            data.part_cc_start = cc_start;

            // Whether the read part's block pins are all another part's too.
            if (target.file_part == kNoNet)
                return;
            const Part &read = target.parts[target.file_part];
            std::unordered_set<uint32_t> others;
            for (const Part &part : target.parts)
                if (&part != &read)
                    others.insert(part.joined.begin(), part.joined.end());
            target.open = std::ranges::any_of(read.block_pins, [&](uint32_t node) { return !others.contains(read.joined[node]); });
        }

        NetParasiticsChanges replacing(const NetParasiticsData &old, NetParasiticsData data)
        {
            NetParasiticsChanges c;
            c.net = std::move(data.net);
            c.source = std::move(data.source);
            c.node_count = data.node_count;
            c.node_pins = std::move(data.node_pins);
            c.node_pin_index = std::move(data.node_pin_index);
            c.node_ports = std::move(data.node_ports);
            c.node_port_index = std::move(data.node_port_index);
            c.node_x = std::move(data.node_x);
            c.node_y = std::move(data.node_y);
            c.node_names = std::move(data.node_names);
            c.res_a = std::move(data.res_a);
            c.res_b = std::move(data.res_b);
            c.res_ohms = std::move(data.res_ohms);
            c.cap_node = std::move(data.cap_node);
            c.cap_farads = std::move(data.cap_farads);
            c.cc_node = std::move(data.cc_node);
            c.cc_other = std::move(data.cc_other);
            c.cc_other_node = std::move(data.cc_other_node);
            c.cc_farads = std::move(data.cc_farads);
            c.part_instances = std::move(data.part_instances);
            c.part_sources = std::move(data.part_sources);
            c.part_node_start = std::move(data.part_node_start);
            c.part_res_start = std::move(data.part_res_start);
            c.part_cap_start = std::move(data.part_cap_start);
            c.part_cc_start = std::move(data.part_cc_start);
            c.c1 = data.c1;
            c.r = data.r;
            c.c2 = data.c2;
            c.clear_c1 = old.c1 && !data.c1;
            c.clear_r = old.r && !data.r;
            c.clear_c2 = old.c2 && !data.c2;
            return c;
        }

        // The objects as they will be after the read: every one with RC in
        // `scope` without it, and the file's nets with theirs. Changes
        // nothing; an error if the parts can't be joined.
        std::expected<std::vector<Target>, std::string> plan_targets(const Root &root, const FlatConnectivity &flat, RcCornerId corner,
                                                                      const Occurrence &scope, std::vector<Plan> &plans)
        {
            std::vector<Target> targets;
            std::unordered_map<Index, size_t> of_net; // each net's newest object, which readers take
            if (corner.valid())
                for (const NetParasiticsId id : root.get_rc_corner_net_parasitics(corner))
                {
                    const NetParasiticsData &data = *root.get_net_parasitics(id);
                    // One of another design keeps what it has. A malformed
                    // one, which readers ignore, counts as the design's own.
                    const Index net = flat.net(data.net);
                    const bool malformed = check_net_parasitics(root, data).has_value();
                    if (net == FlatConnectivity::none || (malformed && !scope.empty()))
                        continue;
                    of_net[net] = targets.size();
                    targets.push_back({.id = id, .net = net, .parts = malformed ? std::vector<Part>{} : split(root, flat, data, scope)});
                }
            for (Plan &plan : plans)
            {
                if (plan.net == FlatConnectivity::none)
                    continue;
                const auto [at, added] = of_net.try_emplace(plan.net, targets.size());
                if (added)
                    targets.push_back({.id = {}, .net = plan.net});
                plan.target = at->second;
                std::vector<Part> &parts = targets[plan.target].parts;
                if (const auto same = std::ranges::find(parts, scope, &Part::scope); same != parts.end())
                {
                    plan.first_node = static_cast<uint32_t>(same->names.size());
                    append(*same, std::move(plan.part));
                }
                else
                    parts.push_back(std::move(plan.part));
            }

            std::set<std::vector<InstanceId>> scopes;
            for (const Target &target : targets)
                for (const Part &part : target.parts)
                    if (!part.scope.empty())
                        scopes.insert(part.scope.path);
            for (const Target &target : targets)
                if (const auto error = check_joinable(root, flat, scopes, target))
                    return std::unexpected(*error);

            tbb::parallel_for(tbb::blocked_range<size_t>(0, targets.size(), 64), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    number_nodes(root, targets[i]);
            });
            for (const Plan &plan : plans)
                if (plan.net != FlatConnectivity::none)
                {
                    Target &target = targets[plan.target];
                    target.file_part =
                        static_cast<size_t>(std::ranges::find_if(target.parts, [&](const Part &part) { return part.scope == scope; }) - target.parts.begin());
                }
            std::unordered_map<NetParasiticsId, size_t> target_of;
            for (size_t i = 0; i < targets.size(); ++i)
                if (targets[i].id.valid())
                    target_of.emplace(targets[i].id, i);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, targets.size(), 64), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    if (!targets[i].parts.empty())
                        join(plans, targets, target_of, i, targets[i]);
            });
            return targets;
        }

        // Whether an object the file has no part in is as it was: parts are
        // kept or dropped whole, and only couplings to other objects are
        // renumbered.
        bool unchanged(const NetParasiticsData &old, const NetParasiticsData &data)
        {
            return old.node_count == data.node_count && old.part_instances == data.part_instances && old.cap_node == data.cap_node &&
                   old.cc_node == data.cc_node && old.cc_other == data.cc_other && old.cc_other_node == data.cc_other_node;
        }

        // Writes the targets: `report`'s counts, or an error, with the step
        // then to be rolled back.
        std::expected<void, std::string> write_objects(LeHandle &handle, const FlatConnectivity &flat, const std::string &corner_name,
                                                       std::vector<Target> &targets, SpefReport &report)
        {
            Root &root = handle.root;
            if (!report.corner.valid())
            {
                const auto made = create_rc_corner(handle, {.name = corner_name});
                if (!made)
                    return std::unexpected(made.error());
                report.corner = *made;
            }

            std::vector<NetParasiticsData> fresh;
            std::vector<size_t> fresh_targets;
            for (size_t i = 0; i < targets.size(); ++i)
            {
                Target &target = targets[i];
                if (target.parts.empty())
                {
                    if (const auto deleted = delete_net_parasitics(handle, target.id); !deleted)
                        return std::unexpected(deleted.error());
                    ++report.cleared;
                    continue;
                }
                target.data.rc_corner = report.corner;
                target.data.net = flat.net_occurrence(target.net);
                if (target.id.valid())
                    continue;
                // Couplings wait for the ids of the objects they name.
                NetParasiticsData data = target.data;
                data.cc_node = {};
                data.cc_other.clear();
                data.cc_other_node = {};
                data.cc_farads = {};
                data.part_cc_start = {};
                fresh.push_back(std::move(data));
                fresh_targets.push_back(i);
            }
            const auto created = create_net_parasitics_batch(handle, std::move(fresh));
            if (!created)
                return std::unexpected(created.error());
            for (size_t k = 0; k < fresh_targets.size(); ++k)
                targets[fresh_targets[k]].id = (*created)[k];
            for (Target &target : targets)
                for (size_t i = 0; i < target.cc_targets.size(); ++i)
                    if (target.cc_targets[i] != kNoNet)
                        target.data.cc_other[i] = targets[target.cc_targets[i]].id;

            // The batch's undo record retires these objects whole and redo
            // restores them as they were then, so their couplings need no
            // record of their own.
            for (const size_t i : fresh_targets)
            {
                NetParasiticsData &data = *root.get_net_parasitics(targets[i].id);
                data.cc_node = targets[i].data.cc_node;
                data.cc_other = targets[i].data.cc_other;
                data.cc_other_node = targets[i].data.cc_other_node;
                data.cc_farads = targets[i].data.cc_farads;
                data.part_cc_start = targets[i].data.part_cc_start;
                root.note_net_parasitics_changed(targets[i].id);
            }
            std::vector<bool> is_fresh(targets.size(), false);
            for (const size_t i : fresh_targets)
                is_fresh[i] = true;
            for (size_t i = 0; i < targets.size(); ++i)
            {
                Target &target = targets[i];
                if (is_fresh[i] || target.parts.empty())
                    continue;
                const NetParasiticsData &old = *root.get_net_parasitics(target.id);
                if (target.file_part == kNoNet && unchanged(old, target.data))
                    continue;
                report.updated += target.file_part != kNoNet ? 1 : 0;
                if (const auto updated = update_net_parasitics(handle, target.id, replacing(old, target.data)); !updated)
                    return std::unexpected(fmt::format("net {}: {}", net_name(root, flat, target.net), updated.error()));
            }
            root.bump_mutation_version();

            for (const Target &target : targets)
                if (!target.parts.empty())
                    if (const auto error = check_net_parasitics(root, *root.get_net_parasitics(target.id)))
                        return std::unexpected(fmt::format("net {}: {}", net_name(root, flat, target.net), *error));
            report.created = fresh_targets.size();
            return {};
        }
    }

    std::expected<SpefReport, std::string> read_spef(LeHandle &handle, const std::string &path, const SpefReadOptions &options)
    {
        const Root &root = handle.root;
        if (options.corner.empty())
            return logged("read_spef", "an RC corner name is required");
        for (const double scale : {options.scale_res, options.scale_cap, options.scale_coupling})
            if (!std::isfinite(scale) || scale < 0)
                return logged("read_spef", fmt::format("a scale can't be negative or infinite, got {}", scale));
        const auto connectivity = current_connectivity(handle);
        if (!connectivity)
            return logged("read_spef", connectivity.error());
        const FlatConnectivity &flat = **connectivity;

        // The Schematic the file's names start from.
        SchematicId schematic = handle.current_schematic_id;
        Occurrence base;
        if (!options.instance.empty())
        {
            tokens::Lookup lookup{root, handle.current_abstract_id, handle.current_layout_id, handle.current_schematic_id};
            const auto id = tokens::resolve_token(lookup, "instance:" + options.instance, ObjectId(InstanceId{}).index());
            if (!id)
                return logged("read_spef", id.error());
            const InstanceId instance = std::get<InstanceId>(*id);
            base = lookup.occurrence;
            base.path.push_back(instance);
            schematic = root.get_design_schematic(root.get_instance(instance)->reference_design);
            if (!schematic.valid() || flat.hier(base) == FlatConnectivity::none)
                return logged("read_spef", fmt::format("instance {} has no netlist below it", options.instance));
        }
        const std::string block = spef::path_name(root, base);

        std::expected<SpefFile, std::string> file = read_file(path).and_then([&](const std::string &text) { return parse_spef(text, path); });
        if (!file)
            return logged("read_spef", file.error());

        std::vector<SpefNet> &nets = file->nets;
        std::vector<Plan> plans(nets.size());
        const NameResolver names(root, schematic, base);
        const auto each_net = [&](const auto &body) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, nets.size(), 64), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t i = range.begin(); i != range.end(); ++i)
                    body(i);
            });
        };
        each_net([&](size_t i) {
            plans[i].part.scope = base;
            plans[i].part.path = block;
            plans[i].part.source = "spef:" + path;
            match(root, flat, names, schematic, block, nets[i], plans[i]);
        });

        SpefReport report;
        Names unknown_nets, repeated_nets, unknown_pins;
        // Several segments of one net, each at the file's own level, are
        // sections to join. A flat file has one section for all of them, so
        // another name for it, or the same again, is a repeat.
        std::unordered_map<Index, size_t> first;
        std::set<OccurrenceOf<NetId>> segments;
        for (size_t i = 0; i < nets.size(); ++i)
        {
            if (plans[i].net == FlatConnectivity::none)
            {
                unknown_nets.add(nets[i].name);
                continue;
            }
            const auto [at, added] = first.try_emplace(plans[i].net, i);
            if (!added)
                segments.insert(plans[at->second].segment);
            if (!added && (plans[at->second].segment.occurrence != base || plans[i].segment.occurrence != base || !segments.insert(plans[i].segment).second))
            {
                repeated_nets.add(nets[i].name);
                plans[i].net = FlatConnectivity::none;
            }
            else
                for (const std::string &pin : plans[i].unknown_pins)
                    unknown_pins.add(pin);
        }

        const NodeOwners owners = coupled_nodes(nets, plans);
        const std::optional<double> dbu = dbu_per_um(root);
        each_net([&](size_t i) {
            if (plans[i].net != FlatConnectivity::none)
                fill(nets[i], owners, options, dbu, plans[i].part);
        });
        report.corner = root.get_rc_corner_by_name(options.corner);
        std::expected<std::vector<Target>, std::string> targets = plan_targets(root, flat, report.corner, base, plans);
        if (!targets)
            return logged("read_spef", targets.error());
        for (const Target &target : *targets)
        {
            report.grounded_couplings += target.grounded;
            report.open_nets += target.open ? 1 : 0;
        }

        {
            api_detail::OwnStep step(handle, "read_spef");
            if (const auto written = write_objects(handle, flat, options.corner, *targets, report); !written)
            {
                step.fail();
                return logged("read_spef", written.error());
            }
        }

        report.unknown_nets = unknown_nets.count();
        report.repeated_nets = repeated_nets.count();
        report.unknown_pins = unknown_pins.count();
        report.ignored_inductors = file->inductors;
        report.ignored_sections = file->ignored_sections;
        if (report.unknown_nets)
            spdlog::warn("read_spef: {} net(s) aren't in the design, skipped: {}", report.unknown_nets, unknown_nets.text());
        if (report.repeated_nets)
            spdlog::warn("read_spef: {} section(s) name a net an earlier one gave, skipped: {}", report.repeated_nets, repeated_nets.text());
        if (report.unknown_pins)
            spdlog::warn("read_spef: {} connection(s) aren't a leaf pin or port on their net, read as plain nodes: {}", report.unknown_pins,
                         unknown_pins.text());
        if (report.grounded_couplings)
            spdlog::warn("read_spef: {} coupling capacitance(s) reach nets or nodes not in the file, grounded", report.grounded_couplings);
        if (report.ignored_inductors || report.ignored_sections)
            spdlog::warn("read_spef: ignored {} inductor(s) and {} physical-net or *DEFINE section(s)", report.ignored_inductors, report.ignored_sections);
        if (report.open_nets)
            spdlog::info("read_spef: {} net(s) end at a block pin with no RC on its other side yet", report.open_nets);
        spdlog::info("read_spef: {} net(s) created, {} updated and {} cleared at RC corner {} from '{}'", report.created, report.updated, report.cleared,
                     options.corner, path);
        return report;
    }

    std::expected<void, std::string> write_spef(const LeHandle &handle, const std::string &path, RcCornerId corner)
    {
        const Root &root = handle.root;
        if (!corner.valid())
        {
            const auto corners = root.get_rc_corner_ids();
            if (corners.size() != 1)
                return logged("write_spef", corners.empty() ? "there are no RC corners" : "there are several RC corners: name one");
            corner = corners.front();
        }
        const RcCornerData *data = root.get_rc_corner(corner);
        if (!data)
            return logged("write_spef", "the given RC corner does not exist");
        const auto connectivity = current_connectivity(handle);
        if (!connectivity)
            return logged("write_spef", connectivity.error());
        for (const NetParasiticsId id : root.get_rc_corner_net_parasitics(corner))
            if (const auto error = check_net_parasitics(root, *root.get_net_parasitics(id)))
                return logged("write_spef", fmt::format("net_parasitics:{}: {}", tokens::pack(id), *error));

        std::ofstream out(path, std::ios::binary);
        if (!out)
            return logged("write_spef", fmt::format("can't write '{}'", path));
        const SpefWriteCounts counts = le::write_spef(out, root, **connectivity, corner, dbu_per_um(root));
        out.close();
        if (!out)
            return logged("write_spef", fmt::format("writing '{}' failed", path));
        if (counts.skipped)
            spdlog::warn("write_spef: skipped {} network(s) of nets not in the current design", counts.skipped);
        if (counts.grounded_couplings)
            spdlog::warn("write_spef: {} coupling capacitance(s) reach nets not known or not written, grounded", counts.grounded_couplings);
        spdlog::info("write_spef: {} net(s) of RC corner {} written to '{}'", counts.nets, data->name, path);
        return {};
    }
}
