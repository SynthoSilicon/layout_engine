#include "symbol_drawing.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace le::schematic
{
    namespace
    {
        constexpr double kLead = 1.8;    // from a pin to the first gate
        constexpr double kOutLead = 0.8; // and from the last to the output
        constexpr double kBetween = 0.7; // two gates
        constexpr double kFirstWidth = 3.4;
        constexpr double kLastWidth = 4.4;
        constexpr double kBuffer = 2.6;
        constexpr double kOver = 0.85; // a body's height beyond its outer inputs
        constexpr double kBack = 0.9;  // how far an OR's back is curved in
        constexpr double kNameSize = 0.7;
        constexpr int kCurvePoints = 10;

        // A gate with where it is, in rows.
        struct Node
        {
            const Gate *gate = nullptr;
            std::vector<Node> inputs;
            double out = 0; // its output's row
            double low = 0, high = 0; // all of it, inputs included
            double half = 0; // of its body, from `out`, in rows
        };

        bool holds(const Gate &gate, const std::string &pin)
        {
            return gate.shape == Gate::Shape::PIN ? !pin.empty() && gate.pin == pin
                                                  : std::ranges::any_of(gate.inputs, [&](const Gate &input) { return holds(input, pin); });
        }

        void shift(Node &node, double by)
        {
            node.out += by;
            node.low += by;
            node.high += by;
            for (Node &input : node.inputs)
                shift(input, by);
        }

        // Stacks the inputs, with `gap` free rows in the middle, and puts the
        // output halfway, or in line with the input that `through` is behind.
        void stack(Node &node, int gap, const std::string &through)
        {
            const std::size_t count = node.inputs.size();
            double next = 0;
            const Node *in_line = nullptr;
            for (std::size_t i = 0; i < count; ++i)
            {
                Node &input = node.inputs[i];
                if (i == count / 2 && i > 0)
                    next += gap;
                shift(input, next - input.low);
                next = input.high + 1;
                if (holds(*input.gate, through))
                    in_line = &input;
            }
            const double first = node.inputs.front().out, last = node.inputs.back().out;
            node.out = in_line ? in_line->out : (first + last) / 2;
            node.half = std::max(node.out - first, last - node.out);
            node.low = std::floor(std::min(node.inputs.front().low, node.out - node.half));
            node.high = std::ceil(std::max(node.inputs.back().high, node.out + node.half));
        }

        Node place(const Gate &gate, const std::string &through)
        {
            Node node{.gate = &gate};
            for (const Gate &input : gate.inputs)
                node.inputs.push_back(place(input, through));
            if (node.inputs.empty())
                return node;
            // The one in line goes to the middle.
            if (const auto it = std::ranges::find_if(node.inputs, [&](const Node &input) { return holds(*input.gate, through); }); it != node.inputs.end())
            {
                Node moved = std::move(*it);
                node.inputs.erase(it);
                node.inputs.insert(node.inputs.begin() + static_cast<std::ptrdiff_t>(node.inputs.size() + 1) / 2, std::move(moved));
            }
            stack(node, 0, through);
            return node;
        }

        // The output has to be in a row: a free one between an even number of
        // inputs, or the nearest.
        void round_output(Node &root, const std::string &through)
        {
            const auto is_whole = [&] { return root.out == std::round(root.out); };
            if (!is_whole() && root.inputs.size() % 2 == 0)
                stack(root, 1, through);
            if (is_whole())
                return;
            root.out = std::ceil(root.out);
            root.half = std::max(root.out - root.inputs.front().out, root.inputs.back().out - root.out);
            root.low = std::floor(std::min(root.low, root.out - root.half));
            root.high = std::ceil(std::max(root.high, root.out + root.half));
        }

        std::size_t depth(const Gate &gate)
        {
            std::size_t most = 0;
            for (const Gate &input : gate.inputs)
                most = std::max(most, depth(input));
            return gate.shape == Gate::Shape::PIN ? 0 : most + 1;
        }

        void add_curve(std::vector<DrawPoint> &points, const DrawPoint &from, const DrawPoint &by, const DrawPoint &to)
        {
            for (int i = 0; i <= kCurvePoints; ++i)
            {
                const double t = static_cast<double>(i) / kCurvePoints, u = 1 - t;
                points.push_back({u * u * from.x + 2 * u * t * by.x + t * t * to.x, u * u * from.y + 2 * u * t * by.y + t * t * to.y});
            }
        }

        class Drawer
        {
        public:
            explicit Drawer(GateSymbol &symbol) : symbol_(symbol) {}

            // `right`: where its body ends, with its bubble's place after it.
            void draw(const Node &node, double right, bool is_last)
            {
                const Gate &gate = *node.gate;
                const double y = kRowPitch * node.out;
                const double half = std::max(kRowPitch * node.half + kOver, gate.shape == Gate::Shape::BUFFER ? 1.1 : 1.6);
                const double left = right - (gate.shape == Gate::Shape::BUFFER ? kBuffer : is_last ? kLastWidth : kFirstWidth);
                const bool curved = gate.shape == Gate::Shape::OR || gate.shape == Gate::Shape::XOR;
                for (const Node &input : node.inputs)
                {
                    const double at = kRowPitch * input.out;
                    const double off = (at - y) / half;
                    double end = left + (curved ? kBack * (1 - off * off) : 0);
                    if (gate.shape == Gate::Shape::XOR)
                        end -= 0.6;
                    const bool is_pin = input.gate->shape == Gate::Shape::PIN;
                    const double before = left - kBetween - 2 * kBubbleRadius; // where a gate ahead of it ends
                    if (is_pin && input.gate->inverted)
                    {
                        end -= 2 * kBubbleRadius;
                        symbol_.drawing.bubbles.push_back({end + kBubbleRadius, at});
                    }
                    line({is_pin ? 0 : before + (input.gate->inverted ? 2 * kBubbleRadius : 0), at}, {end, at});
                    if (is_pin)
                        add_pin(input.gate->pin, at);
                    else
                        draw(input, before, false);
                }
                body(gate.shape, left, right, y, half);
                if (gate.inverted)
                    symbol_.drawing.bubbles.push_back({right + kBubbleRadius, y});
            }

            void add_pin(const std::string &pin, double y)
            {
                symbol_.rows[pin] = static_cast<int>(std::lround(y / kRowPitch));
                symbol_.drawing.pin_names.push_back({.at = {0.15, y - 0.6}, .size = kNameSize, .words = pin});
            }

            void line(const DrawPoint &from, const DrawPoint &to) { symbol_.drawing.outlines.push_back({{from, to}, false}); }

            // From a pin below the body up to it, where it is `half` high.
            void from_below(const std::string &pin, bool low, int row, double x, double body_bottom)
            {
                const double y = kRowPitch * row;
                const double end = body_bottom + (low ? 2 * kBubbleRadius : 0);
                symbol_.drawing.outlines.push_back({{{0, y}, {x, y}, {x, end}}, false});
                if (low)
                    symbol_.drawing.bubbles.push_back({x, body_bottom + kBubbleRadius});
                add_pin(pin, y);
            }

        private:
            void body(Gate::Shape shape, double left, double right, double y, double half)
            {
                std::vector<DrawPoint> points;
                const DrawPoint top{left, y - half}, bottom{left, y + half}, tip{right, y};
                switch (shape)
                {
                case Gate::Shape::BUFFER:
                    points = {top, tip, bottom};
                    break;
                case Gate::Shape::AND:
                {
                    const double round = std::min(half, (right - left) * 0.6);
                    points = {top};
                    for (int i = 0; i <= 2 * kCurvePoints; ++i)
                    {
                        const double angle = (static_cast<double>(i) / (2 * kCurvePoints) - 0.5) * 3.14159265358979;
                        points.push_back({right - round + round * std::cos(angle), y + half * std::sin(angle)});
                    }
                    points.push_back(bottom);
                    break;
                }
                case Gate::Shape::OR:
                case Gate::Shape::XOR:
                {
                    const double shoulder = left + (right - left) * 0.62;
                    add_curve(points, top, {shoulder, top.y}, tip);
                    add_curve(points, tip, {shoulder, bottom.y}, bottom);
                    add_curve(points, bottom, {left + 2 * kBack, y}, top);
                    if (shape == Gate::Shape::XOR)
                    {
                        std::vector<DrawPoint> behind;
                        add_curve(behind, {bottom.x - 0.6, bottom.y}, {left + 2 * kBack - 0.6, y}, {top.x - 0.6, top.y});
                        symbol_.drawing.outlines.push_back({std::move(behind), false});
                    }
                    break;
                }
                case Gate::Shape::PIN:
                    break;
                }
                // Two curves share the point they meet at; filling a concave
                // shape takes each point once.
                points.erase(std::unique(points.begin(), points.end()), points.end());
                if (points.size() > 1 && points.front() == points.back())
                    points.pop_back();
                symbol_.drawing.outlines.push_back({std::move(points), true});
            }

            GateSymbol &symbol_;
        };
    }

    GateSymbol draw_gates(const CellLogic &logic, const std::string &through, int first_row)
    {
        GateSymbol symbol;
        Drawer drawer(symbol);
        // A MUX is placed as a gate of its two data inputs.
        Gate data;
        if (logic.kind == CellLogic::Kind::MUX)
        {
            data = {.shape = Gate::Shape::AND, .inverted = logic.inverted};
            for (const std::string &pin : logic.data)
                data.inputs.push_back({.shape = Gate::Shape::PIN, .pin = pin});
        }
        const Gate &gate = logic.kind == CellLogic::Kind::MUX ? data : logic.gates;
        Node root = place(gate, through);
        round_output(root, through);
        shift(root, first_row - root.low);

        const double y = kRowPitch * root.out;
        double end = 0; // of the last body
        if (logic.kind == CellLogic::Kind::MUX)
        {
            const double half = kRowPitch * root.half + kOver + 0.4;
            const double left = kLead, slope = 0.9;
            end = left + 3.0;
            for (const Node &input : root.inputs)
            {
                const double at = kRowPitch * input.out;
                drawer.line({0, at}, {left, at});
                drawer.add_pin(input.gate->pin, at);
                symbol.drawing.texts.push_back({.at = {left + 0.35, at}, .size = 0.8, .words = input.gate->pin == logic.data[1] ? "1" : "0"});
            }
            symbol.drawing.outlines.push_back({{{left, y - half}, {end, y - half + slope}, {end, y + half - slope}, {left, y + half}}, true});
            const int row = static_cast<int>(root.high) + 1;
            drawer.from_below(logic.select, false, row, (left + end) / 2, y + half - slope / 2);
            root.high = row;
            if (logic.inverted)
                symbol.drawing.bubbles.push_back({end + kBubbleRadius, y});
        }
        else
        {
            const std::size_t levels = depth(gate);
            // An XOR's second back, or a pin's bubble, needs room at the left.
            end = kLead + 0.8 + (gate.shape == Gate::Shape::BUFFER ? kBuffer - 0.8 : kLastWidth) +
                  static_cast<double>(levels - 1) * (kFirstWidth + kBetween + 2 * kBubbleRadius);
            drawer.draw(root, end, true);
            if (!logic.enable.empty())
            {
                const int row = static_cast<int>(root.high) + 1;
                const double half = std::max(kRowPitch * root.half + kOver, 1.1);
                drawer.from_below(logic.enable, logic.active_low.contains(logic.enable), row, end - kBuffer / 2, y + half / 2);
                root.high = row;
            }
        }
        const double out_from = end + (gate.inverted ? 2 * kBubbleRadius : 0);
        symbol.width = static_cast<int>(std::ceil(end + 2 * kBubbleRadius + kOutLead));
        drawer.line({out_from, y}, {static_cast<double>(symbol.width), y});
        symbol.rows[logic.output] = static_cast<int>(std::lround(root.out));
        symbol.end_row = static_cast<int>(root.high) + 1;
        return symbol;
    }

    GateSymbol draw_tree(const std::string &input, bool inverted, int outputs, int first_row, int label, int width)
    {
        const CellLogic buffer{.gates = {.shape = Gate::Shape::BUFFER, .inverted = inverted, .inputs = {{.shape = Gate::Shape::PIN, .inputs = {}, .pin = input}}, .pin = {}}};
        const int row = first_row + std::max(0, outputs - 1) / 2;
        GateSymbol symbol = draw_gates(buffer, input, row);
        symbol.rows = {{input, row}};
        symbol.end_row = first_row + std::max(1, outputs);
        const double from = symbol.width;
        symbol.width = std::max(width, symbol.width + (label > 0 || outputs > 1) + label);
        const auto y = [&](int output) { return static_cast<double>(kRowPitch * (first_row + output)); };
        if (outputs > 1)
            symbol.drawing.outlines.push_back({{{from, y(0)}, {from, y(outputs - 1)}}, false});
        for (int i = 0; i < outputs; ++i)
            symbol.drawing.outlines.push_back({{{from, y(i)}, {static_cast<double>(symbol.width), y(i)}}, false});
        return symbol;
    }

    SymbolDrawing draw_state_box(const CellLogic &logic, const std::vector<BoxPin> &pins, int width, int rows)
    {
        constexpr double kNotch = 0.9;
        const double inset = 2 * kBubbleRadius;
        const double right = width;
        SymbolDrawing drawing;
        drawing.outlines.push_back({{{inset, -1}, {right, -1}, {right, kRowPitch * rows - 1.0}, {inset, kRowPitch * rows - 1.0}}, true});
        for (const BoxPin &pin : pins)
        {
            const double y = kRowPitch * pin.row;
            const bool is_right = pin.side == Side::RIGHT;
            const bool notched = !is_right && logic.kind != CellLogic::Kind::LATCH && pin.name == logic.clock;
            if (!is_right)
            {
                if (logic.active_low.contains(pin.name))
                    drawing.bubbles.push_back({kBubbleRadius, y});
                else
                    drawing.outlines.push_back({{{0, y}, {inset, y}}, false});
                if (notched)
                    drawing.outlines.push_back({{{inset, y - 0.7}, {inset + kNotch, y}, {inset, y + 0.7}}, false});
            }
            drawing.pin_names.push_back({.at = {is_right ? right - 0.4 : inset + 0.3 + (notched ? kNotch : 0), y}, .align = is_right ? 1.0 : 0.0, .words = pin.label});
        }
        return drawing;
    }
}
