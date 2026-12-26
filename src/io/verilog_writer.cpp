#include "verilog_writer.hpp"

#include "verilog_stub_writer.hpp"

#include <fmt/format.h>
#include <fmt/ranges.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <ostream>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "slang/parsing/LexerFacts.h"

namespace le
{
    bool is_verilog_keyword(std::string_view name)
    {
        const auto *keywords = slang::parsing::LexerFacts::getKeywordTable(slang::parsing::KeywordVersion::v1800_2023);
        return keywords && keywords->find(name) != keywords->end();
    }

    namespace
    {
        // Errors past this many are only counted.
        constexpr size_t kShownErrors = 10;

        struct Range
        {
            int msb = 0;
            int lsb = 0;
            bool operator==(const Range &) const = default;
            bool contains(int bit) const { return bit >= std::min(msb, lsb) && bit <= std::max(msb, lsb); }
            int width() const { return std::abs(msb - lsb) + 1; }
            int step() const { return msb >= lsb ? -1 : 1; } // from msb to lsb
        };

        // "w[3]" as "w" and 3. Unset for any other name.
        std::optional<std::pair<std::string_view, int>> split_bit(std::string_view name)
        {
            if (name.size() < 4 || name.back() != ']')
                return std::nullopt;
            const size_t open = name.rfind('[');
            if (open == std::string_view::npos || open == 0)
                return std::nullopt;
            const std::string_view digits = name.substr(open + 1, name.size() - open - 2);
            int index = 0;
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), index);
            if (error != std::errc{} || end != digits.data() + digits.size() || std::to_string(index) != digits)
                return std::nullopt;
            return std::pair(name.substr(0, open), index);
        }

        // One bit of an expression: a net, a constant, or neither for a bit
        // that is unconnected.
        struct Bit
        {
            std::string_view base; // the net or bus
            std::optional<int> index;
            char constant = 0;
            bool connected() const { return !base.empty() || constant; }
        };

        // One port of a module or cell, as Verilog declares it.
        struct PortGroup
        {
            std::string name;
            std::optional<Range> range;     // unset: a scalar
            std::vector<std::string> bits;  // the name of each bit's Port or Pin, leftmost first
            std::vector<PortId> ports;      // of `bits`, for a module's
            SignalDirection direction = SignalDirection::INOUT;
            bool supply = false;
        };

        // The value of a one-bit constant such as 1'b0, 1'h1 or '1, else 0.
        char one_bit_value(std::string_view text)
        {
            if (text.size() < 2)
                return 0;
            const char digit = char(std::tolower(static_cast<unsigned char>(text.back())));
            if (digit != '0' && digit != '1' && digit != 'x' && digit != 'z')
                return 0;
            text.remove_suffix(1);
            if (text == "'")
                return digit;
            if (!text.starts_with("1'"))
                return 0;
            text.remove_prefix(2);
            if (!text.empty() && (text.front() == 's' || text.front() == 'S'))
                text.remove_prefix(1);
            return text.size() == 1 && std::string_view("bBoOdDhH").contains(text.front()) ? digit : 0;
        }

        // Whether `text` is a number: 8'h3f, '1 or 12.
        bool is_number(std::string_view text)
        {
            const auto all = [](std::string_view part, auto &&is) { return !part.empty() && std::ranges::all_of(part, is); };
            const auto digit = [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; };
            const size_t quote = text.find('\'');
            if (quote == std::string_view::npos)
                return all(text, digit);
            if (quote > 0 && !all(text.substr(0, quote), digit))
                return false;
            std::string_view rest = text.substr(quote + 1);
            if (quote == 0 && rest.size() == 1)
                return std::string_view("01xXzZ").contains(rest.front());
            if (!rest.empty() && (rest.front() == 's' || rest.front() == 'S'))
                rest.remove_prefix(1);
            if (rest.empty() || !std::string_view("bBoOdDhH").contains(rest.front()))
                return false;
            return all(rest.substr(1), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) || std::string_view("xXzZ?_").contains(c); });
        }

        char constant_digit(LogicValue value)
        {
            switch (value)
            {
            case LogicValue::ZERO:
                return '0';
            case LogicValue::ONE:
                return '1';
            case LogicValue::Z:
                return 'z';
            default:
                return 'x';
            }
        }

        // supply0 or supply1 for a net that is one, else empty.
        std::string_view supply_kind(const NetData &net)
        {
            if (net.use == SignalUse::GROUND && net.constant == LogicValue::ZERO)
                return "supply0";
            if (net.use == SignalUse::POWER && net.constant == LogicValue::ONE)
                return "supply1";
            return {};
        }

        class Writer
        {
        public:
            Writer(std::ostream &out, const Root &root, const VerilogWriteOptions &options) : out_(out), root_(root), options_(options) {}

            std::expected<VerilogWriteReport, std::string> write(SchematicId top)
            {
                const SchematicData *schematic = root_.get_schematic(top);
                if (!schematic || !root_.get_design(schematic->design))
                    return std::unexpected("the schematic does not exist");
                collect(schematic->design);
                if (order_.empty() && error_count_ == 0)
                    return std::unexpected(fmt::format("module {} has no instances or joined nets to write{}{}", root_.get_design(schematic->design)->name,
                                                       schematic->left_out ? ". The read left out: " : "", schematic->left_out.value_or("")));
                // Every module is checked and written, so that one run shows
                // what is wrong with them all.
                for (const DesignId design : order_)
                    write_module(design);
                flush();
                if (error_count_ > 0)
                {
                    std::string text = fmt::format("{}", fmt::join(errors_, "\n"));
                    if (error_count_ > errors_.size())
                        text += fmt::format("\n{} more not shown", error_count_ - errors_.size());
                    return std::unexpected(std::move(text));
                }
                return std::move(report_);
            }

        private:
            template <typename... Args>
            void error(fmt::format_string<Args...> format, Args &&...args)
            {
                if (++error_count_ <= kShownErrors)
                    errors_.push_back((module_name_.empty() ? "" : "module " + module_name_ + ": ") + fmt::format(format, std::forward<Args>(args)...));
            }

            template <typename... Args>
            void put(fmt::format_string<Args...> format, Args &&...args)
            {
                fmt::format_to(std::back_inserter(buffer_), format, std::forward<Args>(args)...);
                if (buffer_.size() > (1u << 20))
                    flush();
            }

            // put, for the instance being written: a wire it needs goes first.
            template <typename... Args>
            void say(fmt::format_string<Args...> format, Args &&...args)
            {
                fmt::format_to(std::back_inserter(statement_), format, std::forward<Args>(args)...);
            }

            void flush()
            {
                out_.write(buffer_.data(), std::streamsize(buffer_.size()));
                buffer_.clear();
            }

            // `name` as a Verilog identifier, escaped if it needs it. An
            // error for one that Verilog can't spell.
            std::string identifier(std::string_view name)
            {
                if (name.empty() || !std::ranges::all_of(name, [](char c) { return c > ' ' && c < 127; }))
                    error("the name '{}' can't be written: Verilog names have only printable characters and no spaces", name);
                return verilog_stub_detail::verilog_identifier(std::string(name));
            }

            // --- Which modules ---

            // Whether `schematic` has anything in it that a module can say.
            // One without instances is a cell if it has a LEF view, or if its
            // logic was left out: that was the cell's model.
            bool has_contents(SchematicId schematic) const
            {
                const SchematicData *data = root_.get_schematic(schematic);
                if (!data)
                    return false;
                if (!root_.get_schematic_instances(schematic).empty())
                    return true;
                if (data->left_out || root_.get_design_abstract(data->design).valid())
                    return false;
                return std::ranges::any_of(root_.get_schematic_nets(schematic), [&](NetId id)
                                           {
                                               const NetData *net = root_.get_net(id);
                                               return net && (net->joined_to.valid() || net->constant);
                                           });
            }

            bool is_written(DesignId design)
            {
                const auto [it, inserted] = written_.try_emplace(design.index, false);
                if (inserted)
                {
                    const SchematicId schematic = root_.get_design_schematic(design);
                    const SchematicData *data = root_.get_schematic(schematic);
                    it->second = has_contents(schematic) ||
                                 (options_.empty_modules && data && !data->left_out && !root_.get_design_abstract(design).valid());
                }
                return it->second;
            }

            // The modules to write, children first, without recursion: a
            // design can be deep.
            void collect(DesignId top)
            {
                struct Level
                {
                    DesignId design;
                    size_t next = 0;
                };
                std::unordered_set<uint32_t> seen{top.index};
                std::unordered_map<std::string, DesignId> names;
                const auto reference = [&](DesignId design)
                {
                    const DesignData *data = root_.get_design(design);
                    if (const auto [it, inserted] = names.try_emplace(data->name, design); !inserted && it->second != design)
                    {
                        module_name_.clear();
                        error("two libraries have a design {} that this netlist uses, and Verilog modules can't share a name", data->name);
                    }
                };
                reference(top);
                std::vector<Level> levels;
                if (is_written(top))
                    levels.push_back({top});
                while (!levels.empty())
                {
                    Level &level = levels.back();
                    const auto &instances = root_.get_schematic_instances(root_.get_design_schematic(level.design));
                    if (level.next == instances.size())
                    {
                        order_.push_back(level.design);
                        levels.pop_back();
                        continue;
                    }
                    const InstanceData *instance = root_.get_instance(instances[level.next++]);
                    const DesignId design = instance ? instance->reference_design : DesignId{};
                    if (!root_.get_design(design) || !seen.insert(design.index).second)
                        continue;
                    reference(design);
                    if (is_written(design))
                        levels.push_back({design}); // `level` is no longer valid
                    else if (root_.get_design_schematic(design).valid() && !root_.get_design_abstract(design).valid())
                    {
                        // Its instances name the module it was read from.
                        const DesignData *base = root_.get_design(root_.get_design(design)->base_design);
                        const std::string &name = base ? base->name : root_.get_design(design)->name;
                        if (!std::ranges::contains(report_.left_out, name))
                            report_.left_out.push_back(name);
                    }
                }
            }

            // --- Ports ---

            // The ports of `design` as Verilog declares them, in order: its
            // Schematic's, else its LEF pins'. Null if it has neither.
            const std::vector<PortGroup> *port_groups(DesignId design)
            {
                const auto [it, inserted] = port_groups_.try_emplace(design.index);
                if (inserted)
                {
                    const SchematicId schematic = root_.get_design_schematic(design);
                    if (schematic.valid() && (!root_.get_schematic_ports(schematic).empty() || is_written(design)))
                        it->second = schematic_ports(design, schematic);
                    else if (const AbstractId abstract = root_.get_design_abstract(design); abstract.valid())
                        it->second = abstract_ports(abstract);
                }
                return it->second ? &*it->second : nullptr;
            }

            std::vector<PortGroup> schematic_ports(DesignId design, SchematicId schematic)
            {
                std::vector<PortGroup> groups;
                std::unordered_map<std::string_view, size_t> buses; // PortBus name: its group
                std::vector<std::vector<std::pair<int, PortId>>> bits;
                const AbstractId abstract = root_.get_design_abstract(design);
                const auto is_supply = [&](const PortData &port)
                {
                    std::optional<SignalUse> use = port.use;
                    if (const TerminalData *terminal = abstract.valid() ? root_.get_terminal(root_.get_terminal_by_name(abstract, port.name)) : nullptr)
                        use = terminal->use;
                    return use == SignalUse::POWER || use == SignalUse::GROUND;
                };
                for (const PortId id : root_.get_schematic_ports(schematic))
                {
                    const PortData *port = root_.get_port(id);
                    if (!port)
                        continue;
                    if (const auto bit = split_bit(port->name))
                    {
                        const PortBusData *bus = root_.get_port_bus(root_.get_port_bus_by_name(schematic, std::string(bit->first)));
                        if (bus && Range{bus->msb, bus->lsb}.contains(bit->second))
                        {
                            const auto [it, inserted] = buses.try_emplace(bus->name, groups.size());
                            if (inserted)
                            {
                                groups.push_back({.name = bus->name, .range = Range{bus->msb, bus->lsb}, .direction = port->direction, .supply = true});
                                bits.emplace_back();
                            }
                            PortGroup &group = groups[it->second];
                            group.supply = group.supply && is_supply(*port);
                            if (group.direction != port->direction)
                                error("design {}: the bits of port bus {} have different directions", root_.get_design(design)->name, group.name);
                            bits[it->second].emplace_back(bit->second, id);
                            continue;
                        }
                    }
                    groups.push_back({.name = port->name, .bits = {port->name}, .ports = {id}, .direction = port->direction, .supply = is_supply(*port)});
                    bits.emplace_back();
                }
                for (size_t i = 0; i < groups.size(); ++i)
                {
                    PortGroup &group = groups[i];
                    if (!group.range)
                        continue;
                    // From the leftmost bit there is to the rightmost: the
                    // Ports at an end of the bus can have been deleted.
                    const int step = group.range->step();
                    std::ranges::sort(bits[i], [&](const auto &a, const auto &b) { return (b.first - a.first) * step > 0; });
                    group.range = Range{bits[i].front().first, bits[i].back().first};
                    if (group.range->width() != int(bits[i].size()))
                        error("design {}: port bus {} has bits missing between {} and {}, and a Verilog port can't", root_.get_design(design)->name, group.name,
                              group.range->msb, group.range->lsb);
                    if (group.range->width() == 1) // one bit doesn't say which way the bus runs
                        group.range = Range{bits[i].front().first, bits[i].front().first};
                    for (const auto &[bit, id] : bits[i])
                    {
                        group.bits.push_back(root_.get_port(id)->name);
                        group.ports.push_back(id);
                    }
                }
                return groups;
            }

            // As the stub module that a netlist read makes for the cell.
            std::vector<PortGroup> abstract_ports(AbstractId abstract)
            {
                std::vector<PortGroup> groups;
                for (const auto &port : verilog_stub_detail::group_terminals_into_ports(root_, root_.get_abstract_terminals(abstract)))
                {
                    PortGroup group{.name = port.name, .direction = port.direction};
                    if (port.bit_range)
                    {
                        group.range = Range{port.bit_range->first, port.bit_range->second};
                        for (int bit = group.range->msb;; bit += group.range->step())
                        {
                            group.bits.push_back(fmt::format("{}[{}]", port.name, bit));
                            if (bit == group.range->lsb)
                                break;
                        }
                    }
                    else
                    {
                        group.bits.push_back(port.name);
                    }
                    group.supply = std::ranges::all_of(group.bits, [&](const std::string &name)
                                                       {
                                                           const TerminalData *terminal = root_.get_terminal(root_.get_terminal_by_name(abstract, name));
                                                           return terminal && (terminal->use == SignalUse::POWER || terminal->use == SignalUse::GROUND);
                                                       });
                    groups.push_back(std::move(group));
                }
                return groups;
            }

            // --- One module's nets ---

            struct Declaration
            {
                std::string_view direction; // of a net that is part of a port
                bool declared = false;
            };

            // The bit that the net named `name` is: of a bus that has it, or
            // itself. A name decides, not Net.bus, as a name is what a net
            // is found by when the file is read again.
            Bit net_bit(std::string_view name) const
            {
                if (const auto bit = split_bit(name))
                    if (const auto bus = buses_.find(bit->first); bus != buses_.end() && bus->second.contains(bit->second))
                        return {.base = bus->first, .index = bit->second};
                return {.base = name};
            }

            // `bits`, leftmost first, as an expression: a net, a bus, a
            // part-select, a constant, or a concatenation of them.
            std::string expression(std::span<const Bit> bits)
            {
                std::vector<std::string> parts;
                for (size_t i = 0; i < bits.size();)
                {
                    const Bit &first = bits[i];
                    size_t end = i + 1;
                    if (first.constant)
                    {
                        std::string digits(1, first.constant);
                        for (; end < bits.size() && bits[end].constant; ++end)
                            digits += bits[end].constant;
                        parts.push_back(fmt::format("{}'b{}", digits.size(), digits));
                    }
                    else if (!first.index)
                    {
                        parts.push_back(identifier(first.base));
                    }
                    else
                    {
                        const Range range = buses_.find(first.base)->second;
                        for (; end < bits.size() && !bits[end].constant && bits[end].base == first.base && bits[end].index == *bits[end - 1].index + range.step(); ++end)
                            ;
                        const int last = *bits[end - 1].index;
                        std::string part = identifier(first.base);
                        if (Range{*first.index, last} != range)
                            part += end - i == 1 ? fmt::format("[{}]", last) : fmt::format("[{}:{}]", *first.index, last);
                        parts.push_back(std::move(part));
                    }
                    i = end;
                }
                return parts.size() == 1 ? parts.front() : fmt::format("{{{}}}", fmt::join(parts, ", "));
            }

            static std::string range_text(const std::optional<Range> &range)
            {
                return range ? fmt::format("[{}:{}] ", range->msb, range->lsb) : "";
            }

            // Adds the names that nets can be buses of: every NetBus, and a
            // PortBus with no NetBus of its name.
            void find_buses(SchematicId schematic, const std::vector<PortGroup> &ports)
            {
                buses_.clear();
                for (const NetBusId id : root_.get_schematic_net_buses(schematic))
                    if (const NetBusData *bus = root_.get_net_bus(id))
                        buses_.emplace(bus->name, Range{bus->msb, bus->lsb});
                for (const PortGroup &port : ports)
                    if (port.range)
                        buses_.try_emplace(port.name, *port.range);
            }

            void write_module(DesignId design)
            {
                const SchematicId schematic = root_.get_design_schematic(design);
                module_name_ = root_.get_design(design)->name;
                if (const std::optional<std::string> &left_out = root_.get_schematic(schematic)->left_out)
                    error("what was read had more than connections, which would be missing: {}", *left_out);
                const std::vector<PortGroup> &ports = *port_groups(design);
                find_buses(schematic, ports);
                names_.clear();
                unconnected_names_.clear();
                unconnected_count_ = 0;
                declarations_.clear();

                // The header, and which nets the ports declare.
                put("module {} (", identifier(module_name_));
                for (size_t i = 0; i < ports.size(); ++i)
                    put("{}{}", i == 0 ? "" : ", ", header_port(schematic, ports[i]));
                put(");\n");
                for (const auto &[base, declaration] : port_nets_)
                {
                    const auto bus = buses_.find(base);
                    put("  {} {}{};\n", declaration, range_text(bus == buses_.end() ? std::nullopt : std::optional(bus->second)), identifier(base));
                }

                write_nets(schematic);
                for (const InstanceId id : root_.get_schematic_instances(schematic))
                    if (const InstanceData *instance = root_.get_instance(id))
                        write_instance(id, *instance);
                put("endmodule\n\n");
                ++report_.modules;
                module_name_.clear();
                port_nets_.clear();
            }

            // `port` as the module's header lists it: its name if it is on
            // the net or bus of that name, else `.name(nets)`.
            std::string header_port(SchematicId schematic, const PortGroup &port)
            {
                std::vector<Bit> bits;
                bool plain = true;
                for (size_t i = 0; i < port.bits.size(); ++i)
                {
                    const NetData *net = root_.get_net(root_.get_port(port.ports[i])->net);
                    // A Port on no net gets one of its own name.
                    if (!net && root_.get_net_by_name(schematic, port.bits[i]).valid())
                        error("port {} is on no net, but there is a net of its name that it isn't on. Connect the port, or rename the net", port.bits[i]);
                    const Bit bit = net_bit(net ? std::string_view(net->name) : std::string_view(port.bits[i]));
                    plain = plain && bit.base == port.name && bit.index.has_value() == port.range.has_value();
                    if (plain && port.range)
                        plain = *bit.index == port.range->msb + int(i) * port.range->step();
                    bits.push_back(bit);
                    declare_port_net(bit.base, port);
                }
                if (plain && port.range)
                    plain = buses_.find(port.name)->second == *port.range;
                if (plain)
                    return identifier(port.name);
                return fmt::format(".{}({})", identifier(port.name), expression(bits));
            }

            // Records that `base`, a net or bus, is part of `port`.
            void declare_port_net(std::string_view base, const PortGroup &port)
            {
                const std::string_view keyword = verilog_stub_detail::verilog_direction_keyword(port.direction);
                const auto [it, inserted] = declarations_.try_emplace(base, Declaration{.direction = keyword});
                if (inserted)
                    port_nets_.emplace_back(base, keyword);
                else if (it->second.direction != keyword)
                    error("net {} is on ports of different directions ({} is {}), which Verilog can't say. Put them on nets of their own, joined to each other",
                          base, port.name, keyword);
            }

            void write_nets(SchematicId schematic)
            {
                const auto &nets = root_.get_schematic_nets(schematic);

                // A bus is a supply if every bit it has is, of one kind.
                std::unordered_map<std::string_view, std::string_view> bus_supply;
                for (const NetId id : nets)
                    if (const NetData *net = root_.get_net(id))
                        if (const Bit bit = net_bit(net->name); bit.index)
                            if (const auto [it, inserted] = bus_supply.try_emplace(bit.base, supply_kind(*net)); !inserted && it->second != supply_kind(*net))
                                it->second = {};

                for (const NetId id : nets)
                {
                    const NetData *net = root_.get_net(id);
                    if (!net)
                        continue;
                    const Bit bit = net_bit(net->name);
                    Declaration &declaration = declarations_[bit.base];
                    if (std::exchange(declaration.declared, true))
                        continue;
                    const std::string_view supply = bit.index ? bus_supply.at(bit.base) : supply_kind(*net);
                    // Only a net of a port that is a supply needs saying again.
                    if (declaration.direction.empty() || !supply.empty())
                        put("  {} {}{};\n", supply.empty() ? "wire" : supply,
                            range_text(bit.index ? std::optional(buses_.find(bit.base)->second) : std::nullopt), identifier(bit.base));
                }
                for (const auto &[base, declaration] : declarations_)
                    names_.emplace(base);
                for (const auto &[base, declaration] : declarations_)
                    if (buses_.contains(base) && root_.get_net_by_name(schematic, std::string(base)).valid())
                        error("a net and a bus are both named {}", base);

                for (const NetId id : nets)
                {
                    const NetData *net = root_.get_net(id);
                    if (!net)
                        continue;
                    const Bit bit = net_bit(net->name);
                    if (net->constant && (bit.index ? bus_supply.at(bit.base) : supply_kind(*net)).empty())
                        put("  assign {} = 1'b{};\n", expression({&bit, 1}), constant_digit(*net->constant));
                    if (const NetData *source = root_.get_net(net->joined_to))
                    {
                        // Joined nets are one signal, so which is assigned to
                        // the other is free: not to an input.
                        Bit left = bit, right = net_bit(source->name);
                        const auto is_input = [&](const Bit &side) { return declarations_[side.base].direction == "input"; };
                        if (is_input(left) && !is_input(right))
                            std::swap(left, right);
                        put("  assign {} = {};\n", expression({&left, 1}), expression({&right, 1}));
                    }
                }
            }

            // --- Instances ---

            // Declares a wire for one unconnected bit of a port whose other
            // bits are connected, as Verilog can't leave a bit out.
            std::string_view unconnected_net(SchematicId schematic)
            {
                std::string name;
                do
                    name = fmt::format("unconnected_{}", ++unconnected_count_);
                while (names_.contains(name) || root_.get_instance_by_name(schematic, name).valid());
                put("  wire {};\n", name);
                return *names_.insert(unconnected_names_.emplace_back(std::move(name))).first;
            }

            // `#(.W(8)) `, or empty if `instance` has no parameter values.
            std::string parameters_text(const InstanceData &instance)
            {
                if (instance.parameters.empty())
                    return {};
                std::vector<std::string> parts;
                size_t positional = 0;
                for (const std::string &parameter : instance.parameters)
                {
                    const size_t equals = std::min(parameter.find('='), parameter.size());
                    const std::string name = parameter.substr(0, equals);
                    const std::string_view value = std::string_view(parameter).substr(std::min(equals + 1, parameter.size()));
                    if (name == fmt::format("$param{}", positional))
                    {
                        ++positional;
                        parts.emplace_back(value);
                    }
                    else
                    {
                        parts.push_back(fmt::format(".{}({})", identifier(name), value));
                    }
                }
                if (positional > 0 && positional != parts.size())
                    error("instance {} has parameters given by position and by name", instance.name);
                return fmt::format("#({}) ", fmt::join(parts, ", "));
            }

            void write_instance(InstanceId id, const InstanceData &instance)
            {
                if (instance.rtl_text)
                    return error("instance {} stands for source code that was not read as a netlist", instance.name);
                const DesignData *design = root_.get_design(instance.reference_design);
                if (!design && !instance.reference_name)
                    return error("instance {} has no reference design or name", instance.name);
                if (!names_.emplace(instance.name).second)
                    error("instance {} has the name of a net, which Verilog doesn't allow", instance.name);
                // A module read once for each set of parameter values is
                // written as many modules; a cell keeps the values.
                std::string_view cell = design ? design->name : *instance.reference_name;
                const bool written = design && is_written(instance.reference_design);
                const DesignData *base = design ? root_.get_design(design->base_design) : nullptr;
                if (!written && base)
                {
                    if (is_written(design->base_design))
                        error("instance {} is of {}, which has nothing in it to write, but its module {} does", instance.name, cell, base->name);
                    if (instance.parameters.empty())
                        error("instance {} is of {}, but doesn't have the parameter values to give {}", instance.name, cell, base->name);
                    cell = base->name;
                }
                if (written && !base && !instance.parameters.empty())
                    error("instance {} has parameter values, but {} was read without them", instance.name, cell);
                statement_.clear();
                say("  {} {}{} (", identifier(cell), written ? "" : parameters_text(instance), identifier(instance.name));

                const auto &pins = root_.get_instance_pins(id);
                const std::vector<PortGroup> *ports = design ? port_groups(instance.reference_design) : nullptr;
                bool first = true;
                const auto separator = [&] { return std::exchange(first, false) ? "" : ", "; };
                if (!ports)
                    write_unknown_pins(instance, pins, separator);
                else
                    write_pins(id, instance, design->name, pins, *ports, separator);
                say(");\n");
                put("{}", std::string_view(statement_.data(), statement_.size()));
                ++report_.instances;
            }

            // A constant pin's text, or an error.
            std::string_view constant_text(const InstanceData &instance, const PinData &pin)
            {
                if (!is_number(*pin.raw_expression))
                    error("pin {} of instance {} is connected to '{}', which was not read as nets", pin.name, instance.name, *pin.raw_expression);
                return *pin.raw_expression;
            }

            // The pins of a cell nothing is known of: each is one port, and
            // one with no name but a position is `$pos<N>`.
            void write_unknown_pins(const InstanceData &instance, std::span<const PinId> pins, auto &&separator)
            {
                std::map<size_t, std::string> positional;
                size_t named = 0;
                for (const PinId id : pins)
                {
                    const PinData *pin = root_.get_pin(id);
                    if (!pin)
                        continue;
                    std::string value;
                    if (const NetData *net = root_.get_net(pin->net))
                    {
                        const Bit bit = net_bit(net->name);
                        value = expression({&bit, 1});
                    }
                    else if (pin->raw_expression)
                    {
                        value = constant_text(instance, *pin);
                    }
                    size_t position = 0;
                    const std::string_view digits = std::string_view(pin->name).substr(std::min<size_t>(4, pin->name.size()));
                    if (pin->name.starts_with("$pos") && std::from_chars(digits.data(), digits.data() + digits.size(), position).ec == std::errc{} &&
                        fmt::format("$pos{}", position) == pin->name)
                    {
                        positional.emplace(position, std::move(value));
                        continue;
                    }
                    ++named;
                    say("{}.{}({})", separator(), identifier(pin->name), value);
                }
                if (positional.empty())
                    return;
                if (named > 0)
                    return error("instance {} has pins connected by position and by name", instance.name);
                for (size_t position = 0; position <= positional.rbegin()->first; ++position)
                {
                    const auto it = positional.find(position);
                    say("{}{}", separator(), it == positional.end() ? "" : it->second);
                }
            }

            void write_pins(InstanceId id, const InstanceData &instance, const std::string &cell, std::span<const PinId> pins,
                            const std::vector<PortGroup> &ports, auto &&separator)
            {
                size_t next = 0, found = 0;
                std::vector<const PinData *> group_pins;
                std::vector<Bit> bits;
                for (const PortGroup &port : ports)
                {
                    group_pins.clear();
                    bool any_pin = false, any_connected = false;
                    for (const std::string &name : port.bits)
                    {
                        // Most often the pins are in the ports' order.
                        const PinData *pin = next < pins.size() ? root_.get_pin(pins[next]) : nullptr;
                        if (!pin || pin->name != name)
                            pin = root_.get_pin(root_.get_pin_by_name(id, name));
                        else
                            ++next;
                        group_pins.push_back(pin);
                        found += pin != nullptr;
                        any_pin = any_pin || pin;
                        any_connected = any_connected || (pin && (root_.get_net(pin->net) || pin->raw_expression));
                    }
                    // A supply pin the file didn't mention is a Pin all the same.
                    if (!any_pin || (!any_connected && port.supply))
                        continue;
                    if (!any_connected)
                    {
                        say("{}.{}()", separator(), identifier(port.name));
                        continue;
                    }
                    bits.clear();
                    for (const PinData *pin : group_pins)
                    {
                        const NetData *net = pin ? root_.get_net(pin->net) : nullptr;
                        if (net)
                            bits.push_back(net_bit(net->name));
                        else if (pin && pin->raw_expression)
                        {
                            const std::string_view text = constant_text(instance, *pin);
                            if (port.bits.size() == 1)
                                break; // written as it is
                            const char value = one_bit_value(text);
                            if (!value)
                                error("pin {} of instance {} is connected to '{}', which is not one bit", pin->name, instance.name, text);
                            bits.push_back({.constant = value ? value : 'x'});
                        }
                        else
                            bits.push_back({.base = unconnected_net(instance.schematic)});
                    }
                    say("{}.{}({})", separator(), identifier(port.name), bits.empty() ? *group_pins.front()->raw_expression : expression(bits));
                }
                if (found != pins.size())
                    for (const PinId pin_id : pins)
                        if (const PinData *pin = root_.get_pin(pin_id);
                            pin && std::ranges::none_of(ports, [&](const PortGroup &port) { return std::ranges::contains(port.bits, pin->name); }))
                            error("instance {} has a pin {}, but {} has no such port", instance.name, pin->name, cell);
            }

            std::ostream &out_;
            const Root &root_;
            const VerilogWriteOptions options_;
            VerilogWriteReport report_;
            fmt::memory_buffer buffer_;
            std::vector<std::string> errors_;
            size_t error_count_ = 0;
            std::vector<DesignId> order_;
            std::unordered_map<uint32_t, bool> written_;                              // by Design index
            std::unordered_map<uint32_t, std::optional<std::vector<PortGroup>>> port_groups_; // by Design index

            // The module being written.
            std::string module_name_;
            std::unordered_map<std::string_view, Range> buses_;
            std::unordered_map<std::string_view, Declaration> declarations_; // by net or bus
            std::vector<std::pair<std::string_view, std::string_view>> port_nets_; // each with its direction
            std::unordered_set<std::string_view> names_;                     // of nets, buses and instances
            std::deque<std::string> unconnected_names_;
            size_t unconnected_count_ = 0;
            fmt::memory_buffer statement_;
        };
    }

    std::expected<VerilogWriteReport, std::string> write_verilog(std::ostream &out, const Root &root, SchematicId top, const VerilogWriteOptions &options)
    {
        return Writer(out, root, options).write(top);
    }
}
