#include "cell_logic.hpp"

#include "liberty_function.hpp"
#include "liberty_parser.hpp"
#include "liberty/builder.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>

namespace le::schematic
{
    namespace
    {
        using liberty::Function;
        using liberty::TruthTable;

        // More inputs than this and a cell is a box.
        constexpr std::size_t kMostInputs = 12;

        // A function as gates of two kinds, each input inverted or not: ORs are
        // ANDs of inverted inputs with an inverted output.
        struct Term
        {
            enum class Op
            {
                PIN,
                AND,
                XOR,
            };
            struct Input;
            Op op = Op::PIN;
            unsigned pin = 0; // of a PIN; of others the first of their pins, which orders them
            std::vector<Input> inputs;
        };
        struct Term::Input
        {
            Term term;
            bool inverted = false;
        };

        // Joins two inputs of a gate into one, taking up those of a gate of
        // the same kind.
        Term joined(Term::Op op, Term::Input a, Term::Input b)
        {
            Term term{.op = op, .pin = std::min(a.term.pin, b.term.pin), .inputs = {}};
            for (Term::Input *each : {&a, &b})
                if (each->term.op == op && !each->inverted)
                    std::ranges::move(each->term.inputs, std::back_inserter(term.inputs));
                else
                    term.inputs.push_back(std::move(*each));
            std::ranges::sort(term.inputs, {}, [](const Term::Input &input) { return input.term.pin; });
            return term;
        }

        // The gates that take each pin once and have these values, one for each
        // row of a truth table. They depend on the function alone, not on how
        // it is written. Two inputs feed a gate of their own when the rest of
        // the function sees only two cases of their four, and are then one
        // input; this goes on until one is left.
        std::optional<Term::Input> read_once(std::vector<bool> values, std::size_t count)
        {
            std::vector<Term> inputs(count);
            for (unsigned i = 0; i < count; ++i)
                inputs[i].pin = i;
            // The values where inputs i < j are the bits of `at`.
            const auto part = [&](std::size_t i, std::size_t j, unsigned at)
            {
                std::vector<bool> rows;
                rows.reserve(values.size() / 4);
                for (std::size_t row = 0; row < values.size(); ++row)
                    if ((row >> i & 1) == (at & 1) && (row >> j & 1) == (at >> 1))
                        rows.push_back(values[row]);
                return rows;
            };
            const auto join_two = [&]
            {
                for (std::size_t i = 0; i < inputs.size(); ++i)
                    for (std::size_t j = i + 1; j < inputs.size(); ++j)
                    {
                        const std::vector<bool> parts[4] = {part(i, j, 0), part(i, j, 1), part(i, j, 2), part(i, j, 3)};
                        std::optional<Term> gate;
                        unsigned one = 0; // where the gate's value is 1
                        if (parts[0] == parts[3] && parts[1] == parts[2] && parts[0] != parts[1])
                        {
                            gate = joined(Term::Op::XOR, {inputs[i]}, {inputs[j]});
                            one = 1;
                        }
                        for (unsigned odd = 0; odd < 4 && !gate; ++odd)
                            if (parts[odd ^ 1] == parts[odd ^ 2] && parts[odd ^ 1] == parts[odd ^ 3] && parts[odd] != parts[odd ^ 1])
                            {
                                gate = joined(Term::Op::AND, {inputs[i], (odd & 1) == 0}, {inputs[j], (odd & 2) == 0});
                                one = odd;
                            }
                        if (!gate)
                            continue;
                        // It becomes the last input, in place of the two.
                        std::vector<bool> with = parts[one ^ 1];
                        with.insert(with.end(), parts[one].begin(), parts[one].end());
                        values = std::move(with);
                        inputs.erase(inputs.begin() + static_cast<std::ptrdiff_t>(j));
                        inputs.erase(inputs.begin() + static_cast<std::ptrdiff_t>(i));
                        inputs.push_back(std::move(*gate));
                        return true;
                    }
                return false;
            };
            while (inputs.size() > 1)
                if (!join_two())
                    return std::nullopt;
            if (inputs.empty() || values[0] == values[1])
                return std::nullopt; // a constant
            return Term::Input{std::move(inputs.front()), values[0]};
        }

        struct Drawn
        {
            Gate gate;
            int bubbles = 0;
        };

        // An AND and an OR draw the same function, with bubbles in other
        // places: whichever needs fewer, whatever the pins are called, and the
        // AND when both need as many.
        Drawn drawn(const Term &term, bool inverted, const std::vector<std::string> &names)
        {
            if (term.op == Term::Op::PIN)
                return {{.shape = Gate::Shape::PIN, .inverted = inverted, .inputs = {}, .pin = names[term.pin]}, inverted ? 1 : 0};
            const auto as = [&](Gate::Shape shape, bool invert_inputs, bool invert_output)
            {
                Drawn result{{.shape = shape, .inverted = invert_output, .inputs = {}, .pin = {}}, invert_output ? 1 : 0};
                for (const Term::Input &input : term.inputs)
                {
                    Drawn each = drawn(input.term, input.inverted != invert_inputs, names);
                    result.bubbles += each.bubbles;
                    result.gate.inputs.push_back(std::move(each.gate));
                }
                return result;
            };
            if (term.op == Term::Op::XOR)
                return as(Gate::Shape::XOR, false, inverted);
            Drawn conjunction = as(Gate::Shape::AND, false, inverted);
            Drawn disjunction = as(Gate::Shape::OR, true, !inverted);
            return disjunction.bubbles < conjunction.bubbles ? disjunction : conjunction;
        }

        std::expected<Function, std::string> parsed(std::string_view text)
        {
            liberty::Result<Function> function = Function::parse(text);
            if (!function)
                return std::unexpected("not a Boolean expression");
            return std::move(*function);
        }

        std::expected<Gate, std::string> gates_of(const Function &function)
        {
            const std::optional<TruthTable> table = function.variables().size() <= kMostInputs ? TruthTable::of(function) : std::nullopt;
            if (!table)
                return std::unexpected("too many inputs");
            // Without the inputs that make no difference, and by name, as files
            // write them in any order.
            std::vector<std::size_t> bits;
            for (std::size_t i = 0; i < table->variables.size(); ++i)
                if (function.unateness(static_cast<int>(i)) != liberty::Unateness::independent)
                    bits.push_back(i);
            std::ranges::sort(bits, {}, [&](std::size_t i) -> const std::string & { return table->variables[i]; });
            std::vector<std::string> names;
            for (const std::size_t i : bits)
                names.push_back(table->variables[i]);
            std::vector<bool> values(std::size_t(1) << bits.size());
            for (std::size_t row = 0; row < values.size(); ++row)
            {
                std::uint64_t of_all = 0;
                for (std::size_t i = 0; i < bits.size(); ++i)
                    of_all |= std::uint64_t(row >> i & 1) << bits[i];
                values[row] = table->at(of_all);
            }
            const std::optional<Term::Input> found = read_once(std::move(values), bits.size());
            if (!found)
                return std::unexpected("not gates that take each input once");
            Gate gate = drawn(found->term, found->inverted, names).gate;
            if (gate.shape == Gate::Shape::PIN)
            {
                const bool inverted = std::exchange(gate.inverted, false);
                gate = {.shape = Gate::Shape::BUFFER, .inverted = inverted, .inputs = {std::move(gate)}, .pin = {}};
            }
            return gate;
        }

        // Three variables of which one chooses between the others.
        bool find_mux(const Function &function, CellLogic &logic)
        {
            if (function.variables().size() != 3)
                return false;
            const std::optional<TruthTable> table = TruthTable::of(function);
            for (unsigned select = 0; table && select < 3; ++select)
                for (const bool inverted : {false, true})
                    for (const bool swapped : {false, true})
                    {
                        const unsigned zero = (select + (swapped ? 2 : 1)) % 3, one = (select + (swapped ? 1 : 2)) % 3;
                        bool all = true;
                        for (std::uint64_t row = 0; row < 8 && all; ++row)
                            all = table->at(row) == (((row >> ((row >> select & 1) != 0 ? one : zero) & 1) != 0) != inverted);
                        if (!all)
                            continue;
                        logic.kind = CellLogic::Kind::MUX;
                        logic.data[0] = table->variables[zero];
                        logic.data[1] = table->variables[one];
                        logic.select = table->variables[select];
                        logic.inverted = inverted;
                        return true;
                    }
            return false;
        }

        // The pin a function is, or is the inverse of; "" when it is neither.
        std::pair<std::string, bool> only_pin(std::string_view text)
        {
            if (text.empty())
                return {};
            const auto function = parsed(text);
            if (!function)
                return {};
            const auto gate = gates_of(*function);
            return gate && gate->shape == Gate::Shape::BUFFER ? std::pair(gate->inputs.front().pin, gate->inverted) : std::pair<std::string, bool>{};
        }

        // What a library says of a cell that its symbol depends on.
        struct CellPin
        {
            std::string name, direction, function, three_state;
        };
        struct Cell
        {
            std::string name;
            std::vector<CellPin> pins;
            int states = 0;
            bool is_latch = false;
            bool gates_clock = false;
            std::string clocked_on, gate_clock;
            std::vector<std::string> clears, presets;
        };

        std::optional<CellLogic> understand(const Cell &cell)
        {
            CellLogic logic;
            if (cell.gates_clock)
            {
                logic.kind = CellLogic::Kind::CLOCK_GATE;
                logic.clock = cell.gate_clock;
                return logic.clock.empty() ? std::nullopt : std::optional(logic);
            }
            if (cell.states > 0)
            {
                logic.kind = cell.is_latch ? CellLogic::Kind::LATCH : CellLogic::Kind::FLOP;
                const auto [clock, falling] = only_pin(cell.clocked_on);
                logic.clock = clock;
                if (falling)
                    logic.active_low.insert(clock);
                for (const auto &[functions, pins] : {std::pair(&cell.clears, &logic.resets), std::pair(&cell.presets, &logic.sets)})
                    for (const std::string &each : *functions)
                        if (const auto [pin, low] = only_pin(each); !pin.empty())
                        {
                            pins->insert(pin);
                            if (low)
                                logic.active_low.insert(pin);
                        }
                return logic.clock.empty() ? std::nullopt : std::optional(logic);
            }
            const CellPin *output = nullptr;
            for (const CellPin &pin : cell.pins)
                if (pin.direction == "output")
                {
                    if (output)
                        return std::nullopt;
                    output = &pin;
                }
            if (!output || output->function.empty())
                return std::nullopt;
            const auto function = parsed(output->function);
            if (!function)
                return std::nullopt;
            logic.output = output->name;
            if (!output->three_state.empty())
            {
                // It is off while three_state is 1.
                const auto [pin, low] = only_pin(output->three_state);
                if (pin.empty() || function->variable(pin) >= 0)
                    return std::nullopt;
                logic.enable = pin;
                if (!low)
                    logic.active_low.insert(pin);
            }
            else if (find_mux(*function, logic))
                return logic;
            std::expected<Gate, std::string> gates = gates_of(*function);
            if (!gates)
                return std::nullopt;
            if (!logic.enable.empty() && gates->shape != Gate::Shape::BUFFER)
                return std::nullopt;
            logic.gates = std::move(*gates);
            return logic;
        }

        void keep(const Cell &cell, CellLogicLibrary &library)
        {
            library.erase(cell.name);
            if (std::optional<CellLogic> logic = understand(cell))
                library.emplace(cell.name, std::move(*logic));
        }

        class Reader : public liberty::Visitor
        {
        public:
            explicit Reader(CellLogicLibrary &library) : library_(library) {}

            void begin_group(std::string_view name, std::span<const liberty::Value> args, const liberty::Location &) override
            {
                ++depth_;
                if (cell_depth_ == 0)
                {
                    if (name == "cell" && !args.empty())
                    {
                        cell_ = {.name = std::string(args[0].text)};
                        cell_depth_ = depth_;
                    }
                    return;
                }
                if (depth_ != cell_depth_ + 1)
                    return;
                inside_ = Inside::OTHER;
                if (name == "pin" && !args.empty())
                {
                    inside_ = Inside::PIN;
                    cell_.pins.push_back({.name = std::string(args[0].text)});
                }
                else if (name == "ff" || name == "ff_bank" || name == "latch" || name == "latch_bank")
                {
                    inside_ = Inside::STATE;
                    cell_.states += 1;
                    cell_.is_latch = name.starts_with("latch");
                }
            }

            void end_group(const liberty::Location &) override
            {
                if (depth_ == cell_depth_ && cell_depth_ != 0)
                {
                    keep(cell_, library_);
                    cell_depth_ = 0;
                }
                --depth_;
            }

            void simple(std::string_view name, const liberty::Value &value, const liberty::Location &) override
            {
                if (cell_depth_ == 0)
                    return;
                const std::string text(value.text);
                if (depth_ == cell_depth_)
                {
                    if (name == "clock_gating_integrated_cell")
                        cell_.gates_clock = true;
                    return;
                }
                if (depth_ != cell_depth_ + 1)
                    return;
                if (inside_ == Inside::STATE)
                {
                    if (name == "clocked_on" || name == "enable")
                        cell_.clocked_on = text;
                    else if (name == "clear")
                        cell_.clears.push_back(text);
                    else if (name == "preset")
                        cell_.presets.push_back(text);
                }
                else if (inside_ == Inside::PIN)
                {
                    CellPin &pin = cell_.pins.back();
                    if (name == "direction")
                        pin.direction = text;
                    else if (name == "function")
                        pin.function = text;
                    else if (name == "three_state")
                        pin.three_state = text;
                    else if (name == "clock_gate_clock_pin" && text == "true")
                        cell_.gate_clock = pin.name;
                }
            }

            void complex(std::string_view, std::span<const liberty::Value>, const liberty::Location &) override {}

        private:
            enum class Inside
            {
                OTHER,
                PIN,
                STATE,
            };
            CellLogicLibrary &library_;
            Cell cell_;
            Inside inside_ = Inside::OTHER;
            int depth_ = 0;
            int cell_depth_ = 0; // 0: not in one
        };
    }

    std::expected<Gate, std::string> gates_of(std::string_view function)
    {
        const auto tree = parsed(function);
        if (!tree)
            return std::unexpected(tree.error());
        return gates_of(*tree);
    }

    std::expected<void, std::string> read_cell_logic(const std::string &path, CellLogicLibrary &library)
    {
        Reader reader(library);
        const auto result = liberty::parse_file(path, reader);
        if (!result)
            return std::unexpected(result.error().text);
        if (!result->ok())
            return std::unexpected(result->errors.front().text);
        return {};
    }

    void add_cell_logic(const liberty::LibraryBuild &built, CellLogicLibrary &library)
    {
        for (const liberty::CellBuild &each : built.cells)
        {
            Cell cell{.name = each.data.name, .gates_clock = !each.data.clock_gating.empty()};
            for (const LibertyPinData &pin : each.pins)
            {
                // `direction` as a file writes it.
                cell.pins.push_back({pin.name, pin.direction == LibertyPinDirection::OUTPUT ? "output" : "", pin.function, pin.three_state});
                if (pin.clock_gate_role == LibertyClockGateRole::CLOCK)
                    cell.gate_clock = pin.name;
            }
            for (const LibertySequentialData &state : each.sequentials)
            {
                using enum LibertySequentialKind;
                if (state.kind == STATETABLE)
                    continue;
                ++cell.states;
                cell.is_latch = state.kind == LATCH || state.kind == LATCH_BANK;
                cell.clocked_on = cell.is_latch ? state.enable : state.clocked_on;
                cell.clears.push_back(state.clear);
                cell.presets.push_back(state.preset);
            }
            keep(cell, library);
        }
    }
}
