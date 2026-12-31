#pragma once

// Netlists built by hand for the schematic's tests.

#include "../contents.hpp"

#include <initializer_list>
#include <string>
#include <tuple>
#include <utility>

namespace le::schematic::test
{
    struct Netlist
    {
        Root root;
        LibraryId library = root.create_library(LibraryData{.name = "lib"});

        /// @brief A cell with a LEF abstract and no netlist: inputs, output Z,
        /// supplies VDD and VSS.
        DesignId cell(const std::string &name, std::initializer_list<const char *> inputs)
        {
            const DesignId design = root.create_design(DesignData{.library = library, .name = name});
            const AbstractId abstract = root.create_abstract(AbstractData{.design = design});
            for (const char *input : inputs)
                root.create_terminal(TerminalData{.abstract = abstract, .name = input, .direction = SignalDirection::INPUT});
            root.create_terminal(TerminalData{.abstract = abstract, .name = "Z", .direction = SignalDirection::OUTPUT});
            root.create_terminal(TerminalData{.abstract = abstract, .name = "VDD", .direction = SignalDirection::INOUT, .use = SignalUse::POWER});
            root.create_terminal(TerminalData{.abstract = abstract, .name = "VSS", .direction = SignalDirection::INOUT, .use = SignalUse::GROUND});
            return design;
        }
        std::pair<DesignId, SchematicId> module(const std::string &name)
        {
            const DesignId design = root.create_design(DesignData{.library = library, .name = name});
            return {design, root.create_schematic(SchematicData{.design = design})};
        }
        NetId net(SchematicId schematic, const std::string &name)
        {
            const NetId found = root.get_net_by_name(schematic, name);
            return root.get_net(found) ? found : root.create_net(NetData{.schematic = schematic, .name = name});
        }
        PortId port(SchematicId schematic, const std::string &name, SignalDirection direction)
        {
            return root.create_port(PortData{.schematic = schematic, .name = name, .direction = direction, .net = net(schematic, name)});
        }
        InstanceId place(SchematicId schematic, DesignId design, const std::string &name, std::initializer_list<std::pair<const char *, const char *>> pins)
        {
            const InstanceId instance = root.create_instance(InstanceData{.schematic = schematic, .name = name, .reference_design = design});
            for (const auto &[pin, on] : pins)
                root.create_pin(PinData{.instance = instance, .name = pin, .net = net(schematic, on)});
            return instance;
        }
    };

    /// @brief top: in -> block (two inverters: a -> m -> z) -> n -> last -> out.
    struct TwoLevels : Netlist
    {
        DesignId inv = cell("INV", {"A"});
        DesignId pair;
        SchematicId below;
        InstanceId first, second;
        PortId a, z;
        SchematicId top;
        InstanceId block, last;
        PortId in, out;

        TwoLevels()
        {
            std::tie(pair, below) = module("PAIR");
            a = port(below, "a", SignalDirection::INPUT);
            z = port(below, "z", SignalDirection::OUTPUT);
            first = place(below, inv, "first", {{"A", "a"}, {"Z", "m"}});
            second = place(below, inv, "second", {{"A", "m"}, {"Z", "z"}});
            top = module("TOP").second;
            in = port(top, "in", SignalDirection::INPUT);
            out = port(top, "out", SignalDirection::OUTPUT);
            block = place(top, pair, "block", {{"a", "in"}, {"z", "n"}});
            last = place(top, inv, "last", {{"A", "n"}, {"Z", "out"}});
        }
    };
}
