// Times building and laying out a schematic, and draws it.
//
//   schematic_profile [--top NAME] [--open] [--around INSTANCE --count N |
//                     --show FILE] [--group PIN] [--svg FILE] FILE.v|FILE.lef ...
//
// --top: the module, else one nothing instantiates. --open: opens the blocks
// directly in it. --around: only that instance and the nearest N - 1 by
// connection. --show: only the instances and ports named in FILE, one a line,
// each route of them ending with an empty line; the nets between neighbours on
// a route get its color, and the first route is in one row. Else everything.
// --group: the cells shown that have a pin of that name, such as CK, on one net
// are one symbol.

#include "../scene.hpp"

#include "lef_reader.hpp"
#include "sv_reader.hpp"

#include <algorithm>
#include <array>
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

namespace
{
    std::string escaped(const std::string &text)
    {
        std::string out;
        for (const char c : text)
            out += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : std::string(1, c);
        return out;
    }

    // The end of a name too long for its place, which tells more than its start.
    std::string tail(const std::string &name, std::size_t most) { return name.size() <= most ? name : ".." + name.substr(name.size() + 2 - most); }

    // What each net between two neighbours on a route is drawn in.
    std::map<NetId, const char *> route_colors(const Scene &scene, const std::vector<std::vector<std::string>> &routes)
    {
        constexpr std::array kColors{"#d0021b", "#1e8e3e", "#8e24aa"};
        std::map<NetId, const char *> colors;
        const SceneLevel &top = scene.levels.front();
        for (std::size_t route = 0; route < routes.size(); ++route)
            for (std::size_t i = 0; i + 1 < routes[route].size(); ++i)
                for (std::size_t n = 0; n < top.nets.size(); ++n)
                {
                    bool from = false, to = false;
                    for (const GridPin &pin : top.graph.nets[n].pins)
                    {
                        const std::string &name = top.symbols[pin.node].name;
                        from |= pin.side == Side::RIGHT && name == routes[route][i];
                        to |= pin.side == Side::LEFT && name == routes[route][i + 1];
                    }
                    if (from && to)
                        colors.try_emplace(top.nets[n].net, kColors[route % kColors.size()]);
                }
        return colors;
    }

    std::size_t pins_shown(const SceneLevel &level, std::size_t net)
    {
        std::size_t total = 0;
        for (const GridPin &at : level.graph.nets[net].pins)
            for (const ScenePin &pin : level.symbols[at.node].pins)
                if (pin.pin.valid() && pin.side == at.side && pin.row == at.row)
                    total += pin.count;
        return total;
    }

    void draw(const Root &root, const Scene &scene, const std::map<NetId, const char *> &colors, const std::string &path)
    {
        constexpr int kScale = 10;
        std::ofstream svg(path);
        const GridLayout &top = scene.levels.front().layout;
        const int margin = 3;
        svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << (top.width + 2 * margin) * kScale << "\" height=\"" << (top.height + 2 * margin) * kScale
            << "\" font-family=\"Helvetica,Arial,sans-serif\" font-size=\"10\">\n<rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/>\n";
        for (const SceneLevel &level : scene.levels)
        {
            const auto x = [&](double at) { return (at + level.origin.x + margin) * kScale; };
            const auto y = [&](double at) { return (at + level.origin.y + margin) * kScale; };
            const auto text = [&](double tx, double ty, const char *anchor, const char *fill, const std::string &words)
            { svg << "<text x=\"" << x(tx) << "\" y=\"" << y(ty) + 3.5 << "\" text-anchor=\"" << anchor << "\" fill=\"" << fill << "\">" << escaped(words) << "</text>\n"; };
            for (std::size_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                const GridNode &node = level.graph.nodes[i];
                const GridPoint at = level.layout.nodes[i];
                const double middle = at.x + node.width / 2.0;
                if (symbol.instance.valid())
                {
                    const char *fill = symbol.kind == SymbolKind::CELL ? "#fdf6e3" : symbol.kind == SymbolKind::BLOCK ? "#e3eefd" : "#f6f8fb";
                    svg << "<rect x=\"" << x(at.x) << "\" y=\"" << y(at.y - 1) << "\" width=\"" << node.width * kScale << "\" height=\"" << 2 * node.rows * kScale << "\" fill=\"" << fill
                        << "\" stroke=\"#34506b\"/>\n";
                    text(middle, at.y, "middle", "#8a4b08", symbol.reference);
                    text(middle, at.y + 2 * node.rows - 0.3, "middle", "#55606b", tail(symbol.name, static_cast<std::size_t>(node.width * 1.8 + 4)));
                }
                else
                {
                    const double l = x(at.x), r = x(at.x + node.width), t = y(at.y - 0.8), b = y(at.y + 0.8), m = y(at.y);
                    svg << "<path d=\"M" << l << ' ' << t << "H" << r - 8 << "L" << r << ' ' << m << "L" << r - 8 << ' ' << b << "H" << l << "Z\" fill=\"#e9f5ea\" stroke=\"#2f6b3a\"/>\n";
                    text(middle - 0.4, at.y, "middle", "#2f6b3a", symbol.name);
                }
                for (const ScenePin &pin : symbol.pins)
                {
                    const bool right = pin.side == Side::RIGHT;
                    const double py = at.y + 2 * pin.row;
                    const double px = at.x + (right ? node.width : 0);
                    if (symbol.instance.valid() && symbol.kind != SymbolKind::OPEN_BLOCK)
                        text(px + (right ? -0.4 : 0.4), py, right ? "end" : "start", "#222222", pin_label(pin));
                    if (!pin.tied_to.empty())
                        text(px + (right ? 0.3 : -0.3), py, right ? "start" : "end", "#b00020", pin.tied_to);
                }
            }
            for (std::size_t n = 0; n < level.nets.size(); ++n)
            {
                const auto colored = colors.find(level.nets[n].net);
                const char *color = colored != colors.end() ? colored->second : level.nets[n].leads_on ? "#c06a00" : "#1f5fbf";
                // How many pins it has that aren't shown, at its driver.
                if (const std::size_t all = root.get_net_pins(level.nets[n].net).size(), shown = pins_shown(level, n); all > shown)
                    for (const GridPin &pin : level.graph.nets[n].pins)
                        if (pin.side == Side::RIGHT)
                            text(level.layout.nodes[pin.node].x + level.graph.nodes[pin.node].width + 0.2, level.layout.nodes[pin.node].y + 2 * pin.row - 0.8, "start",
                                 "#c06a00", "+" + std::to_string(all - shown));
                for (const GridLine &line : level.layout.nets[n].lines)
                    svg << "<path d=\"M" << x(line.a.x) << ' ' << y(line.a.y) << "L" << x(line.b.x) << ' ' << y(line.b.y) << "\" stroke=\"" << color << "\" stroke-width=\"" << (colored != colors.end() ? 2.4 : 1.2) << "\"/>\n";
                for (const GridPoint &point : level.layout.nets[n].junctions)
                    svg << "<circle cx=\"" << x(point.x) << "\" cy=\"" << y(point.y) << "\" r=\"2.6\" fill=\"" << color << "\"/>\n";
            }
        }
        svg << "</svg>\n";
    }
}

int main(int argc, char **argv)
{
    spdlog::set_level(spdlog::level::off); // its own errors are below
    std::string top_name, around, show, group, svg;
    std::size_t count = 40;
    bool open = false;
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
            svg = value();
        else if (arg == "--open")
            open = true;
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
    std::vector<OccurrenceOf<PinId>> path;
    for (std::size_t i = 0; i + 1 < routes[0].size(); ++i)
    {
        const InstanceId from = root.get_instance_by_name(top, routes[0][i]), to = root.get_instance_by_name(top, routes[0][i + 1]);
        if (!root.get_instance(from) || !root.get_instance(to))
            continue;
        for (const PinId out : root.get_instance_pins(from))
            for (const PinId in : root.get_instance_pins(to))
                if (const NetId net = root.get_pin(out)->net; root.get_net(net) && net == root.get_pin(in)->net && drives(out) && !drives(in))
                {
                    path.push_back({out, {}});
                    path.push_back({in, {}});
                }
    }
    contents.set_path(path);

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

    const auto start = std::chrono::steady_clock::now();
    const Scene scene = build_scene(root, contents);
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
    if (!svg.empty())
        draw(root, scene, route_colors(scene, routes), svg);
    return 0;
}
