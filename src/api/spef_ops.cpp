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
#include <map>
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

        // A coupling capacitance, before the other net's object exists.
        struct Coupling
        {
            unsigned int node = 0;
            size_t other = 0; // the other net's index in the file
            unsigned int other_node = 0;
            double farads = 0;
        };

        // One net of the file, matched to the design.
        struct Plan
        {
            Index net = FlatConnectivity::none; // none: skipped
            NetParasiticsData data{};
            std::vector<Coupling> couplings;
            std::vector<std::string> unknown_pins;
            size_t grounded = 0;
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

        // Finds the net, its pins and its ports. `block`: the file
        // describes an Instance, so its ports are that Instance's pins.
        void match(const Root &root, const FlatConnectivity &flat, const NameResolver &names, SchematicId schematic, bool block, const SpefNet &net,
                   Plan &plan)
        {
            const OccurrenceOf<NetId> found = names.net(net.name);
            plan.net = found.id.valid() ? flat.net(found) : FlatConnectivity::none;
            if (plan.net == FlatConnectivity::none)
                return;
            std::vector<unsigned int> pin_nodes, port_nodes;
            std::unordered_set<Index> pins, ports;
            // Whether the node is a port or leaf pin on the net. TAKEN: it
            // is one that another node, spelled differently, already is.
            enum class Match
            {
                YES,
                NO,
                TAKEN
            };
            const auto attach = [&](uint32_t node, bool is_port) {
                const std::string &name = net.nodes[node];
                if (is_port)
                {
                    const PortId port = root.get_port_by_name(schematic, spef::unescape(name));
                    const Index index = port.valid() ? flat.port(port) : FlatConnectivity::none;
                    if (index == FlatConnectivity::none || flat.ports()[index].net != plan.net)
                        return Match::NO;
                    if (!ports.insert(index).second)
                        return Match::TAKEN;
                    plan.data.node_ports.push_back({port, {}});
                    port_nodes.push_back(node);
                    return Match::YES;
                }
                OccurrenceOf<PinId> pin = names.pin(name);
                const Index index = pin.id.valid() ? flat.pin(pin) : FlatConnectivity::none;
                if (index == FlatConnectivity::none || flat.pins()[index].net != plan.net)
                    return Match::NO;
                if (!pins.insert(index).second)
                    return Match::TAKEN;
                plan.data.node_pins.push_back(std::move(pin));
                pin_nodes.push_back(node);
                return Match::YES;
            };
            for (const SpefNet::Conn &conn : net.conns)
                if (!(conn.port && block) && attach(conn.node, conn.port) != Match::YES)
                    plan.unknown_pins.push_back(net.nodes[conn.node]);
            // *CONN is optional: the other nodes that aren't the net's own
            // (`net:3`) may be pins and ports too. *CONN's come first.
            const std::string own = net.name + ":";
            for (auto node = static_cast<uint32_t>(net.conns.size()); node < net.nodes.size(); ++node)
                if (!net.nodes[node].starts_with(own))
                    if (const bool is_port = !spef::split_node(net.nodes[node]); !(is_port && block) && attach(node, is_port) == Match::TAKEN)
                        plan.unknown_pins.push_back(net.nodes[node]);
            plan.data.net = flat.net_occurrence(plan.net);
            plan.data.node_count = static_cast<int>(net.nodes.size());
            plan.data.node_pin_index = pin_nodes;
            plan.data.node_port_index = port_nodes;
        }

        using NodeOwners = std::unordered_map<std::string_view, std::pair<size_t, uint32_t>>;

        // The nodes couplings name (SpefNet::Coupling::other, which the keys
        // refer to): which of the file's nets has each, and its number;
        // nets.size() if none.
        NodeOwners coupled_nodes(const std::vector<SpefNet> &nets, const std::vector<Plan> &plans)
        {
            NodeOwners owners;
            for (const SpefNet &net : nets)
                for (const SpefNet::Coupling &c : net.couplings)
                    owners.try_emplace(c.other, nets.size(), 0);
            if (owners.empty())
                return owners;
            for (size_t i = 0; i < nets.size(); ++i)
                if (plans[i].net != FlatConnectivity::none)
                    for (uint32_t node = 0; node < nets[i].nodes.size(); ++node)
                        if (const auto at = owners.find(nets[i].nodes[node]); at != owners.end() && at->second.first == nets.size())
                            at->second = {i, node};
            return owners;
        }

        // Everything of `net` but its couplings, which wait for the other
        // nets' objects. `block` is the file's Instance's path name.
        void build(SpefNet &net, size_t self, const NodeOwners &owners, size_t net_count, const SpefReadOptions &options, const std::string &block,
                   std::optional<double> dbu, Plan &plan)
        {
            std::vector<unsigned int> res_a, res_b, cap_node;
            std::vector<double> ohms, farads;
            for (const SpefNet::Resistor &r : net.resistors)
            {
                res_a.push_back(r.a);
                res_b.push_back(r.b);
                ohms.push_back(r.ohms * options.scale_res);
            }
            for (const SpefNet::Capacitor &c : net.capacitors)
            {
                cap_node.push_back(c.node);
                farads.push_back(c.farads * options.scale_cap);
            }
            for (const SpefNet::Coupling &c : net.couplings)
            {
                const auto [other, other_node] = owners.at(c.other);
                const double value = c.farads * options.scale_coupling;
                if (other != net_count && other != self)
                {
                    plan.couplings.push_back({c.node, other, other_node, value});
                    continue;
                }
                ++plan.grounded;
                cap_node.push_back(c.node);
                farads.push_back(value);
            }
            NetParasiticsData &data = plan.data;
            data.res_a = res_a;
            data.res_b = res_b;
            data.res_ohms = ohms;
            data.cap_node = cap_node;
            data.cap_farads = farads;
            if (net.reduced)
            {
                data.c1 = net.reduced->near * options.scale_cap;
                data.r = net.reduced->r * options.scale_res;
                data.c2 = net.reduced->far * options.scale_cap;
            }
            if (dbu && !net.locations.empty())
            {
                std::vector<int64_t> xs, ys;
                for (const SpefNet::Location &location : net.locations)
                {
                    xs.push_back(std::llround(location.x * *dbu));
                    ys.push_back(std::llround(location.y * *dbu));
                }
                data.node_x = xs;
                data.node_y = ys;
            }
            // Named from the top, so two placements of a block don't share
            // node names; the block's port is the Instance's pin.
            if (!block.empty())
            {
                for (std::string &name : net.nodes)
                    name = block + (spef::split_node(name) ? '/' : ':') + name;
            }
            data.node_names = std::move(net.nodes);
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
            c.c1 = data.c1;
            c.r = data.r;
            c.c2 = data.c2;
            c.clear_c1 = old.c1 && !data.c1;
            c.clear_r = old.r && !data.r;
            c.clear_c2 = old.c2 && !data.c2;
            return c;
        }

        void set_couplings(NetParasiticsData &data, const std::vector<Coupling> &couplings, const std::vector<NetParasiticsId> &ids)
        {
            std::vector<unsigned int> node, other_node;
            std::vector<double> farads;
            data.cc_other.clear();
            for (const Coupling &c : couplings)
            {
                node.push_back(c.node);
                data.cc_other.push_back(ids[c.other]);
                other_node.push_back(c.other_node);
                farads.push_back(c.farads);
            }
            data.cc_node = node;
            data.cc_other_node = other_node;
            data.cc_farads = farads;
        }

        // The couplings of the corner's other nets to `replaced` ones name
        // nodes that are gone: the capacitance goes to ground, as the file
        // grounds its own to those nets. How many, or an error.
        std::expected<size_t, std::string> ground_stale_couplings(LeHandle &handle, RcCornerId corner, const std::unordered_set<NetParasiticsId> &replaced)
        {
            size_t grounded = 0;
            const std::vector<NetParasiticsId> all = handle.root.get_rc_corner_net_parasitics(corner);
            for (const NetParasiticsId id : all)
            {
                const NetParasiticsData &data = *handle.root.get_net_parasitics(id);
                if (replaced.contains(id) || std::ranges::none_of(data.cc_other, [&](NetParasiticsId other) { return replaced.contains(other); }) ||
                    check_net_parasitics(handle.root, data))
                    continue;
                std::vector<unsigned int> cap_node = data.cap_node.to_vector(), node, other_node;
                std::vector<double> cap_farads = data.cap_farads.to_vector(), farads;
                std::vector<NetParasiticsId> others;
                for (size_t i = 0; i < data.cc_other.size(); ++i)
                    if (replaced.contains(data.cc_other[i]))
                    {
                        cap_node.push_back(data.cc_node[i]);
                        cap_farads.push_back(data.cc_farads[i]);
                        ++grounded;
                    }
                    else
                    {
                        node.push_back(data.cc_node[i]);
                        others.push_back(data.cc_other[i]);
                        other_node.push_back(data.cc_other_node[i]);
                        farads.push_back(data.cc_farads[i]);
                    }
                NetParasiticsChanges c;
                c.cap_node = cap_node;
                c.cap_farads = cap_farads;
                c.cc_node = node;
                c.cc_other = std::move(others);
                c.cc_other_node = other_node;
                c.cc_farads = farads;
                if (const auto updated = update_net_parasitics(handle, id, std::move(c)); !updated)
                    return std::unexpected(updated.error());
            }
            return grounded;
        }

        // Writes the plans' objects: `report`'s corner and counts, or an
        // error, with the step then to be rolled back.
        std::expected<void, std::string> write_objects(LeHandle &handle, const FlatConnectivity &flat, const std::string &corner_name,
                                                       const std::vector<SpefNet> &nets, std::vector<Plan> &plans, SpefReport &report)
        {
            Root &root = handle.root;
            report.corner = root.get_rc_corner_by_name(corner_name);
            if (!report.corner.valid())
            {
                const auto made = create_rc_corner(handle, {.name = corner_name});
                if (!made)
                    return std::unexpected(made.error());
                report.corner = *made;
            }

            // The newest object of a net is the one readers take.
            std::unordered_map<Index, NetParasiticsId> existing;
            for (const NetParasiticsId id : root.get_rc_corner_net_parasitics(report.corner))
                if (const Index net = flat.net(root.get_net_parasitics(id)->net); net != FlatConnectivity::none)
                    existing[net] = id;

            std::vector<NetParasiticsId> ids(plans.size());
            std::unordered_set<NetParasiticsId> replaced;
            std::vector<NetParasiticsData> fresh;
            std::vector<size_t> fresh_plans;
            for (size_t i = 0; i < plans.size(); ++i)
            {
                if (plans[i].net == FlatConnectivity::none)
                    continue;
                plans[i].data.rc_corner = report.corner;
                if (const auto at = existing.find(plans[i].net); at != existing.end())
                {
                    ids[i] = at->second;
                    replaced.insert(at->second);
                    continue;
                }
                fresh.push_back(std::move(plans[i].data));
                fresh_plans.push_back(i);
            }

            if (!replaced.empty())
            {
                const auto grounded = ground_stale_couplings(handle, report.corner, replaced);
                if (!grounded)
                    return std::unexpected(grounded.error());
                report.stale_couplings = *grounded;
            }

            const auto created = create_net_parasitics_batch(handle, std::move(fresh));
            if (!created)
                return std::unexpected(created.error());
            for (size_t k = 0; k < fresh_plans.size(); ++k)
                ids[fresh_plans[k]] = (*created)[k];
            // The batch's undo record retires these objects whole and redo
            // restores them as they were then, so their couplings need no
            // record of their own.
            for (const size_t i : fresh_plans)
            {
                if (plans[i].couplings.empty())
                    continue;
                set_couplings(*root.get_net_parasitics(ids[i]), plans[i].couplings, ids);
                root.note_net_parasitics_changed(ids[i]);
            }
            for (size_t i = 0; i < plans.size(); ++i)
            {
                if (!replaced.contains(ids[i]))
                    continue;
                set_couplings(plans[i].data, plans[i].couplings, ids);
                const NetParasiticsData &old = *root.get_net_parasitics(ids[i]);
                if (const auto updated = update_net_parasitics(handle, ids[i], replacing(old, std::move(plans[i].data))); !updated)
                    return std::unexpected(fmt::format("net {}: {}", nets[i].name, updated.error()));
            }
            root.bump_mutation_version();

            for (size_t i = 0; i < plans.size(); ++i)
                if (ids[i].valid())
                    if (const auto error = check_net_parasitics(root, *root.get_net_parasitics(ids[i])))
                        return std::unexpected(fmt::format("net {}: {}", nets[i].name, *error));
            report.created = fresh_plans.size();
            report.updated = replaced.size();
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
        each_net([&](size_t i) { match(root, flat, names, schematic, !block.empty(), nets[i], plans[i]); });

        SpefReport report;
        Names unknown_nets, repeated_nets, unknown_pins;
        std::unordered_set<Index> seen;
        for (size_t i = 0; i < nets.size(); ++i)
        {
            if (plans[i].net == FlatConnectivity::none)
                unknown_nets.add(nets[i].name);
            else if (!seen.insert(plans[i].net).second)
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
        const std::string source = "spef:" + path;
        each_net([&](size_t i) {
            if (plans[i].net == FlatConnectivity::none)
                return;
            build(nets[i], i, owners, nets.size(), options, block, dbu, plans[i]);
            plans[i].data.source = source;
        });
        for (const Plan &plan : plans)
            report.grounded_couplings += plan.grounded;

        {
            api_detail::OwnStep step(handle, "read_spef");
            if (const auto written = write_objects(handle, flat, options.corner, nets, plans, report); !written)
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
        if (report.stale_couplings)
            spdlog::warn("read_spef: {} coupling capacitance(s) of nets not in the file reached replaced nets, grounded", report.stale_couplings);
        if (report.ignored_inductors || report.ignored_sections)
            spdlog::warn("read_spef: ignored {} inductor(s) and {} physical-net or *DEFINE section(s)", report.ignored_inductors, report.ignored_sections);
        spdlog::info("read_spef: {} net(s) created and {} updated at RC corner {} from '{}'", report.created, report.updated, options.corner, path);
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
            spdlog::warn("write_spef: {} coupling capacitance(s) reach nets not written, grounded", counts.grounded_couplings);
        spdlog::info("write_spef: {} net(s) of RC corner {} written to '{}'", counts.nets, data->name, path);
        return {};
    }
}
