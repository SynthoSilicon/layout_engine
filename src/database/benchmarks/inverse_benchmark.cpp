// What inverse lists (Pin.net -> Net.pins) cost Root:
//
//  - BM_CreatePins/N/with_net: N Pins, four to an Instance and three to a
//    Net; without a net nothing is listed, for comparison.
//  - BM_ReconnectOnAHighFanoutNet/N: moving one Pin of a Net with N Pins to
//    another Net and back. Should stay flat as N grows (removal is O(1)).
//  - BM_RenamePin: an update that leaves the net alone, for comparison.
//
// Counters give the bytes the Net.pins lists and slots take per Pin.

#include "../database.hpp"

#include <benchmark/benchmark.h>

#include <string>
#include <vector>

using namespace le;

namespace
{
    struct Netlist
    {
        Root root;
        SchematicId schematic;
        std::vector<InstanceId> instances;

        Netlist()
        {
            const LibraryId library = root.create_library(LibraryData{.name = "lib"});
            const DesignId top = root.create_design(DesignData{.library = library, .name = "TOP"});
            schematic = root.create_schematic(SchematicData{.design = top});
        }

        InstanceId instance(int64_t i)
        {
            while (static_cast<int64_t>(instances.size()) <= i / 4)
                instances.push_back(root.create_instance(InstanceData{.schematic = schematic, .name = "u" + std::to_string(instances.size())}));
            return instances[static_cast<size_t>(i / 4)];
        }

        NetId net(int64_t i) { return root.create_net(NetData{.schematic = schematic, .name = "n" + std::to_string(i)}); }
        PinId pin(int64_t i, NetId net) { return root.create_pin(PinData{.instance = instance(i), .name = "p" + std::to_string(i % 4), .net = net}); }

        // Bytes of every Net's pins list (capacity) plus its map entry.
        double list_bytes() const
        {
            double bytes = 0;
            root.for_each_net_id([&](NetId net) {
                const auto &pins = root.get_net_pins(net);
                if (!pins.empty())
                    bytes += static_cast<double>(pins.capacity() * sizeof(PinId) + sizeof(std::vector<PinId>) + sizeof(NetId) + 2 * sizeof(void *));
            });
            return bytes;
        }
    };

    bool set_net(Root &root, PinId pin, NetId net)
    {
        return root.update_pin(pin, InstanceId{}, net, std::nullopt, std::nullopt, std::nullopt);
    }

    void BM_CreatePins(benchmark::State &state)
    {
        const int64_t n = state.range(0);
        const bool with_net = state.range(1) != 0;
        double bytes = 0;
        for (auto _ : state)
        {
            state.PauseTiming();
            Netlist netlist;
            std::vector<NetId> nets;
            for (int64_t i = 0; i < n / 3 + 1; ++i)
                nets.push_back(netlist.net(i));
            for (int64_t i = 0; i < n; i += 4)
                netlist.instance(i);
            state.ResumeTiming();
            for (int64_t i = 0; i < n; ++i)
                netlist.pin(i, with_net ? nets[static_cast<size_t>(i / 3)] : NetId{});
            state.PauseTiming();
            bytes = netlist.list_bytes() + (with_net ? static_cast<double>(n) * sizeof(uint32_t) : 0);
            state.ResumeTiming();
        }
        state.SetItemsProcessed(state.iterations() * n);
        state.counters["inverse_bytes_per_pin"] = bytes / static_cast<double>(n);
    }

    void BM_ReconnectOnAHighFanoutNet(benchmark::State &state)
    {
        const int64_t n = state.range(0);
        Netlist netlist;
        const NetId big = netlist.net(0), other = netlist.net(1);
        std::vector<PinId> pins;
        for (int64_t i = 0; i < n; ++i)
            pins.push_back(netlist.pin(i, big));
        size_t next = 0;
        for (auto _ : state)
        {
            // A Pin from the middle of the list, a different one each time.
            const PinId pin = pins[(next = (next + 7919) % pins.size())];
            set_net(netlist.root, pin, other);
            set_net(netlist.root, pin, big);
        }
        state.SetItemsProcessed(state.iterations() * 2);
    }

    void BM_RenamePin(benchmark::State &state)
    {
        Netlist netlist;
        const NetId net = netlist.net(0);
        const PinId pin = netlist.pin(0, net);
        int64_t i = 0;
        for (auto _ : state)
            netlist.root.update_pin(pin, InstanceId{}, std::nullopt, (i++ % 2) ? "a" : "b", std::nullopt, std::nullopt);
        state.SetItemsProcessed(state.iterations());
    }
}

BENCHMARK(BM_CreatePins)->ArgsProduct({{100'000, 1'000'000}, {0, 1}})->ArgNames({"pins", "with_net"})->Unit(benchmark::kMillisecond)->Iterations(3);
BENCHMARK(BM_ReconnectOnAHighFanoutNet)->Arg(100)->Arg(10'000)->Arg(1'000'000);
BENCHMARK(BM_RenamePin);
BENCHMARK_MAIN();
