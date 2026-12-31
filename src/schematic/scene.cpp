#include "scene.hpp"

#include "flat_connectivity.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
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
            // The Nets that are one signal through `assign`s, once per level.
            struct Signal
            {
                std::vector<NetId> nets;
                NetId name;
                std::string tied_to; // it is a constant or a supply
                std::uint32_t index = 0; // in the level's nets
                bool used = false;
            };
            struct Signals
            {
                SchematicId schematic;
                std::vector<Signal> all;
                std::unordered_map<NetId, std::uint32_t> of;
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
                    longest[side] = std::max(longest[side], pin.name.size());
                }
                const int rows = std::max({1, count[0], count[1]});
                int next[2] = {kTitleRows + (rows - count[0]) / 2, kTitleRows + (rows - count[1]) / 2};
                for (ScenePin &pin : symbol.pins)
                    pin.row = next[pin.side == Side::RIGHT]++;
                node.rows = kTitleRows + rows;
                node.width = std::max({6, text_width(symbol.reference.size()) + 2, text_width(longest[0]) + text_width(longest[1]) + 3});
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

            // Returns the level's index. Its blocks' levels come after it, but
            // are laid out first, as they say how large the blocks are.
            std::uint32_t add_level(const Occurrence &occurrence, SchematicId schematic)
            {
                const std::uint32_t index = static_cast<std::uint32_t>(scene_.levels.size());
                scene_.levels.emplace_back();
                SceneLevel level{.occurrence = occurrence, .schematic = schematic};
                Signals signals{.schematic = schematic};

                const auto connect = [&](NetId net, std::uint32_t node, ScenePin &pin)
                {
                    Signal *signal = signal_of(signals, net);
                    if (!signal)
                        return;
                    if (!signal->tied_to.empty())
                    {
                        pin.tied_to = signal->tied_to;
                        return;
                    }
                    if (!signal->used)
                    {
                        signal->used = true;
                        signal->index = static_cast<std::uint32_t>(level.nets.size());
                        level.nets.push_back({signal->name, root_.get_net(signal->name)->name});
                        level.graph.nets.emplace_back();
                    }
                    level.graph.nets[signal->index].pins.push_back({node, pin.side, pin.row});
                };

                // Open blocks' pins that aren't shown.
                std::unordered_set<PinId> left_out;

                // Ports first, so that they are where the ordering starts from.
                std::vector<PortId> ports;
                for (const PortId port : root_.get_schematic_ports(schematic))
                    if (const PortData *data = root_.get_port(port); data && !is_supply(data->use))
                        if (occurrence.empty() ? contents_.ports().contains(port) : port_is_used(signals, occurrence, port))
                            ports.push_back(port);
                std::size_t longest = 0;
                for (const PortId port : ports)
                    longest = std::max(longest, root_.get_port(port)->name.size());
                for (const PortId port : ports)
                {
                    const PortData &data = *root_.get_port(port);
                    const bool output = is_output(data.direction);
                    const std::uint32_t node = static_cast<std::uint32_t>(level.symbols.size());
                    SceneSymbol symbol{.kind = output ? SymbolKind::OUTPUT_PORT : SymbolKind::INPUT_PORT, .port = port, .name = data.name};
                    symbol.pins.push_back({.side = output ? Side::LEFT : Side::RIGHT, .name = data.name});
                    connect(port_net(root_, port), node, symbol.pins.back());
                    level.symbols.push_back(std::move(symbol));
                    // All as wide, so that an open block's reach its edge.
                    level.graph.nodes.push_back({.width = text_width(longest) + 2, .rows = 1, .column = output ? Column::LAST : Column::FIRST});
                }

                for (const InstanceId instance : contents_.instances(occurrence))
                {
                    const InstanceData *data = root_.get_instance(instance);
                    if (!data || data->schematic != schematic)
                        continue;
                    const std::uint32_t node = static_cast<std::uint32_t>(level.symbols.size());
                    const DesignData *design = root_.get_design(data->reference_design);
                    SceneSymbol symbol{.instance = instance, .name = data->name, .reference = design ? design->name : data->reference_name.value_or("")};
                    std::vector<NetId> nets;
                    for (const PinId pin : root_.get_instance_pins(instance))
                    {
                        const PinData &pin_data = *root_.get_pin(pin);
                        const PinRole role = pin_role(root_, data->reference_design, pin_data);
                        if (role.supply)
                            continue;
                        const bool on_net = root_.get_net(pin_data.net) != nullptr;
                        symbol.pins.push_back({.side = is_output(role.direction) ? Side::RIGHT : Side::LEFT,
                                               .pin = pin,
                                               .name = pin_data.name,
                                               .tied_to = on_net ? "" : constant_text(pin_data.raw_expression.value_or(""))});
                        nets.push_back(pin_data.net);
                    }

                    GridNode box;
                    const OccurrenceOf<InstanceId> placed{instance, occurrence};
                    if (const SchematicId below = inside(root_, instance); !below.valid())
                        shape_box(symbol, box);
                    else if (!contents_.is_open(placed))
                    {
                        symbol.kind = SymbolKind::BLOCK;
                        shape_box(symbol, box);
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
                        connect(nets[i], node, symbol.pins[i]);
                    level.symbols.push_back(std::move(symbol));
                    level.graph.nodes.push_back(box);
                }

                for (const Signal &signal : signals.all)
                    if (signal.used)
                        level.nets[signal.index].leads_on = leads_on(signal, occurrence, left_out);

                GridOptions grid = options_.grid;
                grid.one_group = !occurrence.empty();
                level.layout = lay_out(level.graph, grid);
                scene_.levels[index] = std::move(level);
                return index;
            }

            bool leads_on(const Signal &signal, const Occurrence &occurrence, const std::unordered_set<PinId> &left_out) const
            {
                const std::set<InstanceId> &shown = contents_.instances(occurrence);
                for (const NetId net : signal.nets)
                {
                    for (const PinId pin : root_.get_net_pins(net))
                        if (const PinData *data = root_.get_pin(pin); data && (!shown.contains(data->instance) || left_out.contains(pin)))
                            return true;
                    if (occurrence.empty())
                        for (const PortId port : net_ports(root_, net))
                            if (!contents_.ports().contains(port))
                                return true;
                }
                return false;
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

    Scene build_scene(const Root &root, const Contents &contents, const SceneOptions &options)
    {
        return SceneBuilder(root, contents, options).build();
    }
}
