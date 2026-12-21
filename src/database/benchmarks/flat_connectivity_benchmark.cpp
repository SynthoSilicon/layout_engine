// Building a FlatConnectivity, which ReadView::connectivity does again
// after any netlist edit:
//
//  - BM_BuildHierarchical/N/K: a top with N instances of one block, each a
//    chain of K inverters, chained together (N*K leaves, 2*N*K leaf pins).
//  - BM_BuildFlat/C: the same C inverters in the top Schematic itself.
//
// Time per leaf pin should stay flat as the design grows.

#include "../database.hpp"
#include "../flat_connectivity.hpp"

#include <benchmark/benchmark.h>

#include <string>

using namespace le;

namespace
{
    struct Netlist
    {
        Root root;
        LibraryId library;
        DesignId inv;
        DesignId top;

        Netlist()
        {
            library = root.create_library(LibraryData{.name = "lib"});
            inv = root.create_design(DesignData{.library = library, .name = "INV"});
            const AbstractId abstract = root.create_abstract(AbstractData{.design = inv});
            root.create_terminal(TerminalData{.abstract = abstract, .name = "A", .direction = SignalDirection::INPUT});
            root.create_terminal(TerminalData{.abstract = abstract, .name = "Z", .direction = SignalDirection::OUTPUT});
            top = root.create_design(DesignData{.library = library, .name = "TOP"});
        }

        // A chain of `count` inverters in `schematic` from net `in` to net `out`.
        void chain(SchematicId schematic, int64_t count, NetId in, NetId out)
        {
            NetId previous = in;
            for (int64_t i = 0; i < count; ++i)
            {
                const NetId next = i + 1 == count ? out : root.create_net(NetData{.schematic = schematic, .name = "n" + std::to_string(i)});
                const InstanceId cell = root.create_instance(InstanceData{.schematic = schematic, .name = "u" + std::to_string(i), .reference_design = inv});
                root.create_pin(PinData{.instance = cell, .name = "A", .net = previous});
                root.create_pin(PinData{.instance = cell, .name = "Z", .net = next});
                previous = next;
            }
        }

        static NetId port(Root &root, SchematicId schematic, const std::string &name, SignalDirection direction)
        {
            const NetId net = root.create_net(NetData{.schematic = schematic, .name = name});
            root.create_port(PortData{.schematic = schematic, .name = name, .direction = direction, .net = net});
            return net;
        }
    };

    void BM_BuildHierarchical(benchmark::State &state)
    {
        const int64_t blocks = state.range(0), cells = state.range(1);
        Netlist netlist;
        Root &root = netlist.root;
        const DesignId block = root.create_design(DesignData{.library = netlist.library, .name = "BLOCK"});
        const SchematicId block_s = root.create_schematic(SchematicData{.design = block});
        netlist.chain(block_s, cells, Netlist::port(root, block_s, "IN", SignalDirection::INPUT),
                      Netlist::port(root, block_s, "OUT", SignalDirection::OUTPUT));

        const SchematicId top_s = root.create_schematic(SchematicData{.design = netlist.top});
        NetId previous = Netlist::port(root, top_s, "in", SignalDirection::INPUT);
        const NetId out = Netlist::port(root, top_s, "out", SignalDirection::OUTPUT);
        for (int64_t i = 0; i < blocks; ++i)
        {
            const NetId next = i + 1 == blocks ? out : root.create_net(NetData{.schematic = top_s, .name = "w" + std::to_string(i)});
            const InstanceId instance = root.create_instance(InstanceData{.schematic = top_s, .name = "b" + std::to_string(i), .reference_design = block});
            root.create_pin(PinData{.instance = instance, .name = "IN", .net = previous});
            root.create_pin(PinData{.instance = instance, .name = "OUT", .net = next});
            previous = next;
        }

        for (auto _ : state)
            benchmark::DoNotOptimize(FlatConnectivity::build(root, netlist.top));
        state.SetItemsProcessed(state.iterations() * blocks * cells * 2);
        state.counters["leaf_pins"] = static_cast<double>(blocks * cells * 2);
    }

    void BM_BuildFlat(benchmark::State &state)
    {
        const int64_t cells = state.range(0);
        Netlist netlist;
        Root &root = netlist.root;
        const SchematicId top_s = root.create_schematic(SchematicData{.design = netlist.top});
        netlist.chain(top_s, cells, Netlist::port(root, top_s, "in", SignalDirection::INPUT),
                      Netlist::port(root, top_s, "out", SignalDirection::OUTPUT));

        for (auto _ : state)
            benchmark::DoNotOptimize(FlatConnectivity::build(root, netlist.top));
        state.SetItemsProcessed(state.iterations() * cells * 2);
        state.counters["leaf_pins"] = static_cast<double>(cells * 2);
    }
}

BENCHMARK(BM_BuildHierarchical)->Args({10, 1000})->Args({100, 1000})->Args({1000, 1000})->Unit(benchmark::kMillisecond);
BENCHMARK(BM_BuildFlat)->Arg(10'000)->Arg(100'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK_MAIN();
