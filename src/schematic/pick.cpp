#include "pick.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace le::schematic
{
    namespace
    {
        struct Box
        {
            double x0, y0, x1, y1;

            bool within(const Box &other) const { return x0 >= other.x0 && y0 >= other.y0 && x1 <= other.x1 && y1 <= other.y1; }
        };

        Box symbol_box(const SceneLevel &level, std::size_t symbol)
        {
            const GridPoint at = level.layout.nodes[symbol];
            const GridNode &node = level.graph.nodes[symbol];
            const double x = level.origin.x + at.x;
            const double y = level.origin.y + at.y - 1;
            return {x, y, x + node.width, y + kRowPitch * node.rows};
        }

        // `line` is a GridLine or one of a BUS_TAP's, which may be slanted: its
        // box is as good, being one unit wide.
        bool on_line(const auto &line, const GridPoint &origin, double x, double y, double reach)
        {
            const double x0 = std::min(line.a.x, line.b.x), x1 = std::max(line.a.x, line.b.x);
            const double y0 = std::min(line.a.y, line.b.y), y1 = std::max(line.a.y, line.b.y);
            return x >= origin.x + x0 - reach && x <= origin.x + x1 + reach && y >= origin.y + y0 - reach && y <= origin.y + y1 + reach;
        }
    }

    SchematicLayer layer_of(const Scene &scene, const SceneItem &item)
    {
        if (item.kind == SceneItem::Kind::NET)
            return SchematicLayer::NETS;
        if (item.kind == SceneItem::Kind::PIN)
            return SchematicLayer::PINS;
        switch (scene.levels[item.level].symbols[item.index].kind)
        {
        case SymbolKind::BLOCK:
        case SymbolKind::OPEN_BLOCK:
            return SchematicLayer::BLOCKS;
        case SymbolKind::INPUT_PORT:
        case SymbolKind::OUTPUT_PORT:
            return SchematicLayer::PORTS;
        case SymbolKind::BUS_TAP:
            return SchematicLayer::NETS;
        case SymbolKind::CELL:
        case SymbolKind::GROUP:
            break;
        }
        return SchematicLayer::CELLS;
    }

    std::optional<SceneItem> item_at(const Scene &scene, double x, double y, double reach, const std::function<bool(SchematicLayer)> &takes)
    {
        const bool takes_pins = takes(SchematicLayer::PINS);
        const bool takes_nets = takes(SchematicLayer::NETS);
        // A block's level comes after the one it is in.
        for (std::uint32_t l = static_cast<std::uint32_t>(scene.levels.size()); l-- > 0;)
        {
            const SceneLevel &level = scene.levels[l];
            std::optional<SceneItem> symbol_hit;
            std::optional<SceneItem> pin_hit;
            double nearest = reach;
            for (std::uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                const Box box = symbol_box(level, i);
                if (symbol.kind == SymbolKind::BUS_TAP)
                    continue; // its nets' wires
                if (x < box.x0 - reach || x > box.x1 + reach || y < box.y0 - reach || y > box.y1 + reach)
                    continue;
                const bool in_box = x >= box.x0 && x <= box.x1 && y >= box.y0 && y <= box.y1;
                // An open block's title is its first row.
                if (in_box && (symbol.kind != SymbolKind::OPEN_BLOCK || y <= box.y0 + kRowPitch))
                    if (const SceneItem item{SceneItem::Kind::SYMBOL, l, i}; takes(layer_of(scene, item)))
                        symbol_hit = item;
                // A port's symbol is its one pin.
                if (!takes_pins || !symbol.instance.valid())
                    continue;
                for (std::uint32_t p = 0; p < symbol.pins.size(); ++p)
                {
                    const double px = symbol.pins[p].side == Side::RIGHT ? box.x1 : box.x0;
                    const double py = box.y0 + 1 + kRowPitch * symbol.pins[p].row;
                    if (const double away = std::hypot(x - px, y - py); away <= nearest)
                    {
                        nearest = away;
                        pin_hit = SceneItem{SceneItem::Kind::PIN, l, i, p};
                    }
                }
            }
            if (pin_hit)
                return pin_hit;
            if (symbol_hit)
                return symbol_hit;
            if (takes_nets)
                for (std::uint32_t n = 0; n < level.nets.size(); ++n)
                    if (std::ranges::any_of(level.layout.nets[n].lines, [&](const GridLine &line) { return on_line(line, level.origin, x, y, reach); }) ||
                        std::ranges::any_of(tap_wires(level, n).lines, [&](const TapWires::Line &line) { return on_line(line, level.origin, x, y, reach); }))
                        return SceneItem{SceneItem::Kind::NET, l, n};
        }
        return std::nullopt;
    }

    std::vector<SceneItem> items_in(const Scene &scene, double x0, double y0, double x1, double y1, const std::function<bool(SchematicLayer)> &takes)
    {
        const Box area{std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1)};
        std::vector<SceneItem> items;
        std::vector<bool> taken_whole(scene.levels.size()); // the block it is in
        for (std::uint32_t l = 0; l < scene.levels.size(); ++l)
        {
            const SceneLevel &level = scene.levels[l];
            for (std::uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneItem item{SceneItem::Kind::SYMBOL, l, i};
                const bool taken = !taken_whole[l] && level.symbols[i].kind != SymbolKind::BUS_TAP && symbol_box(level, i).within(area) && takes(layer_of(scene, item));
                if (taken)
                    items.push_back(item);
                if (level.symbols[i].kind == SymbolKind::OPEN_BLOCK)
                    taken_whole[level.symbols[i].level] = taken || taken_whole[l];
            }
            if (taken_whole[l] || !takes(SchematicLayer::NETS))
                continue;
            for (std::uint32_t n = 0; n < level.nets.size(); ++n)
            {
                const std::vector<GridLine> &lines = level.layout.nets[n].lines;
                if (!lines.empty() && std::ranges::all_of(lines, [&](const GridLine &line)
                                                          {
                                                              return Box{static_cast<double>(level.origin.x + line.a.x), static_cast<double>(level.origin.y + line.a.y),
                                                                         static_cast<double>(level.origin.x + line.b.x), static_cast<double>(level.origin.y + line.b.y)}
                                                                  .within(area);
                                                          }))
                    items.push_back({SceneItem::Kind::NET, l, n});
            }
        }
        return items;
    }

    std::vector<SchematicObject> objects_of(const Scene &scene, const SceneItem &item)
    {
        const SceneLevel &level = scene.levels[item.level];
        const auto each_of = [&](const auto &ids)
        {
            std::vector<SchematicObject> objects;
            for (const auto id : ids)
                objects.push_back({id, level.occurrence});
            return objects;
        };
        if (item.kind == SceneItem::Kind::NET)
        {
            // A net may be several bits of one wire.
            const SceneNet &net = level.nets[item.index];
            std::vector<NetId> bits;
            for (const NetId bit : net.bits)
                if (std::ranges::find(bits, bit) == bits.end())
                    bits.push_back(bit);
            return each_of(bits.empty() ? std::vector{net.net} : bits);
        }
        const SceneSymbol &symbol = level.symbols[item.index];
        if (symbol.port.valid())
            return symbol.ports.empty() ? each_of(std::vector{symbol.port}) : each_of(symbol.ports);
        if (symbol.kind == SymbolKind::GROUP)
            return each_of(symbol.members);
        if (item.kind == SceneItem::Kind::PIN && !symbol.pins[item.pin].bits.empty())
            return each_of(symbol.pins[item.pin].bits);
        if (item.kind == SceneItem::Kind::PIN)
            return {{symbol.pins[item.pin].pin, level.occurrence}};
        return {{symbol.instance, level.occurrence}};
    }
}
