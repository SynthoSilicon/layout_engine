// Times building and laying out a schematic, and draws it.
//
//   schematic_profile [--top NAME] [--open] [--around INSTANCE --count N |
//                     --show FILE] [--group PIN] [--collapse] [--trees] [--svg FILE] FILE.v|FILE.lef|FILE.lib ...
//
// --top: the module, else one nothing instantiates. --open: opens the blocks
// directly in it. --around: only that instance and the nearest N - 1 by
// connection. --show: only the instances and ports named in FILE, one a line,
// each route of them ending with an empty line; the first route is the path, in
// one row and red. Else everything.
// --group: the cells shown that have a pin of that name, such as CK, on one net
// are one symbol. --trees: collapses buffer trees.

#include "../collapse.hpp"
#include "../routes.hpp"
#include "../scene.hpp"
#include "../svg.hpp"

#include "lef_reader.hpp"
#include "sv_reader.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace le;
using namespace le::schematic;

int main(int argc, char **argv)
{
    spdlog::set_level(spdlog::level::off); // its own errors are below
    std::string top_name, around, show, group, svg_file;
    std::size_t count = 40;
    bool open = false, collapsed = false, trees = false;
    CellLogicLibrary logic;
    std::vector<std::string> verilog;
    Root root;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        const auto value = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (arg == "--top")
            top_name = value();
        else if (arg == "--around")
            around = value();
        else if (arg == "--show")
            show = value();
        else if (arg == "--group")
            group = value();
        else if (arg == "--count")
            count = std::stoul(value());
        else if (arg == "--svg")
            svg_file = value();
        else if (arg == "--open")
            open = true;
        else if (arg == "--collapse")
            collapsed = true;
        else if (arg == "--trees")
            trees = true;
        else if (arg.ends_with(".lib") || arg.ends_with(".lib.gz"))
        {
            if (const auto read = read_cell_logic(arg, logic); !read)
                return std::fprintf(stderr, "%s\n", read.error().c_str()), 1;
        }
        else if (arg.ends_with(".lef"))
        {
            if (LEFReader().read_lef(arg, root, "lef") != 0)
                return std::fprintf(stderr, "can't read %s\n", arg.c_str()), 1;
        }
        else
            verilog.push_back(arg);
    }
    if (SVReader().read_netlist(verilog, root, "netlist") != 0)
        return std::fprintf(stderr, "can't read the netlist\n"), 1;

    SchematicId top;
    root.for_each_design_id(
        [&](DesignId id)
        {
            const DesignData &design = *root.get_design(id);
            const SchematicId schematic = root.get_design_schematic(id);
            if (!root.get_schematic(schematic) || root.get_schematic_instances(schematic).empty())
                return;
            if (top_name.empty() ? root.get_design_instances(id).empty() : design.name == top_name)
                top = schematic;
        });
    if (!top.valid())
        return std::fprintf(stderr, "no such module\n"), 1;

    Contents contents(top);
    std::vector<std::vector<std::string>> routes(1);
    if (!show.empty())
    {
        std::ifstream file(show);
        for (std::string name; std::getline(file, name);)
        {
            if (name.empty())
            {
                routes.emplace_back();
                continue;
            }
            routes.back().push_back(name);
            if (const InstanceId instance = root.get_instance_by_name(top, name); root.get_instance(instance))
                contents.add({instance, {}});
            else if (const PortId port = root.get_port_by_name(top, name); root.get_port(port))
                contents.add(port);
            else
                return std::fprintf(stderr, "no instance or port %s\n", name.c_str()), 1;
        }
    }
    else if (around.empty())
        contents.add_all(root);
    else
    {
        std::deque<InstanceId> next{root.get_instance_by_name(top, around)};
        std::set<InstanceId> seen(next.begin(), next.end());
        if (!root.get_instance(next.front()))
            return std::fprintf(stderr, "no instance %s\n", around.c_str()), 1;
        for (std::size_t added = 0; added < count && !next.empty(); ++added)
        {
            const InstanceId at = next.front();
            next.pop_front();
            contents.add({at, {}});
            for (const PinId pin : root.get_instance_pins(at))
                if (const NetId net = root.get_pin(pin)->net; root.get_net(net) && root.get_net_pins(net).size() < 20)
                    for (const PinId other : root.get_net_pins(net))
                        if (const InstanceId to = root.get_pin(other)->instance; seen.insert(to).second)
                            next.push_back(to);
        }
    }
    if (open)
        for (const InstanceId instance : root.get_schematic_instances(top))
            if (contents.shows({instance, {}}))
                contents.open(root, {instance, {}});

    // The first route in one row: the pins on the nets between neighbours.
    const auto drives = [&](PinId pin)
    {
        const PinData &data = *root.get_pin(pin);
        const AbstractId abstract = root.get_design_abstract(root.get_instance(data.instance)->reference_design);
        const TerminalData *terminal = root.get_abstract(abstract) ? root.get_terminal(root.get_terminal_by_name(abstract, data.name)) : nullptr;
        return terminal && terminal->direction == SignalDirection::OUTPUT;
    };
    std::vector<PathPoint> path;
    for (std::size_t i = 0; i + 1 < routes[0].size(); ++i)
    {
        const InstanceId from = root.get_instance_by_name(top, routes[0][i]), to = root.get_instance_by_name(top, routes[0][i + 1]);
        if (!root.get_instance(from) || !root.get_instance(to))
            continue;
        for (const PinId out : root.get_instance_pins(from))
            for (const PinId in : root.get_instance_pins(to))
                if (const NetId net = root.get_pin(out)->net; root.get_net(net) && net == root.get_pin(in)->net && drives(out) && !drives(in))
                {
                    path.push_back(OccurrenceOf<PinId>{out, {}});
                    path.push_back(OccurrenceOf<PinId>{in, {}});
                }
    }
    show_path(root, contents, path);

    if (!group.empty())
    {
        std::map<NetId, std::set<InstanceId>> on;
        for (const InstanceId instance : contents.instances({}))
            for (const PinId pin : root.get_instance_pins(instance))
                if (root.get_pin(pin)->name == group)
                    on[root.get_pin(pin)->net].insert(instance);
        for (const auto &[net, members] : on)
            contents.group({}, members);
    }

    if (collapsed)
        collapse(root, logic, contents);
    if (trees)
    {
        const auto from = std::chrono::steady_clock::now();
        collapse(root, logic, contents, {.buses = false, .registers = false, .buffers = false, .trees = true});
        std::printf("trees_ms=%.1f\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
    }

    const auto start = std::chrono::steady_clock::now();
    const Scene scene = build_scene(root, contents, {.logic = &logic});
    const double scene_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::size_t symbols = 0, nets = 0, crossings = 0;
    double layout_ms = 0;
    for (const SceneLevel &level : scene.levels)
    {
        symbols += level.symbols.size();
        nets += level.nets.size();
        crossings += count_crossings(level.layout);
        const auto from = std::chrono::steady_clock::now();
        (void)lay_out(level.graph, SceneOptions{}.grid);
        layout_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
    }
    std::printf("symbols=%zu nets=%zu crossings=%zu scene_ms=%.1f layout_ms=%.1f\n", symbols, nets, crossings, scene_ms, layout_ms);
    if (!svg_file.empty())
        std::ofstream(svg_file) << svg(scene);
    return 0;
}
