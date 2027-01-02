#include "scene.hpp"

#include "bit_names.hpp"
#include "collapse.hpp"
#include "flat_connectivity.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace le::schematic
{
    namespace
    {
        // The row of a box's title, above its pins, and the margin of an open
        // block's inside where no ports are at its edge.
        constexpr int kTitleRows = 1;
        constexpr int kMargin = 2;

        struct PinRole
        {
            SignalDirection direction = SignalDirection::NONE;
            bool supply = false;
        };

        bool is_supply(const std::optional<SignalUse> &use) { return use == SignalUse::POWER || use == SignalUse::GROUND; }

        // A Pin's own direction, else what its Design says of it.
        PinRole pin_role(const Root &root, DesignId design, const PinData &pin)
        {
            PinRole role;
            if (root.get_design(design))
            {
                const TerminalData *terminal = nullptr;
                if (const AbstractId abstract = root.get_design_abstract(design); root.get_abstract(abstract))
                    terminal = root.get_terminal(root.get_terminal_by_name(abstract, pin.name));
                if (terminal)
                    role = {terminal->direction, is_supply(terminal->use)};
                else if (const SchematicId schematic = root.get_design_schematic(design); root.get_schematic(schematic))
                    if (const PortData *port = root.get_port(root.get_port_by_name(schematic, pin.name)))
                        role = {port->direction, is_supply(port->use)};
            }
            if (pin.direction)
                role.direction = *pin.direction;
            return role;
        }

        bool is_output(SignalDirection direction) { return direction == SignalDirection::OUTPUT || direction == SignalDirection::OUTPUT_TRISTATE; }

        // The value of a one-bit constant as Verilog writes it, else the text.
        std::string constant_text(const std::string &expression)
        {
            if (const std::size_t quote = expression.rfind('\''); quote != std::string::npos && quote + 1 < expression.size())
                return expression.substr(expression.size() - 1);
            return expression;
        }

        const char *value_text(LogicValue value)
        {
            switch (value)
            {
            case LogicValue::ZERO:
                return "0";
            case LogicValue::ONE:
                return "1";
            case LogicValue::X:
                return "x";
            case LogicValue::Z:
                return "z";
            }
            return "";
        }

        class SceneBuilder
        {
        public:
            SceneBuilder(const Root &root, const Contents &contents, const SceneOptions &options) : root_(root), contents_(contents), options_(options) {}

            Scene build()
            {
                if (root_.get_schematic(contents_.top()))
                {
                    add_level({}, contents_.top());
                    set_origins();
                }
                return std::move(scene_);
            }

        private:
            // The signals of a wire's bits, from left to right as names have
            // them: d[7:0] starts with d[7].
            using Bits = std::vector<std::uint32_t>;
            // A pin of a level's graph, and the wire it is on.
            struct End
            {
                Bits bits;
                GridPin at;
                std::vector<std::string> names; // what the symbol calls each bit
            };
            // A tree of buffers. Each set of its outputs that is on one pin, or
            // on several alike, has an output of its own, and is no bus.
            struct Tree
            {
                struct Loads
                {
                    std::vector<End> ends;
                    std::uint32_t first = std::numeric_limits<std::uint32_t>::max(); // symbol
                    SceneNet net;
                };
                BufferTree buffers;
                std::uint32_t node = 0;
                std::map<std::uint32_t, PinId> outputs; // what drives each signal
                std::map<Bits, Loads> loads;            // the signals in order
                // Those that something else drives too, each a wire like others.
                std::map<std::uint32_t, PinId> shared;
            };
            // The Nets that are one signal through `assign`s, once per level.
            struct Signal
            {
                std::vector<NetId> nets;
                NetId name;
                std::string tied_to; // it is a constant or a supply
                bool on_path = false; // drawn on its own
                InstanceId tree; // whose output it is: the first member of a group
            };
            struct Signals
            {
                SchematicId schematic;
                std::vector<Signal> all;
                std::unordered_map<NetId, std::uint32_t> of;
                std::map<InstanceId, Tree> trees; // by a group's first member

                std::uint32_t index_of(const Signal &signal) const { return static_cast<std::uint32_t>(&signal - all.data()); }
            };

            Signal *signal_of(Signals &signals, NetId net) const
            {
                const NetData *data = root_.get_net(net);
                if (!data || data->schematic != signals.schematic)
                    return nullptr;
                if (const auto it = signals.of.find(net); it != signals.of.end())
                    return &signals.all[it->second];
                const std::uint32_t at = static_cast<std::uint32_t>(signals.all.size());
                Signal signal{.nets = {net}};
                signals.of.emplace(net, at);
                const auto add = [&](NetId other)
                {
                    const NetData *joined = root_.get_net(other);
                    if (joined && joined->schematic == signals.schematic && signals.of.emplace(other, at).second)
                        signal.nets.push_back(other);
                };
                for (std::size_t i = 0; i < signal.nets.size(); ++i)
                {
                    const NetId from = signal.nets[i];
                    add(root_.get_net(from)->joined_to);
                    for (const NetId other : root_.get_net_joined_nets(from))
                        add(other);
                }
                std::optional<std::pair<bool, std::string>> best;
                for (const NetId id : signal.nets)
                {
                    const NetData &each = *root_.get_net(id);
                    std::pair<bool, std::string> name{net_ports(root_, id).empty(), each.name};
                    if (!best || name < *best)
                    {
                        best = std::move(name);
                        signal.name = id;
                    }
                    if (each.constant)
                        signal.tied_to = value_text(*each.constant);
                    else if (signal.tied_to.empty() && is_supply(each.use))
                        signal.tied_to = each.use == SignalUse::POWER ? "1" : "0";
                }
                signals.all.push_back(std::move(signal));
                return &signals.all.back();
            }

            int text_width(std::size_t characters) const { return static_cast<int>(std::ceil(static_cast<double>(characters) * options_.character_width)); }

            // A box with its inputs on the left and its outputs on the right.
            void shape_box(SceneSymbol &symbol, GridNode &node) const
            {
                int count[2] = {0, 0};
                std::size_t longest[2] = {0, 0};
                for (const ScenePin &pin : symbol.pins)
                {
                    const int side = pin.side == Side::RIGHT;
                    ++count[side];
                    longest[side] = std::max(longest[side], pin_label(pin).size());
                }
                const int rows = std::max({1, count[0], count[1]});
                int next[2] = {kTitleRows + (rows - count[0]) / 2, kTitleRows + (rows - count[1]) / 2};
                for (ScenePin &pin : symbol.pins)
                    pin.row = next[pin.side == Side::RIGHT]++;
                node.rows = kTitleRows + rows;
                node.width = std::max({6, text_width(symbol.reference.size()) + 2, text_width(longest[0]) + text_width(longest[1]) + 3});
            }

            // Whether what a pin on `side` of a symbol connects to is shown: a
            // driver of its net for an input, a load for an output. A pin that
            // is not known to be an input, such as a pad's or one of a cell
            // that no library describes, may be the driver. The symbol's own
            // members don't count.
            bool pin_is_wired(Signals &signals, const Occurrence &occurrence, const std::vector<InstanceId> &members, NetId net, Side side) const
            {
                const Signal *signal = signal_of(signals, net);
                if (!signal || !signal->tied_to.empty())
                    return false;
                const std::set<InstanceId> &shown = contents_.instances(occurrence);
                for (const NetId each : signal->nets)
                {
                    for (const PortId port : net_ports(root_, each))
                        if ((!occurrence.empty() || contents_.ports().contains(port)) && is_output(root_.get_port(port)->direction) == (side == Side::RIGHT))
                            return true;
                    for (const PinId pin : root_.get_net_pins(each))
                        if (const PinData *data = root_.get_pin(pin); data && shown.contains(data->instance) && !std::ranges::binary_search(members, data->instance))
                            if (const InstanceData *instance = root_.get_instance(data->instance))
                            {
                                const SignalDirection direction = pin_role(root_, instance->reference_design, *data).direction;
                                if (side == Side::LEFT ? direction != SignalDirection::INPUT : !is_output(direction))
                                    return true;
                            }
                }
                return false;
            }

            // The input and the output that a path takes through a cell, as
            // indexes of its pins. Off a path, those of a cell with one wired
            // input and one wired output.
            std::optional<std::pair<std::size_t, std::size_t>> through(const SceneSymbol &symbol, const std::vector<NetId> &nets, const std::unordered_set<PinId> &path,
                                                                       Signals &signals, const Occurrence &occurrence) const
            {
                const bool on_path = std::ranges::any_of(symbol.pins, [&](const ScenePin &pin) { return path.contains(pin.pin); });
                std::optional<std::size_t> found[2];
                for (std::size_t i = 0; i < symbol.pins.size(); ++i)
                {
                    if (!(on_path ? path.contains(symbol.pins[i].pin) : pin_is_wired(signals, occurrence, {symbol.instance}, nets[i], symbol.pins[i].side)))
                        continue;
                    std::optional<std::size_t> &at = found[symbol.pins[i].side == Side::RIGHT];
                    if (at)
                        return std::nullopt;
                    at = i;
                }
                if (!found[0] || !found[1])
                    return std::nullopt;
                return std::pair(*found[0], *found[1]);
            }

            // Puts a box's input across from the output it leads to, so that
            // the path runs straight, where it would climb by the rows between
            // the two. The other inputs keep their order in the rows it leaves.
            static void straighten(SceneSymbol &symbol, std::size_t input, std::size_t output)
            {
                const int row = symbol.pins[output].row;
                std::optional<int> next;
                for (std::size_t i = 0; i < symbol.pins.size(); ++i)
                {
                    if (symbol.pins[i].side == Side::RIGHT)
                        continue;
                    if (!next)
                        next = symbol.pins[i].row;
                    if (i == input)
                        continue;
                    *next += *next == row;
                    symbol.pins[i].row = (*next)++;
                }
                symbol.pins[input].row = row;
            }

            const CellLogic *logic_of(const std::string &cell) const
            {
                if (!options_.logic)
                    return nullptr;
                const auto it = options_.logic->find(cell);
                return it == options_.logic->end() ? nullptr : &it->second;
            }

            void add_drawing(SceneSymbol &symbol, SymbolDrawing drawing)
            {
                symbol.drawing = static_cast<std::uint32_t>(scene_.drawings.size());
                scene_.drawings.push_back(std::move(drawing));
            }

            // A cell drawn as the gates it is. False when it isn't any, or its
            // pins aren't those that its function has.
            bool shape_gates(SceneSymbol &symbol, GridNode &node, const CellLogic &logic, const std::string &through_pin)
            {
                if (logic.kind != CellLogic::Kind::GATES && logic.kind != CellLogic::Kind::MUX)
                    return false;
                GateSymbol gates = draw_gates(logic, through_pin, kTitleRows);
                if (gates.rows.size() != symbol.pins.size() ||
                    !std::ranges::all_of(symbol.pins, [&](const ScenePin &pin) { return gates.rows.contains(pin.name) && (pin.side == Side::RIGHT) == (pin.name == logic.output); }))
                    return false;
                for (ScenePin &pin : symbol.pins)
                    pin.row = gates.rows.at(pin.name);
                node.rows = gates.end_row;
                node.width = std::max(gates.width, text_width(symbol.reference.size()));
                if (node.width > gates.width)
                {
                    const double y = kRowPitch * gates.rows.at(logic.output);
                    gates.drawing.outlines.push_back({{{static_cast<double>(gates.width), y}, {static_cast<double>(node.width), y}}, false});
                }
                add_drawing(symbol, std::move(gates.drawing));
                return true;
            }

            // Marks a box that shape_box has made, and whose pins are where
            // they stay, of a cell with a state.
            void mark_state_box(SceneSymbol &symbol, GridNode &node, const CellLogic &logic)
            {
                if (logic.kind == CellLogic::Kind::GATES || logic.kind == CellLogic::Kind::MUX)
                    return;
                node.width += 2; // the marks
                std::vector<BoxPin> pins;
                for (const ScenePin &pin : symbol.pins)
                    pins.push_back({pin.name, pin_label(pin), pin.side, pin.row});
                add_drawing(symbol, draw_state_box(logic, pins, node.width, node.rows));
            }

            // The cells the path goes through, with the rows it does so at.
            static std::vector<SpineStep> spine(const SceneLevel &level, const std::vector<PinId> &path)
            {
                std::unordered_map<PinId, std::pair<std::uint32_t, const ScenePin *>> at;
                for (std::uint32_t node = 0; node < level.symbols.size(); ++node)
                    if (level.symbols[node].kind != SymbolKind::GROUP || level.symbols[node].is_chain)
                        for (const ScenePin &pin : level.symbols[node].pins)
                            at.emplace(pin.pin, std::pair(node, &pin));
                std::vector<SpineStep> steps;
                for (const PinId id : path)
                {
                    const auto it = at.find(id);
                    if (it == at.end())
                        continue;
                    const auto &[node, pin] = it->second;
                    // Its output, after its input.
                    if (pin->side == Side::RIGHT && !steps.empty() && steps.back().node == node)
                        steps.back().out_row = pin->row;
                    else
                        steps.push_back({node, pin->row, pin->row});
                }
                return steps;
            }

            // The part of `lines`, of one net, between two points on it.
            static std::vector<GridLine> route(const std::vector<GridLine> &lines, const GridPoint &from, const GridPoint &to)
            {
                std::set<GridPoint> ends{from, to};
                for (const GridLine &line : lines)
                {
                    ends.insert(line.a);
                    ends.insert(line.b);
                }
                // Each line in pieces, from one end that lies on it to the next.
                std::map<GridPoint, std::vector<GridPoint>> next;
                for (const GridLine &line : lines)
                {
                    const GridPoint *last = nullptr;
                    for (auto it = ends.lower_bound(line.a); it != ends.end() && *it <= line.b; ++it)
                    {
                        if (it->y < line.a.y || it->y > line.b.y)
                            continue;
                        if (last)
                        {
                            next[*last].push_back(*it);
                            next[*it].push_back(*last);
                        }
                        last = &*it;
                    }
                }
                std::map<GridPoint, GridPoint> came_from{{to, to}};
                std::vector<GridPoint> queue{to};
                for (std::size_t i = 0; i < queue.size() && !came_from.contains(from); ++i)
                    for (const GridPoint &point : next[queue[i]])
                        if (came_from.emplace(point, queue[i]).second)
                            queue.push_back(point);
                std::vector<GridLine> pieces;
                if (came_from.contains(from))
                    for (GridPoint at = from; at != to; at = came_from.at(at))
                        pieces.push_back({std::min(at, came_from.at(at)), std::max(at, came_from.at(at))});
                return pieces;
            }

            // Marks what the path takes of each net in a laid out level. It
            // goes into a block, and out of it, by a port's symbol.
            void trace_path(SceneLevel &level) const
            {
                std::unordered_map<PinId, GridPin> pins;
                std::unordered_map<std::string, GridPin> ports;
                for (std::uint32_t node = 0; node < level.symbols.size(); ++node)
                    for (const ScenePin &pin : level.symbols[node].pins)
                    {
                        const GridPin at{node, pin.side, pin.row};
                        if (level.symbols[node].port.valid())
                            ports.emplace(pin.name, at);
                        else if (level.symbols[node].kind != SymbolKind::GROUP || level.symbols[node].is_chain)
                            pins.emplace(pin.pin, at);
                    }
                const auto find = [&](const OccurrenceOf<PinId> &pin) -> std::optional<GridPin>
                {
                    if (pin.occurrence == level.occurrence)
                    {
                        const auto it = pins.find(pin.id);
                        return it == pins.end() ? std::nullopt : std::optional(it->second);
                    }
                    const PinData *data = root_.get_pin(pin.id);
                    if (!data || level.occurrence.empty() || level.occurrence.path.back() != data->instance ||
                        !std::ranges::equal(pin.occurrence.path, std::span(level.occurrence.path).first(level.occurrence.path.size() - 1)))
                        return std::nullopt;
                    const auto it = ports.find(data->name);
                    return it == ports.end() ? std::nullopt : std::optional(it->second);
                };
                const auto point = [&](const GridPin &pin)
                {
                    const GridPoint at = level.layout.nodes[pin.node];
                    return GridPoint{at.x + (pin.side == Side::RIGHT ? level.graph.nodes[pin.node].width : 0), at.y + kRowPitch * pin.row};
                };
                const std::vector<OccurrenceOf<PinId>> &path = contents_.path();
                for (std::size_t i = 0; i + 1 < path.size(); ++i)
                {
                    const std::optional<GridPin> from = find(path[i]);
                    const std::optional<GridPin> to = from && from->side == Side::RIGHT ? find(path[i + 1]) : std::nullopt;
                    if (!to || to->side != Side::LEFT)
                        continue;
                    for (std::size_t n = 0; n < level.nets.size(); ++n)
                    {
                        const std::vector<GridPin> &on = level.graph.nets[n].pins;
                        if (std::ranges::find(on, *from) == on.end() || std::ranges::find(on, *to) == on.end())
                            continue;
                        const std::vector<GridLine> pieces = route(level.layout.nets[n].lines, point(*from), point(*to));
                        level.nets[n].on_path.insert(level.nets[n].on_path.end(), pieces.begin(), pieces.end());
                    }
                }
            }

            // One symbol for several Instances. A pin name has a pin for each
            // net wired to something else shown, and one for the others
            // together, on no net: a reset that nothing shown drives would
            // only tie the groups to each other. What one tree of buffers drives
            // has one pin: `several` has all of its nets, by the pin's index.
            void merge_group(SceneSymbol &symbol, std::vector<NetId> &nets, std::map<std::size_t, std::vector<NetId>> &several, const std::vector<InstanceId> &members, Signals &signals, const Occurrence &occurrence) const
            {
                struct Name
                {
                    std::map<std::pair<NetId, std::string>, ScenePin> on; // by net, or what it is tied to
                    std::map<std::pair<NetId, std::string>, std::vector<NetId>> nets;
                    std::map<std::pair<NetId, std::string>, std::vector<std::string>> bits; // such as D[3]
                };
                std::vector<std::pair<std::string, Name>> names;
                std::unordered_map<std::string, std::size_t> found;
                std::set<std::string> buses; // the members are bits of
                for (const InstanceId member : members)
                {
                    const std::optional<BitName> bit = bit_name(root_.get_instance(member)->name, true);
                    buses.insert(bit ? bit->base : "");
                }
                const bool is_bus = buses.size() == 1 && !buses.contains("");
                const std::set<PinId> taken = is_bus ? merge_members(symbol, nets, members, signals, occurrence) : std::set<PinId>{};
                for (const InstanceId member : members)
                {
                    const std::optional<BitName> bit = bit_name(root_.get_instance(member)->name, true);
                    SceneSymbol each{.instance = member};
                    std::vector<NetId> each_nets;
                    add_pins(each, each_nets);
                    for (std::size_t i = 0; i < each.pins.size(); ++i)
                    {
                        ScenePin &pin = each.pins[i];
                        if (taken.contains(pin.pin))
                            continue;
                        const auto [it, added] = found.emplace((pin.side == Side::RIGHT ? ">" : "<") + pin.name, names.size());
                        if (added)
                            names.push_back({pin.name, {}});
                        Name &name = names[it->second].second;
                        const Signal *signal = signal_of(signals, each_nets[i]);
                        const std::string tied_to = signal && !signal->tied_to.empty() ? signal->tied_to : pin.tied_to;
                        std::pair<NetId, std::string> key{signal && tied_to.empty() ? signal->name : NetId{}, tied_to};
                        if (signal && signal->tree.valid() && pin.side == Side::LEFT)
                            key.first = signals.all[signals.trees.at(signal->tree).outputs.begin()->first].name;
                        const auto [on, first] = name.on.try_emplace(key, pin);
                        if (!first)
                            ++on->second.count;
                        if (std::vector<NetId> &of_pin = name.nets[key]; first || (signal && signal->tree.valid() && of_pin.back() != each_nets[i]))
                            of_pin.push_back(each_nets[i]);
                        name.bits[key].push_back(pin.name + "[" + std::to_string(bit ? bit->index : 0) + "]");
                    }
                }
                for (auto &[text, name] : names)
                {
                    const std::size_t first_pin = symbol.pins.size();
                    const auto named = [&](ScenePin &pin, const std::vector<std::string> &bits)
                    {
                        if (is_bus)
                            pin.member = range_name(bits).substr(pin.name.size());
                    };
                    std::vector<std::string> other_bits;
                    std::optional<ScenePin> others;
                    for (const auto &[key, pin] : name.on)
                    {
                        const bool all_tied = name.on.size() == 1 && !key.second.empty();
                        if (!all_tied && !(key.first.valid() && pin_is_wired(signals, occurrence, members, key.first, pin.side)))
                        {
                            if (others)
                                others->count += pin.count;
                            else
                                others = pin;
                            other_bits.insert(other_bits.end(), name.bits.at(key).begin(), name.bits.at(key).end());
                            continue;
                        }
                        symbol.pins.push_back(pin);
                        named(symbol.pins.back(), name.bits.at(key));
                        nets.push_back(name.nets.at(key).front());
                        if (name.nets.at(key).size() > 1)
                            several.emplace(nets.size() - 1, std::move(name.nets.at(key)));
                    }
                    if (others)
                    {
                        others->tied_to.clear();
                        symbol.pins.push_back(*std::move(others));
                        named(symbol.pins.back(), other_bits);
                        nets.push_back({});
                    }
                    // One for all of them needs no bits.
                    if (symbol.pins.size() == first_pin + 1 && symbol.pins.back().count > 1)
                        symbol.pins.back().member.clear();
                }
            }

            // An Instance's pins, but its supplies', and the Net of each.
            void add_pins(SceneSymbol &symbol, std::vector<NetId> &nets) const
            {
                const InstanceData &data = *root_.get_instance(symbol.instance);
                for (const PinId pin : root_.get_instance_pins(symbol.instance))
                {
                    const PinData &pin_data = *root_.get_pin(pin);
                    const PinRole role = pin_role(root_, data.reference_design, pin_data);
                    if (role.supply)
                        continue;
                    const bool on_net = root_.get_net(pin_data.net) != nullptr;
                    symbol.pins.push_back({.side = is_output(role.direction) ? Side::RIGHT : Side::LEFT,
                                           .pin = pin,
                                           .name = pin_data.name,
                                           .tied_to = on_net ? "" : constant_text(pin_data.raw_expression.value_or(""))});
                    nets.push_back(pin_data.net);
                }
            }

            // Whether an open block's port leads to anything shown inside.
            bool port_is_used(Signals &signals, const Occurrence &occurrence, PortId port) const
            {
                const Signal *signal = signal_of(signals, port_net(root_, port));
                if (!signal)
                    return false;
                std::size_t ports = 0;
                const std::set<InstanceId> &shown = contents_.instances(occurrence);
                for (const NetId net : signal->nets)
                {
                    for (const PinId pin : root_.get_net_pins(net))
                        if (const PinData *data = root_.get_pin(pin); data && shown.contains(data->instance))
                            return true;
                    ports += net_ports(root_, net).size();
                }
                return ports > 1;
            }

            bool is_open(const Occurrence &occurrence, InstanceId instance) const { return contents_.is_open({instance, occurrence}) && inside(root_, instance).valid(); }

            // Whether a Schematic has the bus `base` as [0:7], not [7:0].
            bool ascends(SchematicId schematic, const std::string &base) const
            {
                if (!root_.get_schematic(schematic))
                    return false;
                if (const PortBusData *ports = root_.get_port_bus(root_.get_port_bus_by_name(schematic, base)))
                    return ports->msb < ports->lsb;
                const NetBusData *nets = root_.get_net_bus(root_.get_net_bus_by_name(schematic, base));
                return nets && nets->msb < nets->lsb;
            }

            // Whether a pin on `net` can be one of a bus's.
            bool takes_bit(Signals &signals, NetId net) const
            {
                const Signal *signal = signal_of(signals, net);
                return signal && signal->tied_to.empty() && !signal->on_path && !signal->tree.valid();
            }

            // The bits of a register have one pin for each name whose nets
            // differ, its bits from left to right. Not for what controls the
            // register: how many clocks it has is to be seen. Returns the
            // members' pins that are in them.
            std::set<PinId> merge_members(SceneSymbol &symbol, std::vector<NetId> &nets, const std::vector<InstanceId> &members, Signals &signals, const Occurrence &occurrence) const
            {
                struct Bit
                {
                    unsigned index = 0;
                    ScenePin pin;
                    NetId net;
                };
                std::map<std::pair<Side, std::string>, std::vector<Bit>> buses;
                bool up = false; // as the nets of most such names are
                for (const InstanceId member : members)
                {
                    const InstanceData &data = *root_.get_instance(member);
                    const DesignData *design = root_.get_design(data.reference_design);
                    const CellLogic *logic = design ? logic_of(design->name) : nullptr;
                    SceneSymbol each{.instance = member};
                    std::vector<NetId> each_nets;
                    add_pins(each, each_nets);
                    for (std::size_t i = 0; i < each.pins.size(); ++i)
                    {
                        const std::string &name = each.pins[i].name;
                        if (!takes_bit(signals, each_nets[i]) || (logic && (name == logic->clock || logic->sets.contains(name) || logic->resets.contains(name))))
                            continue;
                        const unsigned index = bit_name(data.name, true)->index;
                        if (const auto bit = bit_name(root_.get_net(each_nets[i])->name); bit && bit->index == index)
                            up |= ascends(signals.schematic, bit->base);
                        buses[{each.pins[i].side, name}].push_back({index, each.pins[i], each_nets[i]});
                    }
                }
                std::set<PinId> taken;
                for (auto &[key, bits] : buses)
                {
                    std::set<std::uint32_t> different;
                    for (const Bit &bit : bits)
                        different.insert(signals.index_of(*signal_of(signals, bit.net)));
                    if (different.size() < 2)
                        continue;
                    std::ranges::stable_sort(bits, [&](const Bit &a, const Bit &b) { return up ? a.index < b.index : a.index > b.index; });
                    ScenePin pin = bits.front().pin;
                    pin.count = static_cast<std::uint32_t>(bits.size());
                    std::vector<std::string> names;
                    bool wired = false;
                    for (const Bit &bit : bits)
                    {
                        taken.insert(bit.pin.pin);
                        pin.bits.push_back(bit.pin.pin);
                        names.push_back(pin.name + "[" + std::to_string(bit.index) + "]");
                        wired = wired || pin_is_wired(signals, occurrence, members, bit.net, pin.side);
                    }
                    pin.member = bits_name(names).substr(pin.name.size());
                    symbol.pins.push_back(std::move(pin));
                    nets.push_back(wired ? bits.front().net : NetId{});
                }
                return taken;
            }

            // Makes the pins that are bits of a bus one, those tied to the same
            // constant one, and those on no net. The path's stay.
            void merge_bits(SceneSymbol &symbol, std::vector<NetId> &nets, Signals &signals) const
            {
                std::map<std::tuple<Side, std::string, bool, std::string>, std::vector<std::pair<unsigned, std::size_t>>> buses;
                for (std::size_t i = 0; i < symbol.pins.size(); ++i)
                    if (const std::optional<BitName> bit = bit_name(symbol.pins[i].name))
                    {
                        const Signal *signal = signal_of(signals, nets[i]);
                        if (!signal || (!signal->on_path && !signal->tree.valid()))
                            buses[{symbol.pins[i].side, bit->base, signal && signal->tied_to.empty(), signal ? signal->tied_to : symbol.pins[i].tied_to}].emplace_back(bit->index, i);
                    }
                const SchematicId below = root_.get_design_schematic(root_.get_instance(symbol.instance)->reference_design);
                std::vector<bool> gone(symbol.pins.size());
                for (auto &[key, bits] : buses)
                {
                    if (bits.size() < 2)
                        continue;
                    std::ranges::sort(bits);
                    const std::size_t at = bits.front().second;
                    if (!ascends(below, std::get<1>(key)))
                        std::ranges::reverse(bits);
                    ScenePin one = symbol.pins[bits.front().second];
                    std::vector<std::string> names;
                    for (const auto &[index, pin] : bits)
                    {
                        names.push_back(symbol.pins[pin].name);
                        one.bits.push_back(symbol.pins[pin].pin);
                        gone[pin] = true;
                    }
                    one.name = bits_name(names);
                    nets[at] = nets[bits.front().second];
                    symbol.pins[at] = std::move(one);
                    gone[at] = false;
                }
                std::size_t kept = 0;
                for (std::size_t i = 0; i < gone.size(); ++i)
                    if (!gone[i])
                    {
                        if (kept != i)
                            symbol.pins[kept] = std::move(symbol.pins[i]);
                        nets[kept++] = nets[i];
                    }
                symbol.pins.resize(kept);
                nets.resize(kept);
            }

            // Draws the level's nets: one for each different `bits` of its ends,
            // and a BUS_TAP where wires part from a bus or make one.
            //
            // Each signal that is in a bus has one that it comes from: one that
            // is driven as a bus if there is any, else the largest. An end with
            // other bits than that bus gets them from taps of the buses they
            // come from, and from the wires of single signals.
            void connect(SceneLevel &level, Signals &signals, std::vector<End> &ends, const Occurrence &occurrence, const std::unordered_set<PinId> &left_out) const
            {
                struct Part
                {
                    Bits bits;
                    std::string name;
                };
                struct Bus
                {
                    Bits bits;
                    std::vector<std::string> names; // as its driver, else its first end, calls them
                    bool driven = false;
                    std::vector<Part> parting, making;
                };
                std::vector<Bus> buses;
                std::map<Bits, std::size_t> bus_of;
                std::vector<char> is_single(signals.all.size()), is_driven(signals.all.size());
                for (End &end : ends)
                {
                    // One signal on all bits is one wire.
                    if (std::ranges::all_of(end.bits, [&](std::uint32_t bit) { return bit == end.bits.front(); }))
                        end.bits.resize(1);
                    const bool drives = end.at.side == Side::RIGHT;
                    if (end.bits.size() == 1)
                    {
                        is_single[end.bits.front()] = 1;
                        is_driven[end.bits.front()] |= drives;
                        continue;
                    }
                    const auto [it, added] = bus_of.emplace(end.bits, buses.size());
                    if (added)
                        buses.push_back({.bits = end.bits, .names = end.names});
                    Bus &bus = buses[it->second];
                    if (drives && !bus.driven)
                        bus.names = end.names;
                    bus.driven |= drives;
                }

                // The bus that each signal comes from.
                constexpr std::size_t kNone = static_cast<std::size_t>(-1);
                std::vector<std::size_t> order(buses.size()), home(signals.all.size(), kNone);
                std::iota(order.begin(), order.end(), std::size_t{0});
                std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b)
                                         { return std::pair(buses[a].driven, buses[a].bits.size()) > std::pair(buses[b].driven, buses[b].bits.size()); });
                for (const std::size_t bus : order)
                    for (const std::uint32_t bit : buses[bus].bits)
                        if (home[bit] == kNone)
                            home[bit] = bus;

                const auto net_names = [&](const Bits &bits)
                {
                    std::vector<std::string> names;
                    for (const std::uint32_t bit : bits)
                        names.push_back(root_.get_net(signals.all[bit].name)->name);
                    return names;
                };
                const auto of_one_bus = [&](const std::vector<std::string> &names)
                {
                    const std::optional<BitName> first = bit_name(names.front());
                    return first && std::ranges::all_of(names, [&](const std::string &name)
                                                        {
                                                            const std::optional<BitName> bit = bit_name(name);
                                                            return bit && bit->base == first->base;
                                                        });
                };
                const auto called = [](const Bus &bus, const std::vector<std::size_t> &places)
                {
                    std::vector<std::string> names;
                    for (const std::size_t place : places)
                        names.push_back(bus.names[place]);
                    return names;
                };
                const auto single = [](Bits bits)
                {
                    if (std::ranges::all_of(bits, [&](std::uint32_t bit) { return bit == bits.front(); }))
                        bits.resize(1);
                    return bits;
                };
                // Named by the nets, when these are of one bus, else by what the
                // bus's end calls its bits.
                const auto part_from = [&](Bus &bus, const Bits &bits)
                {
                    if (std::ranges::any_of(bus.parting, [&](const Part &part) { return part.bits == bits; }))
                        return;
                    std::vector<std::string> names = net_names(bits);
                    if (!of_one_bus(names))
                    {
                        std::vector<std::size_t> places;
                        for (const std::uint32_t bit : bits)
                            places.push_back(static_cast<std::size_t>(std::ranges::find(bus.bits, bit) - bus.bits.begin()));
                        names = called(bus, places);
                    }
                    bus.parting.push_back({bits, bits_name(names)});
                };
                // `bits` go to `places` of `bus`: named by what its end calls
                // these, with the nets where their numbers are others.
                const auto make_of = [&](Bus &bus, const Bits &bits, const std::vector<std::size_t> &places)
                {
                    std::string name = bits_name(called(bus, places));
                    Bits all;
                    for (const std::size_t place : places)
                        all.push_back(bus.bits[place]);
                    if (const std::vector<std::string> nets = net_names(all); of_one_bus(nets))
                    {
                        const std::string net = bits_name(nets);
                        name = net.substr(net.rfind('[')) == name.substr(std::min(name.rfind('['), name.size())) ? net : name + "=" + net;
                    }
                    (bus.driven ? bus.parting : bus.making).push_back({bits, name});
                };

                for (std::size_t b = 0; b < buses.size(); ++b)
                {
                    Bus &bus = buses[b];
                    std::map<std::size_t, std::vector<std::size_t>> from; // places, by the bus they come from
                    for (std::size_t place = 0; place < bus.bits.size(); ++place)
                        if (home[bus.bits[place]] != b)
                            from[home[bus.bits[place]]].push_back(place);
                    for (const auto &[source, places] : from)
                    {
                        Bits bits;
                        for (const std::size_t place : places)
                            bits.push_back(bus.bits[place]);
                        bits = single(std::move(bits));
                        if (bits.size() == 1)
                            is_single[bits.front()] = 1;
                        else if (bits != buses[source].bits)
                            part_from(buses[source], bits);
                        if (bits != bus.bits)
                            make_of(bus, bits, places);
                    }
                }
                for (std::size_t b = 0; b < buses.size(); ++b)
                {
                    Bus &bus = buses[b];
                    std::map<std::uint32_t, std::vector<std::size_t>> places;
                    for (std::size_t place = 0; place < bus.bits.size(); ++place)
                        if (home[bus.bits[place]] == b && is_single[bus.bits[place]])
                            places[bus.bits[place]].push_back(place);
                    for (const auto &[bit, at] : places)
                        if (!bus.driven && is_driven[bit])
                            make_of(bus, {bit}, at);
                        else
                            part_from(bus, {bit});
                }

                for (const Bus &bus : buses)
                    for (const bool parts : {true, false})
                        if (!(parts ? bus.parting : bus.making).empty())
                            add_tap(level, ends, bus.bits, parts ? bus.parting : bus.making, parts);

                std::map<Bits, std::uint32_t> net_of;
                std::vector<char> counted(signals.all.size());
                for (const End &end : ends)
                {
                    const auto [it, added] = net_of.emplace(end.bits, static_cast<std::uint32_t>(level.nets.size()));
                    if (added)
                    {
                        level.nets.push_back(net_named(signals, end.bits));
                        level.graph.nets.emplace_back();
                    }
                    level.graph.nets[it->second].pins.push_back(end.at);
                }
                // What isn't shown of a signal is said where it is driven, if
                // that is in the drawing.
                for (const bool driven : {true, false})
                    for (const auto &[bits, net] : net_of)
                        if (const bool has_driver = std::ranges::any_of(level.graph.nets[net].pins, [&](const GridPin &pin)
                                                                        { return pin.side == Side::RIGHT && level.symbols[pin.node].kind != SymbolKind::BUS_TAP; });
                            has_driver == driven)
                            for (const std::uint32_t bit : std::set<std::uint32_t>(bits.begin(), bits.end()))
                                find_not_shown(level.nets[net], signals.all[bit].nets, occurrence, left_out, !std::exchange(counted[bit], 1));
            }

            SceneNet net_named(const Signals &signals, const Bits &bits) const
            {
                SceneNet net;
                std::vector<std::string> names;
                std::set<std::uint32_t> seen;
                for (const std::uint32_t bit : bits)
                {
                    const Signal &signal = signals.all[bit];
                    names.push_back(root_.get_net(signal.name)->name);
                    if (bits.size() > 1)
                        net.bits.push_back(signal.name);
                    if (!seen.insert(bit).second)
                        continue;
                    const std::size_t first = net.nets.size();
                    net.nets.insert(net.nets.end(), signal.nets.begin(), signal.nets.end());
                    std::swap(net.nets[first], *std::ranges::find(net.nets, signal.name));
                }
                net.net = net.nets.front();
                net.name = bits_name(names);
                return net;
            }

            // The symbol where `parts` leave the bus `bits`, to its right, or
            // make it, to its left: the bus's pin halfway down the other side.
            template <typename Part>
            void add_tap(SceneLevel &level, std::vector<End> &ends, const Bits &bits, const std::vector<Part> &parts, bool leave) const
            {
                const std::uint32_t node = static_cast<std::uint32_t>(level.symbols.size());
                const Side bus_side = leave ? Side::LEFT : Side::RIGHT;
                const Side part_side = leave ? Side::RIGHT : Side::LEFT;
                const int above = static_cast<int>(parts.size() / 2);
                SceneSymbol symbol{.kind = SymbolKind::BUS_TAP};
                symbol.pins.push_back({.side = bus_side, .row = above, .count = static_cast<std::uint32_t>(bits.size())});
                ends.push_back({bits, {node, bus_side, above}, {}});
                std::vector<const Part *> sorted;
                for (const Part &part : parts)
                    sorted.push_back(&part);
                const auto place = [&](const Part *part) { return std::ranges::find(bits, part->bits.front()) - bits.begin(); };
                std::ranges::stable_sort(sorted, {}, place);
                std::size_t longest = 0;
                for (int i = 0; const Part *part : sorted)
                {
                    const int row = i + (i >= above);
                    ++i;
                    longest = std::max(longest, part->name.size());
                    symbol.pins.push_back({.side = part_side, .row = row, .count = static_cast<std::uint32_t>(part->bits.size()), .name = part->name});
                    ends.push_back({part->bits, {node, part_side, row}, {}});
                }
                level.symbols.push_back(std::move(symbol));
                level.graph.nodes.push_back({.width = text_width(longest) + 3, .rows = static_cast<int>(parts.size()) + 1});
            }

            // A register's bits may be cells of several sizes, and some with a
            // set where others have a reset.
            std::optional<CellLogic> logic_of_all(const std::vector<InstanceId> &members) const
            {
                std::optional<CellLogic> all;
                for (const InstanceId member : members)
                {
                    const DesignData *design = root_.get_design(root_.get_instance(member)->reference_design);
                    const CellLogic *logic = design ? logic_of(design->name) : nullptr;
                    if (!logic)
                        return std::nullopt;
                    if (!all)
                        all = *logic;
                    else if (*all != *logic && !add_controls(*all, *logic))
                        return std::nullopt;
                }
                return all;
            }

            // Gives a register the set and reset pins of another, unless a pin
            // of both is marked in only one.
            static bool add_controls(CellLogic &all, const CellLogic &logic)
            {
                if (all.kind != logic.kind || all.clock != logic.clock || (all.kind != CellLogic::Kind::FLOP && all.kind != CellLogic::Kind::LATCH))
                    return false;
                const auto has = [](const CellLogic &cell, const std::string &pin) { return pin == cell.clock || cell.sets.contains(pin) || cell.resets.contains(pin); };
                for (const auto &[from, to] : {std::pair(&std::as_const(all), &logic), std::pair(&logic, &std::as_const(all))})
                    for (const std::string &pin : from->active_low)
                        if (has(*to, pin) && !to->active_low.contains(pin))
                            return false;
                all.sets.insert(logic.sets.begin(), logic.sets.end());
                all.resets.insert(logic.resets.begin(), logic.resets.end());
                all.active_low.insert(logic.active_low.begin(), logic.active_low.end());
                return true;
            }

            void name_group(SceneSymbol &symbol) const
            {
                std::set<std::string> cells;
                std::vector<std::string> names;
                for (const InstanceId member : symbol.members)
                {
                    const InstanceData &data = *root_.get_instance(member);
                    const DesignData *design = root_.get_design(data.reference_design);
                    cells.insert(design ? design->name : data.reference_name.value_or(""));
                    names.push_back(data.name);
                }
                const bool alike = cells.size() == 1 && !cells.begin()->empty();
                symbol.reference = std::to_string(symbol.members.size()) + " " + (alike ? *cells.begin() : "cells");
                symbol.name = range_name(names);
            }

            // Finds the groups that are trees of buffers, and marks the signals
            // they drive. Of those with several signals at their inputs, only
            // one that is all another tree drives is drawn as a tree.
            void find_trees(const std::map<InstanceId, std::vector<InstanceId>> &groups, Signals &signals, const Occurrence &occurrence) const
            {
                if (!options_.logic)
                    return;
                struct Found
                {
                    InstanceId first;
                    BufferTree tree;
                };
                std::map<InstanceId, std::vector<std::pair<Found, Bits>>> waiting; // by the tree before it
                std::vector<Found> ready;
                std::map<std::uint32_t, InstanceId> drives;
                std::vector<std::pair<Found, Bits>> several;
                const auto signals_on = [&](const std::vector<PinId> &pins)
                {
                    Bits bits;
                    for (const PinId pin : pins)
                        if (const Signal *signal = signal_of(signals, root_.get_pin(pin)->net))
                            bits.push_back(signals.index_of(*signal));
                    return bits;
                };
                for (const auto &[first, members] : groups)
                {
                    if (buffer_chain(root_, *options_.logic, members))
                        continue;
                    std::optional<BufferTree> tree = buffer_tree(root_, *options_.logic, members);
                    if (!tree)
                        continue;
                    const Bits outputs = signals_on(tree->outputs);
                    if (outputs.size() != tree->outputs.size() || std::ranges::any_of(outputs, [&](std::uint32_t at) { return !signals.all[at].tied_to.empty() || drives.contains(at); }))
                        continue;
                    for (const std::uint32_t at : outputs)
                        drives.emplace(at, first);
                    const Bits inputs = signals_on(tree->inputs);
                    if (std::set<std::uint32_t>(inputs.begin(), inputs.end()).size() == 1)
                        ready.push_back({first, *std::move(tree)});
                    else
                        several.push_back({{first, *std::move(tree)}, inputs});
                }
                for (auto &[found, inputs] : several)
                {
                    std::set<InstanceId> from;
                    for (const std::uint32_t at : inputs)
                        from.insert(drives.contains(at) ? drives.at(at) : InstanceId{});
                    if (from.size() == 1 && from.begin()->valid())
                        waiting[*from.begin()].emplace_back(std::move(found), std::move(inputs));
                }
                for (std::size_t i = 0; i < ready.size(); ++i)
                {
                    const InstanceId first = ready[i].first;
                    Tree tree{.buffers = std::move(ready[i].tree)};
                    for (const PinId pin : tree.buffers.outputs)
                    {
                        const NetId net = root_.get_pin(pin)->net;
                        const bool is_shared = pin_is_wired(signals, occurrence, groups.at(first), net, Side::LEFT);
                        Signal &signal = *signal_of(signals, net);
                        if (!is_shared)
                            signal.tree = first;
                        (is_shared ? tree.shared : tree.outputs).emplace(signals.index_of(signal), pin);
                    }
                    signals.trees.emplace(first, std::move(tree));
                    if (const auto next = waiting.find(first); next != waiting.end())
                        for (auto &[found, inputs] : next->second)
                            if (std::ranges::all_of(inputs, [&](std::uint32_t at) { return signals.all[at].tree == first; }))
                                ready.push_back(std::move(found));
                }
            }

            // Draws the trees, once all that they drive is known.
            void add_trees(SceneLevel &level, Signals &signals, std::vector<End> &ends, const Occurrence &occurrence, const std::unordered_set<PinId> &left_out)
            {
                const auto inputs_of = [&](const Tree &tree)
                {
                    Bits bits;
                    for (const PinId pin : tree.buffers.inputs)
                        bits.push_back(signals.index_of(*signal_of(signals, root_.get_pin(pin)->net)));
                    std::ranges::sort(bits);
                    bits.erase(std::ranges::unique(bits).begin(), bits.end());
                    return bits;
                };
                for (const auto &[first, tree] : signals.trees)
                    if (const Bits bits = inputs_of(tree); signals.all[bits.front()].tree.valid())
                    {
                        Tree::Loads &loads = signals.trees.at(signals.all[bits.front()].tree).loads[bits];
                        loads.first = std::min(loads.first, tree.node);
                    }
                for (auto &[first, tree] : signals.trees)
                {
                    // The signals that nothing shown is on.
                    Bits others;
                    for (const auto &[signal, pin] : tree.outputs)
                        if (std::ranges::none_of(tree.loads, [&](const auto &loads) { return std::ranges::binary_search(loads.first, signal); }))
                            others.push_back(signal);
                    if (!others.empty())
                        tree.loads[others];
                    std::set<std::uint32_t> counted;
                    std::size_t longest = 0;
                    for (auto &[bits, loads] : tree.loads)
                    {
                        loads.net = net_named(signals, bits);
                        loads.net.of_tree = bits.size() > 1;
                        for (const std::uint32_t bit : bits)
                            find_not_shown(loads.net, signals.all[bit].nets, occurrence, left_out, counted.insert(bit).second);
                        longest = std::max(longest, net_label(loads.net).size());
                    }

                    SceneSymbol &symbol = level.symbols[tree.node];
                    const BufferTree &buffers = tree.buffers;
                    symbol.is_tree = true;
                    symbol.reference = std::to_string(symbol.members.size()) + (buffers.only_inverters ? " inverters" : " buffers");
                    if (buffers.most_levels > 1)
                        symbol.reference += ", " + (buffers.fewest_levels < buffers.most_levels ? std::to_string(buffers.fewest_levels) + " to " : "") + std::to_string(buffers.most_levels) + " levels";
                    const std::string input = root_.get_pin(buffers.inputs.front())->name;
                    GateSymbol drawn = draw_tree(input, buffers.inverts, static_cast<int>(tree.loads.size() + tree.shared.size()), kTitleRows, text_width(longest), text_width(symbol.reference.size()));
                    level.graph.nodes[tree.node].rows = drawn.end_row;
                    level.graph.nodes[tree.node].width = drawn.width;
                    symbol.pins = {{.side = Side::LEFT, .row = drawn.rows.at(input), .pin = buffers.inputs.front(), .count = static_cast<std::uint32_t>(buffers.inputs.size()), .name = input}};
                    add_drawing(symbol, std::move(drawn.drawing));

                    std::vector<std::pair<std::uint32_t, const Bits *>> order;
                    for (const auto &[bits, loads] : tree.loads)
                        order.emplace_back(loads.first, &bits);
                    std::ranges::stable_sort(order, {}, &std::pair<std::uint32_t, const Bits *>::first);
                    int row = kTitleRows;
                    for (const auto &[node, bits] : order)
                    {
                        const PinId pin = tree.outputs.at(bits->front());
                        symbol.pins.push_back({.side = Side::RIGHT, .row = row, .pin = pin, .count = static_cast<std::uint32_t>(bits->size()), .name = root_.get_pin(pin)->name});
                        tree.loads.at(*bits).ends.push_back({*bits, {tree.node, Side::RIGHT, row}, {}});
                        ++row;
                    }
                    for (const auto &[signal, pin] : tree.shared)
                    {
                        symbol.pins.push_back({.side = Side::RIGHT, .row = row, .pin = pin, .name = root_.get_pin(pin)->name});
                        ends.push_back({{signal}, {tree.node, Side::RIGHT, row}, {symbol.pins.back().name}});
                        ++row;
                    }
                }
                for (const auto &[first, tree] : signals.trees)
                {
                    ScenePin &pin = level.symbols[tree.node].pins.front();
                    const Bits bits = inputs_of(tree);
                    const Signal &signal = signals.all[bits.front()];
                    End end{bits, {tree.node, Side::LEFT, pin.row}, {pin.name}};
                    if (!signal.tied_to.empty())
                        pin.tied_to = signal.tied_to;
                    else if (signal.tree.valid())
                        signals.trees.at(signal.tree).loads.at(bits).ends.push_back(std::move(end));
                    else
                        ends.push_back(std::move(end));
                }
            }

            void connect_trees(SceneLevel &level, Signals &signals) const
            {
                for (auto &[first, tree] : signals.trees)
                    for (auto &[bits, loads] : tree.loads)
                    {
                        level.graph.nets.emplace_back();
                        for (const End &end : loads.ends)
                            level.graph.nets.back().pins.push_back(end.at);
                        level.nets.push_back(std::move(loads.net));
                    }
            }

            // A chain of buffers as one, with only the pins at its ends.
            bool shape_chain(SceneSymbol &symbol, std::vector<NetId> &nets, GridNode &box)
            {
                const std::optional<BufferChain> chain = options_.logic ? buffer_chain(root_, *options_.logic, symbol.members) : std::nullopt;
                if (!chain)
                    return false;
                symbol.is_chain = true;
                const PinData &in = *root_.get_pin(chain->input), &out = *root_.get_pin(chain->output);
                symbol.pins = {{.side = Side::LEFT, .pin = chain->input, .name = in.name}, {.side = Side::RIGHT, .pin = chain->output, .name = out.name}};
                nets = {in.net, out.net};
                const CellLogic buffer{.output = out.name,
                                       .gates = {.shape = Gate::Shape::BUFFER, .inverted = chain->inverts, .inputs = {{.shape = Gate::Shape::PIN, .inputs = {}, .pin = in.name}}, .pin = {}}};
                if (in.name != out.name && shape_gates(symbol, box, buffer, in.name))
                    return true;
                shape_box(symbol, box);
                return true;
            }

            // Returns the level's index. Its blocks' levels come after it, but
            // are laid out first, as they say how large the blocks are.
            std::uint32_t add_level(const Occurrence &occurrence, SchematicId schematic)
            {
                const std::uint32_t index = static_cast<std::uint32_t>(scene_.levels.size());
                scene_.levels.emplace_back();
                SceneLevel level{.occurrence = occurrence, .schematic = schematic};
                Signals signals{.schematic = schematic};

                std::vector<End> ends;
                const auto add_end = [&](const std::vector<NetId> &nets, std::uint32_t node, ScenePin &pin, std::vector<std::string> names)
                {
                    End end{.at = {node, pin.side, pin.row}, .names = std::move(names)};
                    for (const NetId net : nets)
                    {
                        const Signal *signal = signal_of(signals, net);
                        if (!signal)
                            return;
                        if (!signal->tied_to.empty())
                        {
                            pin.tied_to = signal->tied_to;
                            return;
                        }
                        end.bits.push_back(signals.index_of(*signal));
                    }
                    if (const InstanceId tree = signals.all[end.bits.front()].tree; tree.valid())
                    {
                        std::ranges::sort(end.bits);
                        end.bits.erase(std::ranges::unique(end.bits).begin(), end.bits.end());
                        Tree::Loads &loads = signals.trees.at(tree).loads[end.bits];
                        loads.first = std::min(loads.first, node);
                        loads.ends.push_back(std::move(end));
                        return;
                    }
                    ends.push_back(std::move(end));
                };

                // Open blocks' pins that aren't shown.
                std::unordered_set<PinId> left_out;

                // Ports first, so that they are where the ordering starts from.
                std::vector<PortId> ports;
                for (const PortId port : root_.get_schematic_ports(schematic))
                    if (const PortData *data = root_.get_port(port); data && !is_supply(data->use))
                        if (occurrence.empty() ? contents_.ports().contains(port) : port_is_used(signals, occurrence, port))
                            ports.push_back(port);
                const std::set<InstanceId> &shown = contents_.instances(occurrence);
                const auto is_here = [&](InstanceId instance)
                {
                    const InstanceData *data = root_.get_instance(instance);
                    return data && data->schematic == schematic && shown.contains(instance);
                };
                std::vector<PinId> path;
                for (const OccurrenceOf<PinId> &pin : contents_.path())
                    if (pin.occurrence == occurrence)
                        path.push_back(pin.id);
                const std::unordered_set<PinId> on_path(path.begin(), path.end());
                for (const PinId pin : path)
                    if (const PinData *data = root_.get_pin(pin))
                        if (Signal *signal = signal_of(signals, data->net))
                            signal->on_path = true;

                // Each group's members that are there, by the first of them,
                // and the others, which it stands for.
                std::map<InstanceId, std::vector<InstanceId>> group_at;
                std::unordered_set<InstanceId> stood_for;
                for (const std::set<InstanceId> &group : contents_.groups(occurrence))
                {
                    std::vector<InstanceId> members;
                    std::ranges::copy_if(group, std::back_inserter(members), is_here);
                    if (members.size() < 2)
                        continue;
                    stood_for.insert(members.begin() + 1, members.end());
                    group_at.emplace(members.front(), std::move(members));
                }
                find_trees(group_at, signals, occurrence);

                // Each port's symbol: itself, or the bits of a bus.
                std::vector<std::vector<PortId>> port_symbols;
                std::map<std::pair<std::string, bool>, std::size_t> of_bus;
                for (const PortId port : ports)
                {
                    const PortData &data = *root_.get_port(port);
                    if (const std::optional<BitName> bit = bit_name(data.name); bit && occurrence.empty() && contents_.joins_buses() && takes_bit(signals, port_net(root_, port)))
                    {
                        const auto [it, first] = of_bus.try_emplace({bit->base, is_output(data.direction)}, port_symbols.size());
                        if (!first)
                        {
                            port_symbols[it->second].push_back(port);
                            continue;
                        }
                    }
                    port_symbols.push_back({port});
                }
                std::vector<std::vector<std::string>> port_names;
                std::size_t longest = 0;
                for (std::vector<PortId> &bits : port_symbols)
                {
                    const auto index = [&](PortId port) { return bit_name(root_.get_port(port)->name)->index; };
                    if (bits.size() > 1)
                    {
                        std::ranges::sort(bits, {}, index);
                        if (!ascends(schematic, bit_name(root_.get_port(bits.front())->name)->base))
                            std::ranges::reverse(bits);
                    }
                    port_names.emplace_back();
                    for (const PortId bit : bits)
                        port_names.back().push_back(root_.get_port(bit)->name);
                    longest = std::max(longest, bits_name(port_names.back()).size());
                }
                for (std::size_t i = 0; i < port_symbols.size(); ++i)
                {
                    const std::vector<PortId> &bits = port_symbols[i];
                    const PortId port = bits.front();
                    const PortData &data = *root_.get_port(port);
                    const bool output = is_output(data.direction);
                    const std::uint32_t node = static_cast<std::uint32_t>(level.symbols.size());
                    SceneSymbol symbol{.kind = output ? SymbolKind::OUTPUT_PORT : SymbolKind::INPUT_PORT, .port = port, .name = bits_name(port_names[i])};
                    if (bits.size() > 1)
                        symbol.ports = bits;
                    symbol.pins.push_back({.side = output ? Side::LEFT : Side::RIGHT, .name = symbol.name});
                    std::vector<NetId> nets;
                    for (const PortId bit : bits)
                        nets.push_back(port_net(root_, bit));
                    add_end(nets, node, symbol.pins.back(), port_names[i]);
                    level.symbols.push_back(std::move(symbol));
                    // All as wide, so that an open block's reach its edge.
                    level.graph.nodes.push_back({.width = text_width(longest) + 2, .rows = 1, .column = output ? Column::LAST : Column::FIRST});
                }

                for (const InstanceId instance : shown)
                {
                    if (!is_here(instance) || stood_for.contains(instance))
                        continue;
                    const InstanceData *data = root_.get_instance(instance);
                    const std::uint32_t node = static_cast<std::uint32_t>(level.symbols.size());
                    const DesignData *design = root_.get_design(data->reference_design);
                    SceneSymbol symbol{.instance = instance, .name = data->name, .reference = design ? design->name : data->reference_name.value_or("")};
                    std::vector<NetId> nets;
                    std::map<std::size_t, std::vector<NetId>> several;
                    const auto group = group_at.find(instance);
                    if (group == group_at.end())
                        add_pins(symbol, nets);
                    if (group == group_at.end() && contents_.joins_buses() && !is_open(occurrence, instance))
                        merge_bits(symbol, nets, signals);

                    GridNode box;
                    const OccurrenceOf<InstanceId> placed{instance, occurrence};
                    if (group != group_at.end())
                    {
                        symbol.kind = SymbolKind::GROUP;
                        symbol.members = group->second;
                        name_group(symbol);
                        if (const auto tree = signals.trees.find(instance); tree != signals.trees.end())
                            tree->second.node = node;
                        else if (!shape_chain(symbol, nets, box))
                        {
                            merge_group(symbol, nets, several, symbol.members, signals, occurrence);
                            shape_box(symbol, box);
                            if (const std::optional<CellLogic> logic = logic_of_all(symbol.members))
                                mark_state_box(symbol, box, *logic);
                        }
                    }
                    else if (const SchematicId below = inside(root_, instance); !below.valid())
                    {
                        const auto line = through(symbol, nets, on_path, signals, occurrence);
                        const CellLogic *logic = logic_of(symbol.reference);
                        if (!logic || !shape_gates(symbol, box, *logic, line ? symbol.pins[line->first].name : std::string()))
                        {
                            shape_box(symbol, box);
                            if (line)
                                straighten(symbol, line->first, line->second);
                            if (logic)
                                mark_state_box(symbol, box, *logic);
                        }
                    }
                    else if (!contents_.is_open(placed))
                    {
                        symbol.kind = SymbolKind::BLOCK;
                        shape_box(symbol, box);
                        if (const auto line = through(symbol, nets, on_path, signals, occurrence))
                            straighten(symbol, line->first, line->second);
                    }
                    else
                    {
                        symbol.kind = SymbolKind::OPEN_BLOCK;
                        Occurrence path = occurrence;
                        path.path.push_back(instance);
                        symbol.level = add_level(path, below);
                        shape_open_block(symbol, nets, box, left_out);
                    }
                    for (std::size_t i = 0; i < symbol.pins.size(); ++i)
                    {
                        ScenePin &pin = symbol.pins[i];
                        if (const auto all = several.find(i); all != several.end())
                        {
                            add_end(all->second, node, pin, {pin.name});
                            continue;
                        }
                        if (pin.bits.empty() || !root_.get_net(nets[i]))
                        {
                            add_end({nets[i]}, node, pin, {pin.name});
                            continue;
                        }
                        std::vector<NetId> on;
                        std::vector<std::string> names;
                        for (const PinId bit : pin.bits)
                        {
                            const PinData &data = *root_.get_pin(bit);
                            on.push_back(data.net);
                            names.push_back(pin.count > 1 ? data.name + "[" + std::to_string(bit_name(root_.get_instance(data.instance)->name, true)->index) + "]" : data.name);
                        }
                        add_end(on, node, pin, std::move(names));
                    }
                    level.symbols.push_back(std::move(symbol));
                    level.graph.nodes.push_back(box);
                }

                add_trees(level, signals, ends, occurrence, left_out);
                connect(level, signals, ends, occurrence, left_out);
                connect_trees(level, signals);
                level.graph.spine = spine(level, path);
                GridOptions grid = options_.grid;
                grid.one_group = !occurrence.empty();
                level.layout = lay_out(level.graph, grid);
                trace_path(level);
                scene_.levels[index] = std::move(level);
                return index;
            }

            // Notes on `on` what isn't shown of one of its signals.
            void find_not_shown(SceneNet &on, const std::vector<NetId> &nets, const Occurrence &occurrence, const std::unordered_set<PinId> &left_out, bool count) const
            {
                const std::set<InstanceId> &shown = contents_.instances(occurrence);
                for (const NetId net : nets)
                {
                    for (const PinId pin : root_.get_net_pins(net))
                        if (const PinData *data = root_.get_pin(pin); data && (!shown.contains(data->instance) || left_out.contains(pin)))
                        {
                            on.leads_on = true;
                            on.pins_not_shown += count;
                        }
                    if (occurrence.empty())
                        for (const PortId port : net_ports(root_, net))
                            on.leads_on |= !contents_.ports().contains(port);
                }
            }

            // A frame around the block's level, its pins at the level's port
            // symbols. Pins of ports that aren't shown are left out.
            void shape_open_block(SceneSymbol &symbol, std::vector<NetId> &nets, GridNode &box, std::unordered_set<PinId> &left_out) const
            {
                const SceneLevel &level = scene_.levels[symbol.level];
                std::unordered_map<std::string, std::size_t> ports;
                bool inputs = false;
                bool outputs = false;
                for (std::size_t i = 0; i < level.symbols.size(); ++i)
                {
                    const SymbolKind kind = level.symbols[i].kind;
                    if (kind != SymbolKind::INPUT_PORT && kind != SymbolKind::OUTPUT_PORT)
                        continue;
                    ports.emplace(level.symbols[i].name, i);
                    (kind == SymbolKind::INPUT_PORT ? inputs : outputs) = true;
                }
                std::size_t kept = 0;
                for (std::size_t i = 0; i < symbol.pins.size(); ++i)
                {
                    const auto it = ports.find(symbol.pins[i].name);
                    if (it == ports.end())
                    {
                        left_out.insert(symbol.pins[i].pin);
                        continue;
                    }
                    ScenePin pin = std::move(symbol.pins[i]);
                    pin.side = level.symbols[it->second].kind == SymbolKind::OUTPUT_PORT ? Side::RIGHT : Side::LEFT;
                    pin.row = kTitleRows + level.layout.nodes[it->second].y / kRowPitch;
                    symbol.pins[kept] = std::move(pin);
                    nets[kept++] = nets[i];
                }
                symbol.pins.resize(kept);
                nets.resize(kept);
                box.width = (inputs ? 0 : kMargin) + level.layout.width + (outputs ? 0 : kMargin);
                // Room for the title, unless output ports have to be at the edge.
                if (!outputs)
                    box.width = std::max(box.width, text_width(symbol.reference.size()) + 2);
                box.rows = kTitleRows + (level.layout.height + 1) / kRowPitch + 1;
            }

            void set_origins()
            {
                for (SceneLevel &level : scene_.levels)
                    for (std::size_t i = 0; i < level.symbols.size(); ++i)
                    {
                        if (level.symbols[i].kind != SymbolKind::OPEN_BLOCK)
                            continue;
                        SceneLevel &below = scene_.levels[level.symbols[i].level];
                        const bool inputs = std::ranges::any_of(below.symbols, [](const SceneSymbol &symbol) { return symbol.kind == SymbolKind::INPUT_PORT; });
                        below.origin = {level.origin.x + level.layout.nodes[i].x + (inputs ? 0 : kMargin),
                                        level.origin.y + level.layout.nodes[i].y + kTitleRows * kRowPitch};
                    }
            }

            const Root &root_;
            const Contents &contents_;
            const SceneOptions &options_;
            Scene scene_;
        };
    }

    std::string pin_label(const ScenePin &pin) { return pin.count > 1 && pin.member.empty() ? pin.name + " x" + std::to_string(pin.count) : pin.name + pin.member; }

    std::string net_label(const SceneNet &net)
    {
        std::string words;
        if (!net.bits.empty())
            words = net.of_tree ? std::to_string(net.bits.size()) + " nets" : "/" + std::to_string(net.bits.size());
        if (net.pins_not_shown > 0)
            words += (words.empty() ? "+" : " +") + std::to_string(net.pins_not_shown);
        return words;
    }

    SymbolDrawing::Text net_label_at(const SceneLevel &level, const GridPin &pin, std::string words)
    {
        const SceneSymbol &symbol = level.symbols[pin.node];
        const GridPoint at = level.layout.nodes[pin.node];
        const double right = at.x + level.graph.nodes[pin.node].width;
        const double y = at.y + kRowPitch * pin.row - 0.8;
        if (symbol.is_tree)
            return {.at = {right - 0.3, y}, .align = 1, .words = std::move(words)};
        return {.at = {right + (symbol.kind == SymbolKind::GROUP ? 0.6 : 0.2), y}, .words = std::move(words)};
    }

    TapWires tap_wires(const SceneLevel &level, std::size_t net)
    {
        TapWires wires;
        for (const GridPin &pin : level.graph.nets[net].pins)
        {
            const SceneSymbol &symbol = level.symbols[pin.node];
            if (symbol.kind != SymbolKind::BUS_TAP)
                continue;
            // The bus runs up and down one unit from its side, and each part
            // leaves it at 45 degrees, away from the bus's own pin.
            const GridPoint at = level.layout.nodes[pin.node];
            const double width = level.graph.nodes[pin.node].width;
            const ScenePin &bus = symbol.pins.front();
            const bool leave = bus.side == Side::LEFT;
            const auto x = [&](double from_bus) { return leave ? at.x + from_bus : at.x + width - from_bus; };
            const auto y = [&](int row) { return static_cast<double>(at.y + kRowPitch * row); };
            const auto branch = [&](int row) { return y(row) + (row < bus.row ? 1 : -1); };
            if (pin.side == bus.side)
            {
                wires.lines.push_back({{x(0), y(bus.row)}, {x(1), y(bus.row)}});
                double top = y(bus.row), bottom = y(bus.row);
                for (std::size_t i = 1; i < symbol.pins.size(); ++i)
                {
                    top = std::min(top, branch(symbol.pins[i].row));
                    bottom = std::max(bottom, branch(symbol.pins[i].row));
                }
                if (top < bottom)
                    wires.lines.push_back({{x(1), top}, {x(1), bottom}});
                continue;
            }
            wires.lines.push_back({{x(1), branch(pin.row)}, {x(2), y(pin.row)}});
            wires.lines.push_back({{x(2), y(pin.row)}, {x(width), y(pin.row)}});
            const auto part = std::ranges::find(symbol.pins.begin() + 1, symbol.pins.end(), pin.row, &ScenePin::row);
            wires.names.push_back({.at = {x(2.3), y(pin.row) - 0.7}, .align = leave ? 0.0 : 1.0, .words = part->name});
        }
        return wires;
    }

    Scene build_scene(const Root &root, const Contents &contents, const SceneOptions &options)
    {
        return SceneBuilder(root, contents, options).build();
    }
}
