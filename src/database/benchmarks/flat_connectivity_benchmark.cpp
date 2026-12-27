// Building a FlatConnectivity, which ReadView::connectivity does again
// after any netlist edit:
//
//  - BM_BuildHierarchical/N/K: a top with N instances of one block, each a
//    chain of K inverters, chained together (N*K leaves, 2*N*K leaf pins).
//  - BM_BuildFlat/C: the same C inverters in the top Schematic itself.
//  - BM_Update/C: following one edit of that: a pin moved to another net and
//    back, an inserted inverter, or a removed one.
//
// Time per leaf pin should stay flat as the design grows, and an update's
// time shouldn't depend on it. The builds run on every processor: start with
// `taskset -c 0` for one. `mb` is what the process grew by with one snapshot:
// run a benchmark alone for it, as memory an earlier one freed is used again.

#include "../database.hpp"
#include "../flat_connectivity.hpp"

#include <benchmark/benchmark.h>

#include <unistd.h>

#include <fstream>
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

    double resident_mb()
    {
        std::size_t total = 0, resident = 0;
        std::ifstream("/proc/self/statm") >> total >> resident;
        return double(resident) * double(sysconf(_SC_PAGESIZE)) / 1e6;
    }

    double snapshot_mb(const Root &root, DesignId top)
    {
        const double before = resident_mb();
        const auto snapshot = FlatConnectivity::build(root, top);
        return resident_mb() - before;
    }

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

        state.counters["mb"] = snapshot_mb(root, netlist.top);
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

        state.counters["mb"] = snapshot_mb(root, netlist.top);
        for (auto _ : state)
            benchmark::DoNotOptimize(FlatConnectivity::build(root, netlist.top));
        state.SetItemsProcessed(state.iterations() * cells * 2);
        state.counters["leaf_pins"] = static_cast<double>(cells * 2);
    }

    void BM_Update(benchmark::State &state)
    {
        Netlist netlist;
        Root &root = netlist.root;
        const SchematicId top_s = root.create_schematic(SchematicData{.design = netlist.top});
        netlist.chain(top_s, state.range(0), Netlist::port(root, top_s, "in", SignalDirection::INPUT),
                      Netlist::port(root, top_s, "out", SignalDirection::OUTPUT));
        const auto flat = *FlatConnectivity::build(root, netlist.top);
        const auto instances = root.get_schematic_instances(top_s);
        std::size_t step = 0;
        std::uint64_t since = root.change_log().end_sequence();
        InstanceId added;
        NetId was;
        for (auto _ : state)
        {
            const std::size_t round = step / 4, kind = step++ % 4;
            const PinId pin = root.get_instance_pins(instances[round * 7919 % instances.size()])[0];
            const NetId net = root.get_pin(root.get_instance_pins(instances[round * 104729 % instances.size()])[1])->net;
            if (kind < 2)
            {
                const NetId now = root.get_pin(pin)->net;
                root.update_pin(pin, InstanceId{}, kind == 0 ? net : was, std::nullopt, std::nullopt, std::nullopt);
                was = now;
            }
            else if (kind == 2)
            {
                added = root.create_instance(InstanceData{.schematic = top_s, .name = "added", .reference_design = netlist.inv});
                root.create_pin(PinData{.instance = added, .name = "A", .net = net});
                root.create_pin(PinData{.instance = added, .name = "Z"});
            }
            else
            {
                for (const PinId old : std::vector<PinId>(root.get_instance_pins(added)))
                    root.delete_pin(old);
                root.delete_instance(added);
            }
            if (!flat->update(root, root.change_log(), since))
                state.SkipWithError("the edit wasn't followed");
            since = root.change_log().end_sequence();
        }
    }
}

BENCHMARK(BM_BuildHierarchical)->Args({10, 1000})->Args({100, 1000})->Args({1000, 1000})->Unit(benchmark::kMillisecond);
BENCHMARK(BM_BuildFlat)->Arg(10'000)->Arg(100'000)->Arg(1'000'000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_Update)->Arg(10'000)->Arg(1'000'000)->Unit(benchmark::kMicrosecond);
BENCHMARK_MAIN();
