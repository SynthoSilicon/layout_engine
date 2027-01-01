#include "svg.hpp"

#include <sstream>
#include <utility>

namespace le::schematic
{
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
    }

    std::string svg(const Scene &scene)
    {
        constexpr int kScale = 10;
        std::ostringstream svg;
        svg.precision(10); // never 1e+06
        const GridLayout top = scene.levels.empty() ? GridLayout{} : scene.levels.front().layout;
        const int margin = 3;
        svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << (top.width + 2 * margin) * kScale << "\" height=\"" << (top.height + 2 * margin) * kScale
            << "\" font-family=\"Helvetica,Arial,sans-serif\" font-size=\"10\">\n<rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/>\n";
        for (const SceneLevel &level : scene.levels)
        {
            const auto x = [&](double at) { return (at + level.origin.x + margin) * kScale; };
            const auto y = [&](double at) { return (at + level.origin.y + margin) * kScale; };
            const auto text = [&](double tx, double ty, const char *anchor, const char *fill, const std::string &words)
            { svg << "<text x=\"" << x(tx) << "\" y=\"" << y(ty) + 3.5 << "\" text-anchor=\"" << anchor << "\" fill=\"" << fill << "\">" << escaped(words) << "</text>\n"; };
            const auto path_of = [&](const SymbolDrawing::Outline &outline, double left, double top)
            {
                char command = 'M';
                svg << "<path d=\"";
                for (const DrawPoint &point : outline.points)
                    svg << std::exchange(command, 'L') << left + point.x * kScale << ' ' << top + point.y * kScale;
                svg << (outline.closed ? "Z\" fill=\"#fdf6e3\"" : "\" fill=\"none\"") << " stroke=\"#34506b\"/>\n";
            };
            for (std::size_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                if (symbol.kind == SymbolKind::BUS_TAP)
                    continue; // its nets' wires
                const GridNode &node = level.graph.nodes[i];
                const GridPoint at = level.layout.nodes[i];
                const double middle = at.x + node.width / 2.0;
                const SymbolDrawing *drawing = symbol.drawing ? &scene.drawings[*symbol.drawing] : nullptr;
                if (symbol.instance.valid() && drawing)
                {
                    // A group's others, behind it.
                    if (symbol.kind == SymbolKind::GROUP)
                        for (const SymbolDrawing::Outline &outline : drawing->outlines)
                            if (outline.closed)
                                path_of(outline, x(at.x) + 3, y(at.y) + 3);
                    for (const SymbolDrawing::Outline &outline : drawing->outlines)
                        path_of(outline, x(at.x), y(at.y));
                    for (const DrawPoint &bubble : drawing->bubbles)
                        svg << "<circle cx=\"" << x(at.x + bubble.x) << "\" cy=\"" << y(at.y + bubble.y) << "\" r=\"" << kBubbleRadius * kScale
                            << "\" fill=\"#ffffff\" stroke=\"#34506b\"/>\n";
                    for (const std::vector<SymbolDrawing::Text> *texts : {&drawing->texts, &drawing->pin_names})
                        for (const SymbolDrawing::Text &each : *texts)
                            svg << "<text x=\"" << x(at.x + each.at.x) << "\" y=\"" << y(at.y + each.at.y) + 3.5 * each.size << "\" font-size=\"" << 10 * each.size
                                << "\" text-anchor=\"" << (each.align == 0 ? "start" : each.align == 1 ? "end" : "middle") << "\" fill=\"#222222\">" << escaped(each.words)
                                << "</text>\n";
                    text(middle, at.y, "middle", "#8a4b08", symbol.reference);
                    text(middle, at.y + 2 * node.rows + (symbol.kind == SymbolKind::GROUP ? 0.05 : -0.3), "middle", "#55606b", tail(symbol.name, static_cast<std::size_t>(node.width * 1.8 + 4)));
                }
                else if (symbol.instance.valid())
                {
                    const char *fill = symbol.kind == SymbolKind::CELL ? "#fdf6e3" : symbol.kind == SymbolKind::BLOCK ? "#e3eefd" : "#f6f8fb";
                    svg << "<rect x=\"" << x(at.x) << "\" y=\"" << y(at.y - 1) << "\" width=\"" << node.width * kScale << "\" height=\"" << 2 * node.rows * kScale << "\" fill=\"" << fill
                        << "\" stroke=\"#34506b\"/>\n";
                    text(middle, at.y, "middle", "#8a4b08", symbol.reference);
                    text(middle, at.y + 2 * node.rows + (symbol.kind == SymbolKind::GROUP ? 0.05 : -0.3), "middle", "#55606b", tail(symbol.name, static_cast<std::size_t>(node.width * 1.8 + 4)));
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
                    if (symbol.instance.valid() && symbol.kind != SymbolKind::OPEN_BLOCK && !drawing)
                        text(px + (right ? -0.4 : 0.4), py, right ? "end" : "start", "#222222", pin_label(pin));
                    if (!pin.tied_to.empty())
                        text(px + (right ? 0.3 : -0.3), py, right ? "start" : "end", "#b00020", pin.tied_to);
                }
            }
            for (std::size_t n = 0; n < level.nets.size(); ++n)
            {
                const char *color = level.nets[n].leads_on ? "#c06a00" : "#1f5fbf";
                // At its driver: how many bits it is, and pins that aren't shown.
                std::string words = level.nets[n].bits.empty() ? "" : "/" + std::to_string(level.nets[n].bits.size());
                if (level.nets[n].pins_not_shown > 0)
                    words += (words.empty() ? "+" : " +") + std::to_string(level.nets[n].pins_not_shown);
                if (!words.empty())
                    for (const GridPin &pin : level.graph.nets[n].pins)
                        if (pin.side == Side::RIGHT && level.symbols[pin.node].kind != SymbolKind::BUS_TAP)
                            text(level.layout.nodes[pin.node].x + level.graph.nodes[pin.node].width + (level.symbols[pin.node].kind == SymbolKind::GROUP ? 0.6 : 0.2), level.layout.nodes[pin.node].y + 2 * pin.row - 0.8, "start",
                                 level.nets[n].pins_not_shown > 0 ? "#c06a00" : color, words);
                const auto wire = [&](const auto &line, const char *stroke, double width)
                {
                    svg << "<path d=\"M" << x(line.a.x) << ' ' << y(line.a.y) << "L" << x(line.b.x) << ' ' << y(line.b.y) << "\" stroke=\"" << stroke
                        << "\" stroke-width=\"" << width << "\"/>\n";
                };
                for (const GridLine &line : level.layout.nets[n].lines)
                    wire(line, color, level.nets[n].bits.empty() ? 1.2 : 3);
                const TapWires taps = tap_wires(level, n);
                for (const TapWires::Line &line : taps.lines)
                    wire(line, color, level.nets[n].bits.empty() ? 1.2 : 3);
                for (const SymbolDrawing::Text &name : taps.names)
                    text(name.at.x, name.at.y, name.align == 0 ? "start" : "end", color, name.words);
                for (const GridLine &line : level.nets[n].on_path)
                    wire(line, "#d0021b", 2.4);
                for (const GridPoint &point : level.layout.nets[n].junctions)
                    svg << "<circle cx=\"" << x(point.x) << "\" cy=\"" << y(point.y) << "\" r=\"2.6\" fill=\"" << color << "\"/>\n";
            }
        }
        svg << "</svg>\n";
        return svg.str();
    }
}
