// An optimisation loop: a fake optimiser edits a flat netlist, then asks a
// fake STA for a timing update, and repeats. Each pass makes `edits` edits
// through WriteView (one undo step), choosing them from
// WriteView::connectivity, then the STA reads ReadView::connectivity(top)
// and propagates arrival times: over the whole netlist (sta:0), or from
// what changes_since its last version names (sta:1).
//
//  - BM_OptimizationLoop/cells/edits/sta: one iteration is one pass.
//
// Counters (per pass): edits_ms, connectivity_ms, sta_ms; initial_ms is
// the first connectivity build plus timing; peak_rss_mb the process's;
// slack_error how far the incremental STA's worst slack ends from a full
// re-time's (0 when it's right).
//
// The netlist: INV, BUF, NAND2, NOR2 and DFF in X1/X2/X4, each a Design
// with an Abstract whose Terminals give pin directions. Each cell's inputs
// connect to recent outputs (fanout mostly 1-4) and every DFF's CK to one
// clock net. The edit mix: 40% resize, 20% pin swap, 20% buffer insertion,
// 10% remap (NAND2 to NOR2 + INV), 10% try-and-revert resize.

#include "../le_handle.hpp"
#include "../views.hpp"

#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <fstream>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace le;

namespace
{
    enum Function : uint8_t
    {
        INV,
        BUF,
        NAND2,
        NOR2,
        DFF,
        kFunctions
    };
    constexpr std::array<const char *, kFunctions> kFunctionNames{"INV", "BUF", "NAND2", "NOR2", "DFF"};
    constexpr std::array<double, 3> kDrive{1.0, 2.0, 4.0};

    struct Cell
    {
        Function function;
        uint8_t size;
    };

    double peak_rss_mb()
    {
        std::ifstream status("/proc/self/status");
        for (std::string line; std::getline(status, line);)
            if (line.starts_with("VmHWM:"))
                return std::stod(line.substr(6)) / 1024.0;
        return 0;
    }

    double ms_since(std::chrono::steady_clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    struct Netlist
    {
        std::unique_ptr<LeHandle> handle = std::make_unique<LeHandle>();
        DesignId top;
        SchematicId schematic;
        std::array<std::array<DesignId, 3>, kFunctions> designs{};
        std::unordered_map<DesignId, Cell> cells;
        std::array<std::vector<InstanceId>, kFunctions> instances;
        std::mt19937_64 rng{42};
        uint64_t names = 0;

        explicit Netlist(int64_t count)
        {
            Root &root = handle->root;
            const LibraryId library = root.create_library(LibraryData{.name = "lib"});
            for (uint8_t f = 0; f < kFunctions; ++f)
                for (uint8_t s = 0; s < 3; ++s)
                {
                    const std::string name = std::string(kFunctionNames[f]) + "_X" + std::to_string(1 << s);
                    const DesignId design = root.create_design(DesignData{.library = library, .name = name});
                    const AbstractId abstract = root.create_abstract(AbstractData{.design = design});
                    const auto terminal = [&](const char *pin, SignalDirection direction) {
                        root.create_terminal(TerminalData{.abstract = abstract, .name = pin, .direction = direction});
                    };
                    if (f == DFF)
                    {
                        terminal("D", SignalDirection::INPUT);
                        terminal("CK", SignalDirection::INPUT);
                        terminal("Q", SignalDirection::OUTPUT);
                    }
                    else
                    {
                        terminal("A", SignalDirection::INPUT);
                        if (f == NAND2 || f == NOR2)
                            terminal("B", SignalDirection::INPUT);
                        terminal("Z", SignalDirection::OUTPUT);
                    }
                    designs[f][s] = design;
                    cells[design] = Cell{static_cast<Function>(f), s};
                }

            top = root.create_design(DesignData{.library = library, .name = "TOP"});
            schematic = root.create_schematic(SchematicData{.design = top});
            std::vector<NetId> outputs;
            for (int i = 0; i < 64; ++i)
                outputs.push_back(port("in" + std::to_string(i), SignalDirection::INPUT));
            const NetId clock = port("clk", SignalDirection::INPUT);

            std::discrete_distribution<int> pick({20, 10, 35, 15, 20});
            for (int64_t i = 0; i < count; ++i)
            {
                const auto function = static_cast<Function>(pick(rng));
                const NetId out = root.create_net(NetData{.schematic = schematic, .name = "n" + std::to_string(i)});
                const InstanceId instance = root.create_instance(
                    InstanceData{.schematic = schematic, .name = "u" + std::to_string(i), .reference_design = designs[function][0]});
                instances[function].push_back(instance);
                const auto recent = [&] {
                    const size_t window = std::min<size_t>(outputs.size(), 2000);
                    return outputs[outputs.size() - 1 - std::uniform_int_distribution<size_t>(0, window - 1)(rng)];
                };
                const auto pin = [&](const char *name, NetId net) { root.create_pin(PinData{.instance = instance, .name = name, .net = net}); };
                if (function == DFF)
                {
                    pin("D", recent());
                    pin("CK", clock);
                    pin("Q", out);
                }
                else
                {
                    pin("A", recent());
                    if (function == NAND2 || function == NOR2)
                        pin("B", recent());
                    pin("Z", out);
                }
                outputs.push_back(out);
            }
        }

        NetId port(const std::string &name, SignalDirection direction)
        {
            Root &root = handle->root;
            const NetId net = root.create_net(NetData{.schematic = schematic, .name = name});
            root.create_port(PortData{.schematic = schematic, .name = name, .direction = direction, .net = net});
            return net;
        }

        std::string fresh(const char *prefix) { return prefix + std::to_string(names++); }
    };

    // Arrival-time propagation over its own graph, rebuilt from the
    // snapshot: levelized from flop outputs and input ports.
    struct FakeSta
    {
        double worst_slack = 0;

        void update(const FlatConnectivity &flat, const std::unordered_map<DesignId, Cell> &cells)
        {
            using Index = FlatConnectivity::Index;
            const auto &leaves = flat.leaves();
            const auto &pins = flat.pins();
            const size_t net_count = flat.nets().size();
            std::vector<Index> driver(net_count, FlatConnectivity::none);
            std::vector<double> arrival(net_count, 0.0);
            std::vector<uint32_t> waiting(leaves.size(), 0);
            std::vector<uint8_t> sequential(leaves.size(), 0);
            std::vector<Cell> cell(leaves.size(), Cell{INV, 0});

            for (Index leaf = 0; leaf < leaves.size(); ++leaf)
                if (const auto it = cells.find(leaves[leaf].design); it != cells.end())
                {
                    cell[leaf] = it->second;
                    sequential[leaf] = it->second.function == DFF;
                }
            for (const FlatConnectivity::Pin &pin : pins)
                if (pin.direction == SignalDirection::OUTPUT && pin.net != FlatConnectivity::none)
                    driver[pin.net] = pin.leaf;
            for (const FlatConnectivity::Pin &pin : pins)
                if (pin.direction == SignalDirection::INPUT && pin.net != FlatConnectivity::none && !sequential[pin.leaf] &&
                    driver[pin.net] != FlatConnectivity::none && !sequential[driver[pin.net]])
                    ++waiting[pin.leaf];

            const auto delay = [&](Index leaf, Index net) {
                const double fanout = static_cast<double>(flat.net_pins(net).size()) - 1.0;
                return (cell[leaf].function == DFF ? 50.0 : 20.0) + 5.0 * fanout / kDrive[cell[leaf].size];
            };
            const auto output_of = [&](Index leaf) {
                const auto &l = leaves[leaf];
                for (Index p = l.first_pin; p < l.first_pin + l.pin_count; ++p)
                    if (pins[p].direction == SignalDirection::OUTPUT)
                        return pins[p].net;
                return FlatConnectivity::none;
            };

            std::vector<Index> ready;
            for (Index leaf = 0; leaf < leaves.size(); ++leaf)
            {
                if (sequential[leaf])
                {
                    if (const Index q = output_of(leaf); q != FlatConnectivity::none)
                        arrival[q] = delay(leaf, q);
                }
                else if (waiting[leaf] == 0)
                    ready.push_back(leaf);
            }
            // Flop outputs are known before any combinational cell runs, so
            // `waiting` counts only combinational drivers.

            while (!ready.empty())
            {
                const Index leaf = ready.back();
                ready.pop_back();
                const auto &l = leaves[leaf];
                double in = 0;
                Index out = FlatConnectivity::none;
                for (Index p = l.first_pin; p < l.first_pin + l.pin_count; ++p)
                    if (pins[p].net == FlatConnectivity::none)
                        continue;
                    else if (pins[p].direction == SignalDirection::OUTPUT)
                        out = pins[p].net;
                    else
                        in = std::max(in, arrival[pins[p].net]);
                if (out == FlatConnectivity::none)
                    continue;
                arrival[out] = in + delay(leaf, out);
                release(flat, out, sequential, waiting, ready);
            }

            worst_slack = 1e9;
            for (const FlatConnectivity::Pin &pin : pins)
                if (sequential[pin.leaf] && pin.direction == SignalDirection::INPUT && pin.net != FlatConnectivity::none)
                    worst_slack = std::min(worst_slack, 2000.0 - arrival[pin.net]);
        }

        static void release(const FlatConnectivity &flat, FlatConnectivity::Index net, const std::vector<uint8_t> &sequential,
                            std::vector<uint32_t> &waiting, std::vector<FlatConnectivity::Index> &ready)
        {
            for (const FlatConnectivity::Index p : flat.net_pins(net))
            {
                const FlatConnectivity::Pin &sink = flat.pins()[p];
                if (sink.direction == SignalDirection::INPUT && !sequential[sink.leaf] && --waiting[sink.leaf] == 0)
                    ready.push_back(sink.leaf);
            }
        }
    };

    // Timing kept across passes, by the snapshot's stable indices: only the
    // leaves an update names, and the cones their arrival changes reach,
    // are evaluated again, in level order.
    struct IncrementalSta
    {
        using Index = FlatConnectivity::Index;
        static constexpr Index none = FlatConnectivity::none;

        double worst_slack = 0;
        std::uint64_t version = 0;
        bool started = false;
        std::vector<Index> driver;
        std::vector<double> arrival;
        std::vector<std::uint32_t> level;
        std::vector<Cell> cell;
        std::vector<std::uint8_t> sequential, queued;
        std::vector<std::pair<std::uint32_t, Index>> heap;

        void update(const FlatConnectivity &flat, const std::unordered_map<DesignId, Cell> &cells)
        {
            const FlatConnectivity::Changes changes = flat.changes_since(version);
            const bool all = !started || changes.all;
            started = true;
            version = flat.version();
            if (all)
            {
                driver.assign(flat.nets().size(), none);
                arrival.assign(flat.nets().size(), 0.0);
                level.assign(flat.leaves().size(), 0);
                cell.assign(flat.leaves().size(), Cell{INV, 0});
                sequential.assign(flat.leaves().size(), 0);
                queued.assign(flat.leaves().size(), 0);
            }
            else
            {
                driver.resize(flat.nets().size(), none);
                arrival.resize(flat.nets().size(), 0.0);
                level.resize(flat.leaves().size(), 0);
                cell.resize(flat.leaves().size(), Cell{INV, 0});
                sequential.resize(flat.leaves().size(), 0);
                queued.resize(flat.leaves().size(), 0);
            }
            const auto touch_leaf = [&](Index leaf) {
                const FlatConnectivity::Leaf &data = flat.leaves()[leaf];
                const auto it = cells.find(data.design);
                cell[leaf] = it == cells.end() ? Cell{INV, 0} : it->second;
                sequential[leaf] = !data.removed && it != cells.end() && it->second.function == DFF;
                push(leaf);
            };
            const auto touch_net = [&](Index net) {
                driver[net] = none;
                for (Index p : flat.net_pins(net))
                    if (flat.pins()[p].direction == SignalDirection::OUTPUT)
                        driver[net] = flat.pins()[p].leaf;
                if (driver[net] != none)
                    push(driver[net]);
                else
                    set_arrival(flat, net, 0.0);
            };
            if (all)
            {
                for (Index leaf = 0; leaf < flat.leaves().size(); ++leaf)
                    touch_leaf(leaf);
                for (Index net = 0; net < flat.nets().size(); ++net)
                    touch_net(net);
            }
            else
            {
                for (Index leaf : changes.leaves)
                    touch_leaf(leaf);
                for (Index pin : changes.pins)
                    push(flat.pins()[pin].leaf);
                for (Index net : changes.nets)
                    touch_net(net);
            }
            while (!heap.empty())
            {
                std::ranges::pop_heap(heap, std::greater<>{});
                const Index leaf = heap.back().second;
                heap.pop_back();
                queued[leaf] = 0;
                evaluate(flat, leaf);
            }
            worst_slack = 1e9;
            for (Index leaf = 0; leaf < flat.leaves().size(); ++leaf)
                if (sequential[leaf])
                {
                    const FlatConnectivity::Leaf &l = flat.leaves()[leaf];
                    for (Index p = l.first_pin; p < l.first_pin + l.pin_count; ++p)
                        if (flat.pins()[p].direction == SignalDirection::INPUT && flat.pins()[p].net != none)
                            worst_slack = std::min(worst_slack, 2000.0 - arrival[flat.pins()[p].net]);
                }
        }

        void push(Index leaf)
        {
            if (queued[leaf])
                return;
            queued[leaf] = 1;
            heap.emplace_back(level[leaf], leaf);
            std::ranges::push_heap(heap, std::greater<>{});
        }

        // Its output's arrival from its inputs'; its level one past its
        // combinational drivers'.
        void evaluate(const FlatConnectivity &flat, Index leaf)
        {
            const FlatConnectivity::Leaf &l = flat.leaves()[leaf];
            if (l.removed)
                return;
            double in = 0;
            std::uint32_t depth = 0;
            Index out = none;
            for (Index p = l.first_pin; p < l.first_pin + l.pin_count; ++p)
            {
                const FlatConnectivity::Pin &pin = flat.pins()[p];
                if (pin.net == none)
                    continue;
                if (pin.direction == SignalDirection::OUTPUT)
                    out = pin.net;
                else if (!sequential[leaf])
                {
                    in = std::max(in, arrival[pin.net]);
                    if (const Index d = driver[pin.net]; d != none && !sequential[d])
                        depth = std::max(depth, level[d] + 1);
                }
            }
            level[leaf] = depth;
            if (out == none)
                return;
            const double fanout = static_cast<double>(flat.net_pins(out).size()) - 1.0;
            set_arrival(flat, out, (sequential[leaf] ? 0.0 : in) + (cell[leaf].function == DFF ? 50.0 : 20.0) + 5.0 * fanout / kDrive[cell[leaf].size]);
        }

        void set_arrival(const FlatConnectivity &flat, Index net, double value)
        {
            if (arrival[net] == value)
                return;
            arrival[net] = value;
            for (Index p : flat.net_pins(net))
                if (const FlatConnectivity::Pin &sink = flat.pins()[p]; sink.direction == SignalDirection::INPUT && !sequential[sink.leaf])
                    push(sink.leaf);
        }
    };

    // Edits through WriteView, choosing candidates from the last snapshot
    // and checking each against the database.
    struct FakeOptimizer
    {
        Netlist &n;
        std::uniform_real_distribution<double> unit{0.0, 1.0};
        int64_t skipped = 0;

        PinId pin_named(InstanceId instance, const char *name) const
        {
            for (const PinId pin : n.handle->root.get_instance_pins(instance))
                if (n.handle->root.get_pin(pin)->name == name)
                    return pin;
            return PinId{};
        }

        InstanceId any(Function function)
        {
            auto &list = n.instances[function];
            return list.empty() ? InstanceId{} : list[std::uniform_int_distribution<size_t>(0, list.size() - 1)(n.rng)];
        }

        InstanceId any_combinational()
        {
            static constexpr std::array<Function, 4> kinds{INV, BUF, NAND2, NOR2};
            return any(kinds[std::uniform_int_distribution<size_t>(0, kinds.size() - 1)(n.rng)]);
        }

        void resize(WriteView &view, InstanceId instance, int step = 1)
        {
            const InstanceData *data = view.root().get_instance(instance);
            if (!data)
                return;
            const Cell cell = n.cells.at(data->reference_design);
            const auto size = static_cast<uint8_t>((cell.size + step + 3) % 3);
            view.update_instance(instance, {.reference_design = n.designs[cell.function][size]}).value();
        }

        void swap_pins(WriteView &view)
        {
            const InstanceId instance = any(unit(n.rng) < 0.5 ? NAND2 : NOR2);
            const PinId a = pin_named(instance, "A"), b = pin_named(instance, "B");
            if (!a.valid() || !b.valid())
                return void(++skipped);
            const NetId net_a = view.root().get_pin(a)->net, net_b = view.root().get_pin(b)->net;
            view.update_pin(a, {.net = net_b}).value();
            view.update_pin(b, {.net = net_a}).value();
        }

        void insert_buffer(WriteView &view, const FlatConnectivity &flat)
        {
            const Root &root = view.root();
            if (flat.nets().empty())
                return void(++skipped);
            // A net with at least two sinks still on it, a few tries.
            NetId id;
            std::vector<PinId> sinks;
            for (int attempt = 0; attempt < 16 && sinks.size() < 2; ++attempt)
            {
                sinks.clear();
                const auto net = static_cast<FlatConnectivity::Index>(std::uniform_int_distribution<size_t>(0, flat.nets().size() - 1)(n.rng));
                if (flat.nets()[net].supply || flat.nets()[net].removed)
                    continue;
                id = flat.nets()[net].canonical.net;
                for (const FlatConnectivity::Index p : flat.net_pins(net))
                    if (const PinId pin = flat.pins()[p].pin; flat.pins()[p].direction == SignalDirection::INPUT)
                        if (const PinData *data = root.get_pin(pin); data && data->net == id && data->name != "CK")
                            sinks.push_back(pin);
            }
            if (sinks.size() < 2)
                return void(++skipped);
            const NetId buffered = view.create_net({.schematic = n.schematic, .name = n.fresh("bn")}).value();
            const InstanceId buffer = view.create_instance({.schematic = n.schematic, .name = n.fresh("bu"), .reference_design = n.designs[BUF][1]}).value();
            n.instances[BUF].push_back(buffer);
            view.create_pin({.instance = buffer, .name = "A", .net = id}).value();
            view.create_pin({.instance = buffer, .name = "Z", .net = buffered}).value();
            for (size_t i = 0; i < sinks.size() / 2; ++i)
                view.update_pin(sinks[i], {.net = buffered}).value();
        }

        void remap(WriteView &view)
        {
            auto &nands = n.instances[NAND2];
            if (nands.empty())
                return void(++skipped);
            const size_t at = std::uniform_int_distribution<size_t>(0, nands.size() - 1)(n.rng);
            const InstanceId instance = nands[at];
            const NetId a = view.root().get_pin(pin_named(instance, "A"))->net;
            const NetId b = view.root().get_pin(pin_named(instance, "B"))->net;
            const NetId z = view.root().get_pin(pin_named(instance, "Z"))->net;
            nands[at] = nands.back();
            nands.pop_back();
            view.delete_instance(instance).value();

            const NetId inner = view.create_net({.schematic = n.schematic, .name = n.fresh("rn")}).value();
            const InstanceId nor = view.create_instance({.schematic = n.schematic, .name = n.fresh("ru"), .reference_design = n.designs[NOR2][0]}).value();
            view.create_pin({.instance = nor, .name = "A", .net = a}).value();
            view.create_pin({.instance = nor, .name = "B", .net = b}).value();
            view.create_pin({.instance = nor, .name = "Z", .net = inner}).value();
            const InstanceId inv = view.create_instance({.schematic = n.schematic, .name = n.fresh("ru"), .reference_design = n.designs[INV][0]}).value();
            view.create_pin({.instance = inv, .name = "A", .net = inner}).value();
            view.create_pin({.instance = inv, .name = "Z", .net = z}).value();
            n.instances[NOR2].push_back(nor);
            n.instances[INV].push_back(inv);
        }

        void pass(int64_t edits)
        {
            WriteView view(n.handle.get(), "optimize");
            // Dropped before the view ends, so the end of the write
            // patches it in place.
            const std::shared_ptr<const FlatConnectivity> current = view.connectivity(n.top).value();
            const FlatConnectivity &flat = *current;
            for (int64_t e = 0; e < edits; ++e)
            {
                const double r = unit(n.rng);
                if (r < 0.4)
                    resize(view, any_combinational());
                else if (r < 0.6)
                    swap_pins(view);
                else if (r < 0.8)
                    insert_buffer(view, flat);
                else if (r < 0.9)
                    remap(view);
                else
                {
                    const InstanceId instance = any_combinational();
                    resize(view, instance, 1);
                    resize(view, instance, -1);
                }
            }
        }
    };

    std::shared_ptr<const FlatConnectivity> connectivity(Netlist &n)
    {
        ReadView view(n.handle.get());
        return view.connectivity(n.top).value();
    }

    void BM_OptimizationLoop(benchmark::State &state)
    {
        Netlist netlist(state.range(0));
        const int64_t edits = state.range(1);
        const bool incremental = state.range(2) != 0;
        FakeSta full;
        IncrementalSta sta;
        FakeOptimizer optimizer{netlist};
        const auto time = [&](const FlatConnectivity &flat) {
            if (incremental)
                sta.update(flat, netlist.cells);
            else
                full.update(flat, netlist.cells);
        };

        auto start = std::chrono::steady_clock::now();
        time(*connectivity(netlist));
        state.counters["initial_ms"] = ms_since(start);

        double edits_ms = 0, connectivity_ms = 0, sta_ms = 0;
        for (auto _ : state)
        {
            start = std::chrono::steady_clock::now();
            optimizer.pass(edits);
            edits_ms += ms_since(start);

            start = std::chrono::steady_clock::now();
            const std::shared_ptr<const FlatConnectivity> flat = connectivity(netlist);
            connectivity_ms += ms_since(start);

            start = std::chrono::steady_clock::now();
            time(*flat);
            sta_ms += ms_since(start);
            // Const: GCC can put a double in a general register for the
            // non-const overload's "+m,r", corrupting it.
            benchmark::DoNotOptimize(std::as_const(sta.worst_slack));
            benchmark::DoNotOptimize(std::as_const(full.worst_slack));
        }
        if (incremental)
        {
            full.update(*connectivity(netlist), netlist.cells);
            state.counters["slack_error"] = std::abs(full.worst_slack - sta.worst_slack);
        }
        const auto per_pass = [&](double total) { return benchmark::Counter(total, benchmark::Counter::kAvgIterations); };
        state.counters["edits_ms"] = per_pass(edits_ms);
        state.counters["connectivity_ms"] = per_pass(connectivity_ms);
        state.counters["sta_ms"] = per_pass(sta_ms);
        state.counters["skipped"] = static_cast<double>(optimizer.skipped);
        state.counters["peak_rss_mb"] = peak_rss_mb();
    }
}

BENCHMARK(BM_OptimizationLoop)
    ->ArgsProduct({{10'000, 100'000, 1'000'000}, {1, 10, 100, 1000}, {0, 1}})
    ->ArgNames({"cells", "edits", "sta"})
    ->Iterations(5)
    ->Unit(benchmark::kMillisecond);
BENCHMARK_MAIN();
