#include "schematic_panel.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace le::gui
{
    namespace
    {
        using schematic::GridLine;
        using schematic::GridNode;
        using schematic::GridPoint;
        using schematic::kRowPitch;
        using schematic::Scene;
        using schematic::SceneItem;
        using schematic::SceneLevel;
        using schematic::SceneNet;
        using schematic::ScenePin;
        using schematic::SceneSymbol;
        using schematic::Side;
        using schematic::SymbolKind;

        constexpr double kMargin = 2;         // around a fitted scene, in grid units
        constexpr double kLargestFit = 14;    // pixels per unit, so that one cell doesn't fill the window
        constexpr double kSmallest = 0.05;
        constexpr double kLargest = 80;
        constexpr float kReachPx = 4;         // how near a click has to be
        constexpr float kDragPx = 4;          // less is a click
        constexpr float kSmallestText = 5;    // in pixels; smaller can't be read

        // On black, as the design view is.
        constexpr ImU32 kCellFill = IM_COL32(38, 44, 54, 255);
        constexpr ImU32 kBlockFill = IM_COL32(30, 48, 76, 255);
        constexpr ImU32 kOpenBlockFill = IM_COL32(14, 18, 26, 255);
        constexpr ImU32 kOutline = IM_COL32(126, 158, 192, 255);
        constexpr ImU32 kPort = IM_COL32(110, 190, 130, 255);
        constexpr ImU32 kPortFill = IM_COL32(22, 46, 30, 255);
        constexpr ImU32 kNet = IM_COL32(92, 146, 230, 255);
        constexpr ImU32 kNetLeadsOn = IM_COL32(226, 146, 50, 255);
        constexpr ImU32 kPath = IM_COL32(255, 70, 80, 255);
        constexpr ImU32 kType = IM_COL32(232, 190, 120, 255);
        constexpr ImU32 kName = IM_COL32(180, 190, 200, 255);
        constexpr ImU32 kPinName = IM_COL32(225, 225, 225, 255);
        constexpr ImU32 kTied = IM_COL32(255, 130, 140, 255);
        constexpr ImU32 kSelected = IM_COL32(255, 255, 255, 255);
        constexpr ImU32 kHovered = IM_COL32(255, 255, 255, 110);

        std::pair<ImVec2, ImVec2> corners(const ImVec2 &a, const ImVec2 &b)
        {
            return {ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y))};
        }

        bool shown(const GuiProvider::SchematicView &view, SchematicLayer layer) { return view.visible[static_cast<size_t>(layer)]; }

        SchematicLayer layer_of(SymbolKind kind)
        {
            switch (kind)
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

        // Where a symbol of an Instance or Port is, in the top's grid units.
        std::optional<GridPoint> find_object(const Scene &scene, const SchematicObject &object)
        {
            for (const SceneLevel &level : scene.levels)
                if (level.occurrence == object.occurrence)
                    for (size_t i = 0; i < level.symbols.size(); ++i)
                    {
                        const SceneSymbol &symbol = level.symbols[i];
                        const auto *instance = std::get_if<InstanceId>(&object.id);
                        const auto *port = std::get_if<PortId>(&object.id);
                        if ((instance && (symbol.instance == *instance || std::ranges::find(symbol.members, *instance) != symbol.members.end())) ||
                            (port && symbol.port.valid() && (symbol.port == *port || std::ranges::find(symbol.ports, *port) != symbol.ports.end())))
                            return GridPoint{level.origin.x + level.layout.nodes[i].x, level.origin.y + level.layout.nodes[i].y};
                    }
            return std::nullopt;
        }

        std::string describe(const Scene &scene, const SceneItem &item)
        {
            const SceneLevel &level = scene.levels[item.level];
            if (item.kind == SceneItem::Kind::NET)
            {
                const SceneNet &net = level.nets[item.index];
                return "net " + net.name + (net.bits.empty() ? "" : "\n" + std::to_string(net.bits.size()) + " bits") + (net.pins_not_shown > 0 ? "\n" + std::to_string(net.pins_not_shown) + " pins not shown" : "") +
                       (net.leads_on ? "\ndouble-click to show the rest" : "");
            }
            const SceneSymbol &symbol = level.symbols[item.index];
            if (item.kind == SceneItem::Kind::PIN)
                return "pin " + symbol.name + "/" + pin_label(symbol.pins[item.pin]);
            if (symbol.port.valid())
                return "port " + symbol.name;
            std::string text = symbol.name + "\n" + symbol.reference;
            if (symbol.kind == SymbolKind::BLOCK)
                text += "\ndouble-click to open";
            else if (symbol.kind == SymbolKind::OPEN_BLOCK)
                text += "\ndouble-click to close";
            else if (symbol.kind == SymbolKind::GROUP)
                text += "\ndouble-click to show each";
            return text;
        }

        // Whether a pin, or a bit of the bus it stands for, is in the selection.
        bool pin_in(const std::set<SchematicObject> &selected, const Occurrence &occurrence, const ScenePin &pin)
        {
            return !selected.empty() && ((pin.pin.valid() && selected.contains({pin.pin, occurrence})) ||
                                         std::ranges::any_of(pin.bits, [&](PinId bit) { return selected.contains({bit, occurrence}); }));
        }

        // The symbol beside another one: that whose middle is nearest to its.
        // Never a BUS_TAP, which is no object of the netlist.
        std::optional<uint32_t> nearest_symbol(const SceneLevel &level, uint32_t symbol)
        {
            const auto middle = [&](uint32_t i)
            {
                const GridPoint &at = level.layout.nodes[i];
                return std::pair(at.x + level.graph.nodes[i].width / 2.0, at.y + level.graph.nodes[i].rows);
            };
            const auto [x, y] = middle(symbol);
            std::optional<uint32_t> nearest;
            double least = 0;
            for (uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const auto [other_x, other_y] = middle(i);
                const double away = std::hypot(other_x - x, other_y - y);
                if (i != symbol && level.symbols[i].kind != SymbolKind::BUS_TAP && (!nearest || away < least))
                {
                    nearest = i;
                    least = away;
                }
            }
            return nearest;
        }

        // What stays where it is for a net: the symbol that drives it, else one
        // on it, else one beside where it parts from a bus.
        uint32_t symbol_at(const SceneLevel &level, uint32_t net)
        {
            const std::vector<schematic::GridPin> &pins = level.graph.nets[net].pins;
            const auto is_symbol = [&](const schematic::GridPin &pin) { return level.symbols[pin.node].kind != SymbolKind::BUS_TAP; };
            auto at = std::ranges::find_if(pins, [&](const schematic::GridPin &pin) { return pin.side == Side::RIGHT && is_symbol(pin); });
            if (at == pins.end())
                at = std::ranges::find_if(pins, is_symbol);
            return at != pins.end() ? at->node : nearest_symbol(level, pins.front().node).value_or(pins.front().node);
        }

        // The net a pin, or a port's symbol, is on.
        std::optional<uint32_t> net_at(const SceneLevel &level, uint32_t symbol, uint32_t pin)
        {
            const ScenePin &at = level.symbols[symbol].pins[pin];
            for (uint32_t n = 0; n < level.graph.nets.size(); ++n)
                if (std::ranges::find(level.graph.nets[n].pins, schematic::GridPin{symbol, at.side, at.row}) != level.graph.nets[n].pins.end())
                    return n;
            return std::nullopt;
        }
    }

    ImVec2 SchematicPanel::to_screen(double x, double y) const
    {
        return {origin_.x + static_cast<float>((x - pan_x_) * scale_), origin_.y + static_cast<float>((y - pan_y_) * scale_)};
    }

    void SchematicPanel::fit(double x0, double y0, double x1, double y1)
    {
        const double width = std::max(1.0, x1 - x0);
        const double height = std::max(1.0, y1 - y0);
        scale_ = std::clamp(std::min(size_.x / width, size_.y / height), kSmallest, kLargest);
        pan_x_ = (x0 + x1) / 2 - size_.x / scale_ / 2;
        pan_y_ = (y0 + y1) / 2 - size_.y / scale_ / 2;
    }

    // Fits a scene of other contents. One that came of a double-click or the
    // menu keeps something in its place, or at least the zoom when something
    // was hidden, and an edit of the netlist keeps the view.
    void SchematicPanel::place_view(const GuiProvider::SchematicView &view)
    {
        if (view.scene->levels.empty())
        {
            scale_ = 0;
            scene_number_ = view.scene_number;
            return;
        }
        const bool other_contents = contents_version_ != view.contents_version;
        if (scale_ != 0 && scene_number_ == view.scene_number)
            return;
        const std::optional<GridPoint> kept = keep_ && other_contents ? find_object(*view.scene, *keep_) : std::nullopt;
        if (kept && scale_ != 0)
        {
            pan_x_ = kept->x - (keep_at_.x - origin_.x) / scale_;
            pan_y_ = kept->y - (keep_at_.y - origin_.y) / scale_;
        }
        else if ((other_contents && zoom_kept_for_ != view.contents_version) || scale_ == 0)
        {
            const schematic::GridLayout &all = view.scene->levels.front().layout;
            fit(-kMargin, -kMargin, all.width + kMargin, all.height + kMargin);
            if (scale_ > kLargestFit)
            {
                scale_ = kLargestFit;
                pan_x_ = all.width / 2.0 - size_.x / scale_ / 2;
                pan_y_ = all.height / 2.0 - size_.y / scale_ / 2;
            }
        }
        if (other_contents)
            keep_.reset();
        scene_number_ = view.scene_number;
        contents_version_ = view.contents_version;
    }

    void SchematicPanel::fit_selection(const GuiProvider::SchematicView &view)
    {
        const std::set<SchematicObject> selected(view.selected.begin(), view.selected.end());
        std::optional<ImVec4> box;
        const auto add = [&](double x0, double y0, double x1, double y1)
        {
            const ImVec4 each(static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1), static_cast<float>(y1));
            box = box ? ImVec4(std::min(box->x, each.x), std::min(box->y, each.y), std::max(box->z, each.z), std::max(box->w, each.w)) : each;
        };
        const Scene &scene = *view.scene;
        for (uint32_t l = 0; l < scene.levels.size(); ++l)
        {
            const SceneLevel &level = scene.levels[l];
            for (uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                if (std::ranges::any_of(objects_of(scene, {SceneItem::Kind::SYMBOL, l, i}), [&](const SchematicObject &object) { return selected.contains(object); }) ||
                    std::ranges::any_of(symbol.pins, [&](const ScenePin &pin) { return pin_in(selected, level.occurrence, pin); }))
                {
                    const double x = level.origin.x + level.layout.nodes[i].x;
                    const double y = level.origin.y + level.layout.nodes[i].y - 1;
                    add(x, y, x + level.graph.nodes[i].width, y + kRowPitch * level.graph.nodes[i].rows);
                }
            }
            for (size_t n = 0; n < level.nets.size(); ++n)
                if (std::ranges::any_of(level.nets[n].nets, [&](NetId net) { return selected.contains({net, level.occurrence}); }))
                    for (const GridLine &line : level.layout.nets[n].lines)
                        add(level.origin.x + line.a.x, level.origin.y + line.a.y, level.origin.x + line.b.x, level.origin.y + line.b.y);
        }
        if (box)
            fit(box->x - kMargin, box->y - kMargin, box->z + kMargin, box->w + kMargin);
    }

    std::optional<SceneItem> SchematicPanel::item_under_mouse(const GuiProvider::SchematicView &view) const
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        return item_at(*view.scene, pan_x_ + (mouse.x - origin_.x) / scale_, pan_y_ + (mouse.y - origin_.y) / scale_, std::min(kReachPx / scale_, 1.0),
                       [&](SchematicLayer layer) { return view.visible[static_cast<size_t>(layer)] && view.selectable[static_cast<size_t>(layer)]; });
    }

    void SchematicPanel::double_click(GuiProvider &provider, const Scene &scene, const SceneItem &item)
    {
        const SceneLevel &level = scene.levels[item.level];
        std::optional<uint32_t> net;
        uint32_t held = item.index; // the symbol that stays where it is
        std::function<bool()> change;
        if (item.kind == SceneItem::Kind::NET)
        {
            net = item.index;
            held = symbol_at(level, item.index);
        }
        else
        {
            const SceneSymbol &symbol = level.symbols[item.index];
            const OccurrenceOf<InstanceId> instance{symbol.instance, level.occurrence};
            if (item.kind == SceneItem::Kind::PIN)
                net = net_at(level, item.index, item.pin);
            else if (symbol.port.valid())
                net = net_at(level, item.index, 0);
            else if (symbol.kind == SymbolKind::GROUP)
                change = [&provider, instance] { return provider.ungroup_in_schematic(instance); };
            else if (symbol.kind == SymbolKind::BLOCK || symbol.kind == SymbolKind::OPEN_BLOCK)
                change = [&provider, instance] { return provider.toggle_schematic_block(instance); };
        }
        if (net)
        {
            std::vector<OccurrenceOf<NetId>> followed;
            for (const SchematicObject &each : objects_of(scene, {SceneItem::Kind::NET, item.level, *net}))
                followed.push_back({std::get<NetId>(each.id), each.occurrence});
            change = [&provider, followed = std::move(followed)] { return provider.follow_schematic_nets(followed); };
        }
        if (!change)
            return;
        const SchematicObject keep = objects_of(scene, {SceneItem::Kind::SYMBOL, item.level, held}).front();
        const ImVec2 at = to_screen(level.origin.x + level.layout.nodes[held].x, level.origin.y + level.layout.nodes[held].y);
        waiting_ = [this, change = std::move(change), keep, at]
        {
            if (!change())
                return;
            keep_ = keep;
            keep_at_ = at;
        };
    }

    void SchematicPanel::open_menu(const Scene &scene, const SceneItem &item)
    {
        const SceneLevel &level = scene.levels[item.level];
        menu_ = {};
        menu_.objects = objects_of(scene, item);
        uint32_t held = item.index;
        if (item.kind == SceneItem::Kind::NET)
        {
            menu_.title = "net " + level.nets[item.index].name;
            menu_.is_bus = !level.nets[item.index].bits.empty();
            held = symbol_at(level, item.index);
        }
        else
        {
            const SceneSymbol &symbol = level.symbols[item.index];
            menu_.title = item.kind == SceneItem::Kind::PIN ? symbol.name + "/" + pin_label(symbol.pins[item.pin]) : symbol.name;
            // One pin of a group's is what is on its net, not all of the group.
            if (symbol.kind == SymbolKind::GROUP && item.kind == SceneItem::Kind::PIN)
            {
                const std::optional<uint32_t> net = net_at(level, item.index, item.pin);
                menu_.can_trace = net.has_value();
                if (net)
                {
                    menu_.objects = objects_of(scene, {SceneItem::Kind::NET, item.level, *net});
                    menu_.is_bus = !level.nets[*net].bits.empty();
                }
            }
            menu_.is_bus |= !symbol.ports.empty() || (item.kind == SceneItem::Kind::PIN && !symbol.pins[item.pin].bits.empty());
            menu_.can_hide = item.kind == SceneItem::Kind::SYMBOL && (!symbol.port.valid() || level.occurrence.empty());
        }
        menu_.keep = objects_of(scene, {SceneItem::Kind::SYMBOL, item.level, held}).front();
        menu_.at = to_screen(level.origin.x + level.layout.nodes[held].x, level.origin.y + level.layout.nodes[held].y);
        if (menu_.can_hide)
            if (const std::optional<uint32_t> nearest = nearest_symbol(level, item.index))
            {
                menu_.neighbour = objects_of(scene, {SceneItem::Kind::SYMBOL, item.level, *nearest}).front();
                menu_.neighbour_at = to_screen(level.origin.x + level.layout.nodes[*nearest].x, level.origin.y + level.layout.nodes[*nearest].y);
            }
        ImGui::OpenPopup("schematic_menu");
    }

    void SchematicPanel::draw_menu(GuiProvider &provider, const GuiProvider::SchematicView &view)
    {
        if (!ImGui::BeginPopup("schematic_menu"))
            return;
        if (menu_.objects.empty())
        {
            draw_collapse_menu(provider, view);
            ImGui::EndPopup();
            return;
        }
        ImGui::TextDisabled("%s", menu_.title.c_str());
        ImGui::Separator();
        const auto trace = [&](const char *label, bool fanin, bool all)
        {
            if (!ImGui::MenuItem(label, nullptr, false, menu_.can_trace && (!all || view.knows_registers)))
            {
                if (all && !view.knows_registers)
                    ImGui::SetItemTooltip("Needs to know which cells are registers: schematic_read_liberty");
                return;
            }
            waiting_ = [this, &provider, objects = menu_.objects, keep = menu_.keep, at = menu_.at, fanin, all]
            {
                const std::expected<bool, std::string> changed = provider.trace_in_schematic(objects, fanin, all);
                error_ = changed ? "" : changed.error();
                if (!changed || !*changed)
                    return;
                keep_ = keep;
                keep_at_ = at;
            };
        };
        trace("Show what drives it", true, false);
        trace("Show what it drives", false, false);
        trace("Show its fanin up to registers", true, true);
        trace("Show its fanout up to registers", false, true);
        if (menu_.can_hide)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("Hide"))
                waiting_ = [this, &provider, objects = menu_.objects, neighbour = menu_.neighbour, at = menu_.neighbour_at]
                {
                    const uint64_t version = provider.hide_in_schematic(objects);
                    if (version == 0)
                        return;
                    keep_ = neighbour;
                    keep_at_ = at;
                    zoom_kept_for_ = version;
                };
        }
        if (menu_.is_bus && view.joins_buses)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("Show each bit of every bus"))
                waiting_ = [&provider] { provider.split_schematic_buses(); };
        }
        ImGui::EndPopup();
    }

    void SchematicPanel::draw_collapse_menu(GuiProvider &provider, const GuiProvider::SchematicView &view)
    {
        const auto collapse = [&](const char *label, const schematic::CollapseOptions &options)
        {
            const bool needs_logic = options.registers || options.buffers;
            if (ImGui::MenuItem(label, nullptr, false, !needs_logic || view.knows_registers))
                waiting_ = [&provider, options] { provider.collapse_schematic(options); };
            else if (needs_logic && !view.knows_registers)
                ImGui::SetItemTooltip("Needs to know what cells do: schematic_read_liberty");
        };
        collapse("Collapse buses", {.buses = true, .registers = false, .buffers = false});
        collapse("Collapse registers", {.buses = false, .registers = true, .buffers = false});
        collapse("Collapse buffer chains", {.buses = false, .registers = false, .buffers = true});
        collapse("Collapse all", {});
        ImGui::Separator();
        if (ImGui::MenuItem("Expand all"))
            waiting_ = [&provider] { provider.expand_schematic(); };
    }

    void SchematicPanel::handle_keys(GuiProvider &provider, const GuiProvider::SchematicView &view)
    {
        const ImGuiIO &io = ImGui::GetIO();
        if (io.WantTextInput)
            return;
        const auto zoom_about_mouse = [&](double factor)
        {
            const double scale = std::clamp(scale_ * factor, kSmallest, kLargest);
            const double x = (io.MousePos.x - origin_.x);
            const double y = (io.MousePos.y - origin_.y);
            pan_x_ += x / scale_ - x / scale;
            pan_y_ += y / scale_ - y / scale;
            scale_ = scale;
        };
        if (io.MouseWheel != 0)
            zoom_about_mouse(std::exp(0.15 * io.MouseWheel));
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z))
            zoom_about_mouse(io.KeyShift ? 1 / 1.3 : 1.3);
        if (ImGui::IsKeyPressed(ImGuiKey_F))
        {
            if (io.KeyCtrl)
                fit_selection(view);
            else if (!io.KeyShift)
                fit(-kMargin, -kMargin, view.scene->levels.front().layout.width + kMargin, view.scene->levels.front().layout.height + kMargin);
        }
        const double step = 0.1 / scale_;
        pan_x_ += step * size_.x * (ImGui::IsKeyPressed(ImGuiKey_RightArrow) - ImGui::IsKeyPressed(ImGuiKey_LeftArrow));
        pan_y_ += step * size_.y * (ImGui::IsKeyPressed(ImGuiKey_DownArrow) - ImGui::IsKeyPressed(ImGuiKey_UpArrow));
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false))
            provider.deselect_all();
    }

    void SchematicPanel::handle_input(GuiProvider &provider, const GuiProvider::SchematicView &view, bool hovered)
    {
        const ImGuiIO &io = ImGui::GetIO();
        if (hovered)
            handle_keys(provider, view);
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Middle))
        {
            pan_x_ -= io.MouseDelta.x / scale_;
            pan_y_ -= io.MouseDelta.y / scale_;
        }

        if (drag_ == Drag::NONE)
        {
            if (!hovered)
                return;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                if (const std::optional<SceneItem> item = item_under_mouse(view))
                    double_click(provider, *view.scene, *item);
                return;
            }
            const bool left = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
            if (left || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                error_.clear();
                drag_ = left ? Drag::SELECT : Drag::ZOOM;
                drag_start_ = io.MousePos;
            }
            return;
        }

        const ImGuiMouseButton button = drag_ == Drag::SELECT ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
        const auto [low, high] = corners(drag_start_, io.MousePos);
        const bool is_drag = high.x - low.x >= kDragPx || high.y - low.y >= kDragPx;
        if (ImGui::IsMouseReleased(button))
        {
            const Drag drag = std::exchange(drag_, Drag::NONE);
            const double x0 = pan_x_ + (low.x - origin_.x) / scale_, y0 = pan_y_ + (low.y - origin_.y) / scale_;
            const double x1 = pan_x_ + (high.x - origin_.x) / scale_, y1 = pan_y_ + (high.y - origin_.y) / scale_;
            if (drag == Drag::ZOOM)
            {
                if (is_drag)
                    fit(x0, y0, x1, y1);
                else if (const std::optional<SceneItem> item = item_under_mouse(view))
                    open_menu(*view.scene, *item);
                else
                {
                    menu_ = {};
                    ImGui::OpenPopup("schematic_menu");
                }
                return;
            }
            std::vector<SceneItem> items;
            if (is_drag)
                items = items_in(*view.scene, x0, y0, x1, y1,
                                 [&](SchematicLayer layer) { return view.visible[static_cast<size_t>(layer)] && view.selectable[static_cast<size_t>(layer)]; });
            else if (const std::optional<SceneItem> item = item_under_mouse(view))
                items = {*item};
            std::vector<SchematicObject> objects;
            for (const SceneItem &item : items)
                std::ranges::move(objects_of(*view.scene, item), std::back_inserter(objects));
            waiting_ = [&provider, objects = std::move(objects), add = io.KeyShift] { provider.select_in_schematic(objects, add); };
        }
        // Escape, or a release that went to another window.
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !ImGui::IsMouseDown(button))
            drag_ = Drag::NONE;
    }

    void SchematicPanel::draw_scene(const GuiProvider::SchematicView &view, const std::optional<SceneItem> &hovered) const
    {
        ImDrawList &list = *ImGui::GetWindowDrawList();
        const Scene &scene = *view.scene;
        const std::set<SchematicObject> selected(view.selected.begin(), view.selected.end());
        const ImVec2 area_end(origin_.x + size_.x, origin_.y + size_.y);
        const float thin = std::clamp(static_cast<float>(scale_ * 0.12), 1.0f, 3.0f);
        const float text_px = static_cast<float>(std::min(scale_ * 1.05, 40.0));
        const bool texts = text_px >= kSmallestText;
        ImFont *const font = ImGui::GetFont();

        const auto on_screen = [&](const ImVec2 &a, const ImVec2 &b) { return b.x >= origin_.x && a.x <= area_end.x && b.y >= origin_.y && a.y <= area_end.y; };
        // `align` 0 starts at x, 1 ends there. A text wider than `room` is cut
        // at its start, as a name's end tells more.
        const auto text = [&](double x, double y, float align, ImU32 color, const std::string &words, double room = 1e9, double relative = 1)
        {
            const float px = text_px * static_cast<float>(relative);
            const char *begin = words.c_str();
            const char *const end = begin + words.size();
            const float most = static_cast<float>(std::min(room * scale_, 1e6));
            ImVec2 size = font->CalcTextSizeA(px, FLT_MAX, 0, begin, end);
            if (size.x > most && size.x > 0)
            {
                begin += std::min<std::ptrdiff_t>(end - begin, static_cast<std::ptrdiff_t>(std::ceil(static_cast<float>(words.size()) * (1 - most / size.x))));
                size = font->CalcTextSizeA(px, FLT_MAX, 0, begin, end);
            }
            const ImVec2 at = to_screen(x, y);
            list.AddText(font, px, ImVec2(at.x - size.x * align, at.y - size.y / 2), color, begin, end);
        };

        // The lines of a symbol that isn't a box, its first pin row at (x, y).
        std::vector<ImVec2> points;
        const auto outline = [&](const schematic::SymbolDrawing::Outline &each, double x, double y, std::optional<ImU32> fill, ImU32 color, float width)
        {
            points.clear();
            for (const schematic::DrawPoint &point : each.points)
                points.push_back(to_screen(x + point.x, y + point.y));
            if (each.closed && fill)
                list.AddConcavePolyFilled(points.data(), static_cast<int>(points.size()), *fill);
            list.AddPolyline(points.data(), static_cast<int>(points.size()), color, each.closed ? ImDrawFlags_Closed : ImDrawFlags_None, width);
        };

        for (uint32_t l = 0; l < scene.levels.size(); ++l)
        {
            const SceneLevel &level = scene.levels[l];
            const double ox = level.origin.x;
            const double oy = level.origin.y;
            for (uint32_t i = 0; i < level.symbols.size(); ++i)
            {
                const SceneSymbol &symbol = level.symbols[i];
                if (symbol.kind == SymbolKind::BUS_TAP)
                    continue; // its nets' wires
                const GridNode &node = level.graph.nodes[i];
                const double x = ox + level.layout.nodes[i].x;
                const double y = oy + level.layout.nodes[i].y;
                const ImVec2 a = to_screen(x, y - 1);
                const ImVec2 b = to_screen(x + node.width, y - 1 + kRowPitch * node.rows);
                if (!shown(view, layer_of(symbol.kind)) || !on_screen(ImVec2(a.x - 8 * text_px, a.y), ImVec2(b.x + 8 * text_px, b.y)))
                    continue;
                const bool is_hovered = hovered == SceneItem{SceneItem::Kind::SYMBOL, l, i};
                bool is_selected = false;
                if (!selected.empty())
                    is_selected = std::ranges::any_of(objects_of(scene, {SceneItem::Kind::SYMBOL, l, i}), [&](const SchematicObject &object) { return selected.contains(object); });

                if (symbol.port.valid())
                {
                    const ImVec2 top = to_screen(x, y - 0.8), tip = to_screen(x + node.width, y), bottom = to_screen(x, y + 0.8);
                    const float shoulder = tip.x - static_cast<float>(scale_ * 0.8);
                    const ImVec2 outline[] = {top, ImVec2(shoulder, top.y), tip, ImVec2(shoulder, bottom.y), bottom};
                    list.AddConvexPolyFilled(outline, 5, kPortFill);
                    list.AddPolyline(outline, 5, is_selected ? kSelected : kPort, ImDrawFlags_Closed, is_selected ? 2 * thin : thin);
                    if (is_hovered)
                        list.AddPolyline(outline, 5, kHovered, ImDrawFlags_Closed, 2 * thin);
                    if (texts)
                        text(x + (node.width - 0.8) / 2, y, 0.5f, kPort, symbol.name);
                    continue;
                }

                const ImU32 fill = symbol.kind == SymbolKind::OPEN_BLOCK ? kOpenBlockFill : symbol.kind == SymbolKind::BLOCK ? kBlockFill : kCellFill;
                const schematic::SymbolDrawing *const drawing = symbol.drawing ? &scene.drawings[*symbol.drawing] : nullptr;
                // Behind it, a group's others.
                if (symbol.kind == SymbolKind::GROUP && drawing)
                {
                    for (const auto &each : drawing->outlines)
                        if (each.closed)
                            outline(each, x + 0.35, y + 0.35, fill, kOutline, thin);
                }
                else if (symbol.kind == SymbolKind::GROUP)
                {
                    const float away = static_cast<float>(scale_ * 0.35);
                    list.AddRectFilled(ImVec2(a.x + away, a.y + away), ImVec2(b.x + away, b.y + away), fill);
                    list.AddRect(ImVec2(a.x + away, a.y + away), ImVec2(b.x + away, b.y + away), kOutline, 0, thin);
                }
                const ImU32 line_color = is_selected ? kSelected : kOutline;
                const float line_width = is_selected ? 2 * thin : thin;
                if (drawing)
                {
                    for (const auto &each : drawing->outlines)
                        outline(each, x, y, fill, line_color, line_width);
                    const float radius = static_cast<float>(schematic::kBubbleRadius * scale_);
                    for (const schematic::DrawPoint &bubble : drawing->bubbles)
                    {
                        const ImVec2 at = to_screen(x + bubble.x, y + bubble.y);
                        list.AddCircleFilled(at, radius, IM_COL32_BLACK);
                        list.AddCircle(at, radius, line_color, 0, line_width);
                    }
                    if (is_hovered)
                        for (const auto &each : drawing->outlines)
                            outline(each, x, y, std::nullopt, kHovered, 2 * thin);
                    if (texts)
                        for (const auto &each : drawing->texts)
                            text(x + each.at.x, y + each.at.y, static_cast<float>(each.align), kPinName, each.words, 1e9, each.size);
                    if (texts && shown(view, SchematicLayer::PINS))
                        for (const auto &each : drawing->pin_names)
                            text(x + each.at.x, y + each.at.y, static_cast<float>(each.align), kPinName, each.words, 1e9, each.size);
                }
                else
                {
                    list.AddRectFilled(a, b, fill);
                    list.AddRect(a, b, line_color, 0, line_width);
                    if (is_hovered)
                        list.AddRect(a, b, kHovered, 0, 2 * thin);
                }
                if (texts)
                {
                    const double middle = x + node.width / 2.0;
                    if (shown(view, SchematicLayer::CELL_TYPES))
                        text(middle, y, 0.5f, kType, symbol.reference, node.width);
                    if (shown(view, SchematicLayer::CELL_NAMES))
                        text(middle, y + kRowPitch * node.rows + (symbol.kind == SymbolKind::GROUP ? -0.05 : -0.4), 0.5f, kName, symbol.name, node.width + 3);
                }
                for (uint32_t p = 0; p < symbol.pins.size(); ++p)
                {
                    const ScenePin &pin = symbol.pins[p];
                    const bool right = pin.side == Side::RIGHT;
                    const double px = x + (right ? node.width : 0);
                    const double py = y + kRowPitch * pin.row;
                    const bool pin_selected = pin_in(selected, level.occurrence, pin);
                    if (pin_selected || hovered == SceneItem{SceneItem::Kind::PIN, l, i, p})
                        list.AddCircleFilled(to_screen(px, py), std::max(3.0f, static_cast<float>(scale_ * 0.3)), pin_selected ? kSelected : kHovered);
                    if (!texts)
                        continue;
                    if (!drawing && symbol.kind != SymbolKind::OPEN_BLOCK && shown(view, SchematicLayer::PINS))
                        text(px + (right ? -0.4 : 0.4), py, right ? 1.0f : 0.0f, kPinName, pin_label(pin));
                    if (!pin.tied_to.empty())
                        text(px + (right ? 0.3 : -0.3), py, right ? 0.0f : 1.0f, kTied, pin.tied_to);
                }
            }

            if (!shown(view, SchematicLayer::NETS))
                continue;
            for (uint32_t n = 0; n < level.nets.size(); ++n)
            {
                const SceneNet &net = level.nets[n];
                const bool is_selected = !selected.empty() && std::ranges::any_of(net.nets, [&](NetId id) { return selected.contains({id, level.occurrence}); });
                const bool is_hovered = hovered == SceneItem{SceneItem::Kind::NET, l, n};
                const auto wires = [&](const auto &lines, ImU32 color, float width)
                {
                    for (const auto &line : lines)
                    {
                        const ImVec2 from = to_screen(ox + line.a.x, oy + line.a.y);
                        const ImVec2 to = to_screen(ox + line.b.x, oy + line.b.y);
                        if (on_screen(ImVec2(std::min(from.x, to.x), std::min(from.y, to.y)), ImVec2(std::max(from.x, to.x), std::max(from.y, to.y))))
                            list.AddLine(from, to, color, width);
                    }
                };
                const ImU32 color = is_selected ? kSelected : net.leads_on ? kNetLeadsOn : kNet;
                const float width = net.bits.empty() ? thin : 2.5f * thin;
                const schematic::TapWires taps = tap_wires(level, n);
                wires(level.layout.nets[n].lines, color, is_selected ? 2 * width : width);
                wires(taps.lines, color, is_selected ? 2 * width : width);
                wires(net.on_path, kPath, 2 * thin);
                if (is_hovered)
                {
                    wires(level.layout.nets[n].lines, kHovered, width + 2 * thin);
                    wires(taps.lines, kHovered, width + 2 * thin);
                }
                if (scale_ >= 3)
                    for (const GridPoint &point : level.layout.nets[n].junctions)
                        if (const ImVec2 at = to_screen(ox + point.x, oy + point.y); on_screen(at, at))
                            list.AddCircleFilled(at, std::max(2.0f, static_cast<float>(scale_ * 0.25)), color);
                if (!texts)
                    continue;
                for (const schematic::SymbolDrawing::Text &name : taps.names)
                    if (const ImVec2 at = to_screen(ox + name.at.x, oy + name.at.y); on_screen(ImVec2(at.x - 20 * text_px, at.y), ImVec2(at.x + 20 * text_px, at.y)))
                        text(ox + name.at.x, oy + name.at.y, static_cast<float>(name.align), color, name.words);
                // At its driver: how many bits it is, how many pins aren't
                // shown, and its name.
                std::string words = net.bits.empty() ? "" : "/" + std::to_string(net.bits.size());
                if (net.pins_not_shown > 0)
                    words += (words.empty() ? "+" : " +") + std::to_string(net.pins_not_shown);
                if (shown(view, SchematicLayer::NET_NAMES))
                    words += (words.empty() ? "" : " ") + net.name;
                if (words.empty())
                    continue;
                for (const schematic::GridPin &pin : level.graph.nets[n].pins)
                    if (pin.side == Side::RIGHT && level.symbols[pin.node].kind != SymbolKind::BUS_TAP)
                    {
                        const double px = ox + level.layout.nodes[pin.node].x + level.graph.nodes[pin.node].width + (level.symbols[pin.node].kind == SymbolKind::GROUP ? 0.6 : 0.2);
                        const double py = oy + level.layout.nodes[pin.node].y + kRowPitch * pin.row - 0.8;
                        if (const ImVec2 at = to_screen(px, py); on_screen(at, ImVec2(at.x + 20 * text_px, at.y)))
                            text(px, py, 0.0f, color, words);
                    }
            }
        }
    }

    void SchematicPanel::draw(GuiProvider &provider)
    {
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
            provider.set_schematic_in_front(true);

        // Before the view is read, so that this frame shows what it did.
        if (waiting_ && !provider.session_is_busy())
            std::exchange(waiting_, nullptr)();
        const GuiProvider::SchematicView &view = provider.schematic_view();
        if (!view.message.empty() || view.scene->levels.empty())
        {
            place_view(view);
            drag_ = Drag::NONE;
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(view.message.empty() ? "Placing cells..." : view.message.c_str());
            ImGui::PopTextWrapPos();
            return;
        }

        origin_ = ImGui::GetCursorScreenPos();
        size_ = ImGui::GetContentRegionAvail();
        if (size_.x < 1 || size_.y < 1)
            return;
        ImGui::InvisibleButton("schematic", size_, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        place_view(view);
        handle_input(provider, view, hovered);
        draw_menu(provider, view);

        ImDrawList &list = *ImGui::GetWindowDrawList();
        const ImVec2 end(origin_.x + size_.x, origin_.y + size_.y);
        list.PushClipRect(origin_, end, true);
        list.AddRectFilled(origin_, end, IM_COL32_BLACK);
        const std::optional<SceneItem> under = hovered && drag_ == Drag::NONE ? item_under_mouse(view) : std::nullopt;
        draw_scene(view, under);
        if (drag_ != Drag::NONE)
        {
            const auto [low, high] = corners(drag_start_, ImGui::GetIO().MousePos);
            list.AddRect(low, high, drag_ == Drag::SELECT ? kSelected : kType);
        }
        if (view.placing)
            list.AddText(ImVec2(origin_.x + 8, origin_.y + 8), kSelected, "placing cells...");
        else if (!error_.empty())
            list.AddText(ImVec2(origin_.x + 8, origin_.y + 8), kNetLeadsOn, error_.c_str());
        list.PopClipRect();
        if (under)
            ImGui::SetItemTooltip("%s", describe(*view.scene, *under).c_str());
    }
}
