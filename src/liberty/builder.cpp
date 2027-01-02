#include "builder.hpp"

#include "units.hpp"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>

namespace le::liberty
{
    namespace
    {
        constexpr std::string_view unknown_template_id = "LIB-007";
        constexpr std::string_view bad_table_id = "LIB-008";
        constexpr std::string_view bad_unit_id = "LIB-009";
        constexpr std::string_view unknown_pin_id = "LIB-010";
        constexpr std::string_view bad_value_id = "LIB-012";
        constexpr std::string_view unknown_name_id = "LIB-015";
        constexpr std::string_view bad_sequential_id = "LIB-016";

        // A table kind as its Liberty group is named (output_current_rise).
        std::string group_name(LibertyTableKind kind)
        {
            std::string out = le::to_string(kind);
            for (char &c : out)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }

        std::string upper(std::string_view text)
        {
            std::string out(text);
            for (char &c : out)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return out;
        }

        std::string trim(std::string_view text)
        {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
                text.remove_prefix(1);
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
                text.remove_suffix(1);
            return std::string(text);
        }

        /// Names in a related_pin-style list: spaces and/or commas.
        std::vector<std::string> split_names(std::string_view text)
        {
            std::vector<std::string> out;
            std::string current;
            for (char c : text)
            {
                if (std::isspace(static_cast<unsigned char>(c)) || c == ',')
                {
                    if (!current.empty())
                        out.push_back(std::move(current)), current.clear();
                }
                else
                    current += c;
            }
            if (!current.empty())
                out.push_back(std::move(current));
            return out;
        }

        // What a table axis's values are measured in.
        enum class AxisUnit
        {
            none,
            time,
            capacitance,
            voltage,
            distance,
        };

        AxisUnit axis_unit(LibertyTableVariable variable)
        {
            using V = LibertyTableVariable;
            switch (variable)
            {
            case V::INPUT_NET_TRANSITION:
            case V::RELATED_PIN_TRANSITION:
            case V::CONSTRAINED_PIN_TRANSITION:
            case V::INPUT_TRANSITION_TIME:
            case V::TIME:
            case V::INPUT_NOISE_WIDTH:
                return AxisUnit::time;
            case V::TOTAL_OUTPUT_NET_CAPACITANCE:
            case V::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE:
            case V::OUTPUT_NET_WIRE_CAP:
            case V::OUTPUT_NET_PIN_CAP:
                return AxisUnit::capacitance;
            case V::INPUT_NOISE_HEIGHT:
            case V::INPUT_VOLTAGE:
            case V::OUTPUT_VOLTAGE:
            case V::IV_OUTPUT_VOLTAGE:
                return AxisUnit::voltage;
            case V::OUTPUT_NET_LENGTH:
            case V::PATH_DISTANCE:
                return AxisUnit::distance;
            case V::NONE:
            case V::NORMALIZED_VOLTAGE:
            case V::PATH_DEPTH:
                return AxisUnit::none;
            }
            return AxisUnit::none;
        }

        // The table groups of a timing group (other than CCS output
        // current) and of a pin's receiver_capacitance group.
        const std::map<std::string, LibertyTableKind, std::less<>> &table_kinds()
        {
            using K = LibertyTableKind;
            static const std::map<std::string, K, std::less<>> kinds{
                {"cell_rise", K::CELL_RISE},
                {"cell_fall", K::CELL_FALL},
                {"rise_transition", K::RISE_TRANSITION},
                {"fall_transition", K::FALL_TRANSITION},
                {"rise_constraint", K::RISE_CONSTRAINT},
                {"fall_constraint", K::FALL_CONSTRAINT},
                {"rise_propagation", K::RISE_PROPAGATION},
                {"fall_propagation", K::FALL_PROPAGATION},
                {"retaining_rise", K::RETAINING_RISE},
                {"retaining_fall", K::RETAINING_FALL},
                {"retain_rise_slew", K::RETAIN_RISE_SLEW},
                {"retain_fall_slew", K::RETAIN_FALL_SLEW},
                {"receiver_capacitance1_rise", K::RECEIVER_CAPACITANCE1_RISE},
                {"receiver_capacitance1_fall", K::RECEIVER_CAPACITANCE1_FALL},
                {"receiver_capacitance2_rise", K::RECEIVER_CAPACITANCE2_RISE},
                {"receiver_capacitance2_fall", K::RECEIVER_CAPACITANCE2_FALL},
                {"noise_immunity_high", K::NOISE_IMMUNITY_HIGH},
                {"noise_immunity_low", K::NOISE_IMMUNITY_LOW},
                {"noise_immunity_above_high", K::NOISE_IMMUNITY_ABOVE_HIGH},
                {"noise_immunity_below_low", K::NOISE_IMMUNITY_BELOW_LOW},
                {"propagated_noise_height_high", K::PROPAGATED_NOISE_HEIGHT_HIGH},
                {"propagated_noise_height_low", K::PROPAGATED_NOISE_HEIGHT_LOW},
                {"propagated_noise_height_above_high", K::PROPAGATED_NOISE_HEIGHT_ABOVE_HIGH},
                {"propagated_noise_height_below_low", K::PROPAGATED_NOISE_HEIGHT_BELOW_LOW},
                {"propagated_noise_width_high", K::PROPAGATED_NOISE_WIDTH_HIGH},
                {"propagated_noise_width_low", K::PROPAGATED_NOISE_WIDTH_LOW},
                {"propagated_noise_width_above_high", K::PROPAGATED_NOISE_WIDTH_ABOVE_HIGH},
                {"propagated_noise_width_below_low", K::PROPAGATED_NOISE_WIDTH_BELOW_LOW},
                {"steady_state_current_high", K::STEADY_STATE_CURRENT_HIGH},
                {"steady_state_current_low", K::STEADY_STATE_CURRENT_LOW},
                {"steady_state_current_tristate", K::STEADY_STATE_CURRENT_TRISTATE},
            };
            return kinds;
        }

        // Noise data (CCSN and legacy): everything from DC_CURRENT on.
        bool is_noise(LibertyTableKind kind) { return kind >= LibertyTableKind::DC_CURRENT; }

        // What a table's values are measured in, as a multiple of SI.
        double value_scale(LibertyTableKind kind, const LibertyLibraryData &lib)
        {
            using K = LibertyTableKind;
            switch (kind)
            {
            case K::RECEIVER_CAPACITANCE1_RISE:
            case K::RECEIVER_CAPACITANCE1_FALL:
            case K::RECEIVER_CAPACITANCE2_RISE:
            case K::RECEIVER_CAPACITANCE2_FALL:
                return lib.capacitance_unit;
            case K::OCV_DERATE_FACTORS:
                return 1.0;
            case K::DC_CURRENT:
            case K::OUTPUT_CURRENT_RISE:
            case K::OUTPUT_CURRENT_FALL:
            case K::STEADY_STATE_CURRENT_HIGH:
            case K::STEADY_STATE_CURRENT_LOW:
            case K::STEADY_STATE_CURRENT_TRISTATE:
                return lib.current_unit;
            case K::OUTPUT_VOLTAGE_RISE:
            case K::OUTPUT_VOLTAGE_FALL:
            case K::PROPAGATED_NOISE_HIGH:
            case K::PROPAGATED_NOISE_LOW:
            case K::NOISE_IMMUNITY_HIGH:
            case K::NOISE_IMMUNITY_LOW:
            case K::NOISE_IMMUNITY_ABOVE_HIGH:
            case K::NOISE_IMMUNITY_BELOW_LOW:
            case K::PROPAGATED_NOISE_HEIGHT_HIGH:
            case K::PROPAGATED_NOISE_HEIGHT_LOW:
            case K::PROPAGATED_NOISE_HEIGHT_ABOVE_HIGH:
            case K::PROPAGATED_NOISE_HEIGHT_BELOW_LOW:
                return lib.voltage_unit;
            default:
                return lib.time_unit;
            }
        }

        // A timing group's table group: its kind and statistic, from an
        // LVF prefix (ocv_sigma_cell_rise is CELL_RISE, SIGMA).
        std::optional<std::pair<LibertyTableKind, LibertyTableStatistic>> timing_table(std::string_view name)
        {
            using S = LibertyTableStatistic;
            static const std::array<std::pair<std::string_view, S>, 4> prefixes{{
                {"ocv_sigma_", S::SIGMA},
                {"ocv_mean_shift_", S::MEAN_SHIFT},
                {"ocv_std_dev_", S::STD_DEV},
                {"ocv_skewness_", S::SKEWNESS},
            }};
            S statistic = S::NOMINAL;
            for (const auto &[prefix, s] : prefixes)
                if (name.starts_with(prefix))
                {
                    name.remove_prefix(prefix.size());
                    statistic = s;
                    break;
                }
            auto it = table_kinds().find(name);
            if (it == table_kinds().end())
                return std::nullopt;
            using K = LibertyTableKind;
            if (statistic != S::NOMINAL && (it->second == K::RISE_PROPAGATION || it->second == K::FALL_PROPAGATION ||
                                            it->second >= K::RECEIVER_CAPACITANCE1_RISE))
                return std::nullopt;
            return std::pair{it->second, statistic};
        }

        bool is_constraint(LibertyTableKind kind)
        {
            return kind == LibertyTableKind::RISE_CONSTRAINT || kind == LibertyTableKind::FALL_CONSTRAINT;
        }

        bool is_receiver_capacitance(LibertyTableKind kind)
        {
            using K = LibertyTableKind;
            return kind == K::RECEIVER_CAPACITANCE1_RISE || kind == K::RECEIVER_CAPACITANCE1_FALL ||
                   kind == K::RECEIVER_CAPACITANCE2_RISE || kind == K::RECEIVER_CAPACITANCE2_FALL;
        }

        struct Template
        {
            // Ordinary tables use three; vectors of propagated noise four.
            std::array<LibertyTableVariable, 4> variables{LibertyTableVariable::NONE, LibertyTableVariable::NONE,
                                                         LibertyTableVariable::NONE, LibertyTableVariable::NONE};
            // In the library's units, as written.
            std::array<std::vector<double>, 4> index;
            // A variable that isn't read (power, routing, DFM), if any.
            std::string unsupported_variable;
        };

        // An attribute as written, applied once the cell is complete.
        struct Attribute
        {
            std::string name;
            std::vector<std::string> values;
            int line = 0;
        };

        // One vector group of a CCS output current table, its numbers as
        // written (in the library's units).
        struct VectorSpec
        {
            std::string template_name;
            std::optional<double> reference_time;
            std::array<std::optional<std::vector<double>>, 4> index;
            std::optional<std::vector<double>> values;
            int line = 0;
        };

        struct TableSpec
        {
            LibertyTableKind kind{};
            std::string template_name;
            std::array<std::optional<std::string>, 3> index;
            std::vector<std::string> values;
            int line = 0;
            LibertyTableStatistic statistic = LibertyTableStatistic::NOMINAL;
            LibertySigmaType sigma_type = LibertySigmaType::EARLY_AND_LATE;
            std::optional<LibertyOcvRfType> rf_type;          // ocv_derate_factors
            std::optional<LibertyOcvDerateType> derate_type;
            std::optional<LibertyOcvPathType> path_type;
            bool polynomial = false;                          // orders/coefs: not modelled
            std::string name;                 // a driver waveform's driver_waveform_name
            std::string when;                 // a pin receiver_capacitance group's when
            std::vector<VectorSpec> vectors;  // CCS output current
        };

        // A CCS noise stage group as written.
        struct StageSpec
        {
            LibertyCcsnStageKind kind{};
            std::string name;
            std::vector<Attribute> attributes;
            std::vector<TableSpec> tables;
            int line = 0;
        };

        // A hyperbolic_noise_* group's coefficients as written.
        struct HyperbolicSpec
        {
            std::string region;
            std::array<std::optional<double>, 3> coefficients; // height, area, width
            int line = 0;
        };

        struct TimingSpec
        {
            std::vector<Attribute> attributes;
            std::vector<TableSpec> tables;
            int line = 0;
            std::vector<StageSpec> stages;
        };

        // An ocv_derate group as written.
        struct OcvDerateSpec
        {
            std::string name;
            std::vector<TableSpec> tables;
            int line = 0;
        };

        // A pin group (or the pin attributes of a bus or bundle): which pins
        // it names, its attributes and its timing groups.
        struct PinSpec
        {
            std::vector<std::string> names;
            std::vector<Attribute> attributes;
            std::vector<TimingSpec> timings;
            int line = 0;
            std::vector<TableSpec> tables; // receiver_capacitance tables
            std::vector<StageSpec> stages;
            std::vector<HyperbolicSpec> hyperbolic;
        };

        struct BusSpec
        {
            LibertyPinGroupKind kind = LibertyPinGroupKind::BUS;
            std::string name;
            std::string bus_type;
            std::vector<std::string> members;
            PinSpec own;               // the bus's or bundle's own attributes and timings
            std::vector<PinSpec> pins; // pin groups inside it
            int line = 0;
        };

        struct BusType
        {
            int from = 0;
            int to = 0;
        };

        // An ff, latch, ff_bank, latch_bank or statetable group as written.
        struct SequentialSpec
        {
            LibertySequentialKind kind{};
            std::vector<std::string> args;
            std::vector<Attribute> attributes;
            int line = 0;
        };

        // A generated_clock group, checked once the cell's pins are known.
        struct GeneratedClockSpec
        {
            std::string name;
            std::vector<Attribute> attributes;
            int line = 0;
        };

        struct ModeSpec
        {
            LibertyModeData data{};
            std::vector<int> lines; // each value's line
        };

        // A pin attribute holding a Boolean expression, checked once the
        // cell's names are known.
        struct ExpressionField
        {
            int pin = 0;
            std::string LibertyPinData::*field = nullptr;
            std::string_view name;
            int line = 0;
        };

        struct CellSpec
        {
            CellBuild build;
            std::vector<PinSpec> pins;
            std::vector<BusSpec> buses;
            std::vector<SequentialSpec> sequentials;
            std::vector<ModeSpec> modes;
            std::vector<GeneratedClockSpec> generated_clocks;
            std::map<std::string, BusType, std::less<>> types;
            int line = 0;
            std::map<std::string, int> derate_lines; // ocv_derate_group, ocv_derate_distance_group
            // Names a pin or pg_pin gives that must be pg_pins of the cell:
            // related_power_pin, related_ground_pin, related_bias_pin.
            struct RailUse
            {
                int pin = -1; // into build.pins, or -1 for a pg_pin's
                int pg = -1;  // into build.pg_pins, for a pg_pin's
                std::string attribute;
                std::string name;
                int line = 0;
            };
            std::vector<RailUse> rail_uses;
            // A pg_pin's expressions (pg_function, switch_function).
            struct PgExpression
            {
                int pg = 0;
                std::string attribute;
                int line = 0;
            };
            std::vector<PgExpression> pg_expressions;
        };

        // Shares equal arrays: one SharedArray per distinct content.
        class ArrayPool
        {
        public:
            SharedArray<double> get(std::vector<double> values)
            {
                std::uint64_t hash = 1469598103934665603ULL;
                for (double v : values)
                    hash = (hash ^ std::bit_cast<std::uint64_t>(v)) * 1099511628211ULL;
                auto &bucket = arrays_[hash];
                for (const SharedArray<double> &array : bucket)
                    if (std::equal(array.begin(), array.end(), values.begin(), values.end()))
                        return array;
                bucket.emplace_back(values);
                return bucket.back();
            }

        private:
            std::unordered_map<std::uint64_t, std::vector<SharedArray<double>>> arrays_;
        };

        enum class Ctx
        {
            top,
            library,
            templ,
            operating_conditions,
            wire_load,
            wire_load_selection,
            type,
            cell,
            pin,
            bus,
            timing,
            table,
            ccs_table,
            ccs_vector,
            receiver_capacitance,
            ocv_derate,
            ccsn_stage,
            hyperbolic,
            pg_pin,
            sequential,
            mode_definition,
            mode_value,
            generated_clock,
            skip,
        };

        // The sense of an arc from `from` to `pin` under `when`: from the
        // pin's function, or through a latch when the function is its
        // state (a transparent latch's data-to-output arc).
        LibertyTimingSense arc_sense(const std::vector<LibertySequentialData> &sequentials, const LibertyPinData &pin,
                                 const std::string &from, const std::string &when)
        {
            auto f = Function::parse(pin.function);
            if (!f)
                return LibertyTimingSense::NONE;
            std::optional<Function> condition;
            if (!when.empty())
                if (auto c = Function::parse(when))
                    condition = std::move(*c);
            auto sense_of = [&](const Function &g) { return condition ? g.unateness(from, *condition) : g.unateness(from); };
            Unateness u = sense_of(*f);
            if (u == Unateness::independent && !pin.state_variable.empty())
                for (const LibertySequentialData &seq : sequentials)
                {
                    const bool latch = seq.kind == LibertySequentialKind::LATCH || seq.kind == LibertySequentialKind::LATCH_BANK;
                    const bool second = seq.variable_2 == pin.state_variable;
                    if (!latch || seq.data_in.empty() || (seq.variable_1 != pin.state_variable && !second))
                        continue;
                    if (auto d = Function::parse(seq.data_in))
                    {
                        u = sense_of(*d);
                        if (second != pin.state_inverted)
                            u = u == Unateness::positive ? Unateness::negative : u == Unateness::negative ? Unateness::positive : u;
                    }
                    break;
                }
            return timing_sense(u);
        }

        class Builder : public Visitor
        {
        public:
            explicit Builder(BuildResult &result) : result_(result) {}

            void begin_group(std::string_view name, std::span<const Value> args, const Location &loc) override
            {
                const Ctx parent = stack_.empty() ? Ctx::top : stack_.back();
                if (parent == Ctx::skip)
                    return stack_.push_back(Ctx::skip);
                Ctx ctx = Ctx::skip;
                const std::string arg0 = args.empty() ? std::string() : std::string(args[0].text);
                switch (parent)
                {
                case Ctx::top:
                    if (name == "library")
                    {
                        start_library(arg0, loc);
                        ctx = Ctx::library;
                    }
                    else
                        unsupported("", name);
                    break;
                case Ctx::library:
                    ctx = library_group(name, arg0, loc);
                    break;
                case Ctx::cell:
                    ctx = cell_group(name, args, loc);
                    break;
                case Ctx::bus:
                    if (name == "pin")
                    {
                        bus().pins.push_back(PinSpec{names(args), {}, {}, loc.line});
                        pin_ = &bus().pins.back();
                        ctx = Ctx::pin;
                    }
                    else if (name == "timing")
                        ctx = start_timing(bus().own, loc);
                    else if (name == "receiver_capacitance")
                        ctx = start_receiver_capacitance();
                    else if (auto c = start_pin_noise(bus().own, name, arg0, loc))
                        ctx = *c;
                    else
                        ctx = skip_group(bus_kind_name(), name);
                    break;
                case Ctx::pin:
                    if (name == "timing")
                        ctx = start_timing(*pin_, loc);
                    else if (name == "receiver_capacitance")
                        ctx = start_receiver_capacitance();
                    else if (auto c = start_pin_noise(*pin_, name, arg0, loc))
                        ctx = *c;
                    else
                        ctx = skip_group("pin", name);
                    break;
                case Ctx::receiver_capacitance:
                    if (auto kind = table_kinds().find(name); kind != table_kinds().end() && is_receiver_capacitance(kind->second))
                    {
                        pin_->tables.push_back(TableSpec{kind->second, arg0, {}, {}, loc.line});
                        table_ = &pin_->tables.back();
                        ctx = Ctx::table;
                    }
                    else
                        ctx = skip_group("receiver_capacitance", name);
                    break;
                case Ctx::ccsn_stage:
                    if (name == "dc_current")
                    {
                        stage_->tables.push_back(TableSpec{LibertyTableKind::DC_CURRENT, arg0, {}, {}, loc.line});
                        table_ = &stage_->tables.back();
                        ctx = Ctx::table;
                    }
                    else if (auto kind = vector_kind(name))
                    {
                        stage_->tables.push_back(TableSpec{*kind, {}, {}, {}, loc.line});
                        table_ = &stage_->tables.back();
                        ctx = Ctx::ccs_table;
                    }
                    else
                        ctx = skip_group("ccsn_stage", name);
                    break;
                case Ctx::ocv_derate:
                    if (name == "ocv_derate_factors")
                    {
                        derate_.tables.push_back(TableSpec{LibertyTableKind::OCV_DERATE_FACTORS, arg0, {}, {}, loc.line});
                        table_ = &derate_.tables.back();
                        ctx = Ctx::table;
                    }
                    else
                        ctx = skip_group("ocv_derate", name);
                    break;
                case Ctx::ccs_table:
                    if (name == "vector")
                    {
                        table_->vectors.push_back(VectorSpec{arg0, {}, {}, {}, loc.line});
                        ctx = Ctx::ccs_vector;
                    }
                    else
                        ctx = skip_group(context_name(parent), name);
                    break;
                case Ctx::mode_definition:
                    if (name == "mode_value")
                    {
                        ModeSpec &mode = cell_.modes.back();
                        mode.data.values.push_back(trim(arg0));
                        mode.data.whens.emplace_back();
                        mode.data.sdf_conds.emplace_back();
                        mode.lines.push_back(loc.line);
                        ctx = Ctx::mode_value;
                    }
                    else
                        ctx = skip_group("mode_definition", name);
                    break;
                case Ctx::timing:
                    if (auto kind = timing_table(name))
                    {
                        if ((is_receiver_capacitance(kind->first) && skip_ccs()) || (is_noise(kind->first) && skip_noise()) ||
                            (kind->second != LibertyTableStatistic::NOMINAL && skip_lvf()))
                            ctx = Ctx::skip;
                        else
                        {
                            timing_->tables.push_back(TableSpec{kind->first, arg0, {}, {}, loc.line});
                            timing_->tables.back().statistic = kind->second;
                            table_ = &timing_->tables.back();
                            ctx = Ctx::table;
                        }
                    }
                    else if (name == "ccsn_first_stage" || name == "ccsn_last_stage")
                        ctx = skip_noise() ? Ctx::skip : start_stage(timing_->stages, name, "", loc);
                    else if (name == "output_current_rise" || name == "output_current_fall")
                    {
                        if (skip_ccs())
                            ctx = Ctx::skip;
                        else
                        {
                            const auto kind = name == "output_current_rise" ? LibertyTableKind::OUTPUT_CURRENT_RISE : LibertyTableKind::OUTPUT_CURRENT_FALL;
                            timing_->tables.push_back(TableSpec{kind, {}, {}, {}, loc.line});
                            table_ = &timing_->tables.back();
                            ctx = Ctx::ccs_table;
                        }
                    }
                    else
                        ctx = skip_group("timing", name);
                    break;
                default:
                    ctx = skip_group(context_name(parent), name);
                    break;
                }
                stack_.push_back(ctx);
            }

            void end_group(const Location &) override
            {
                if (stack_.empty())
                    return;
                const Ctx ctx = stack_.back();
                stack_.pop_back();
                switch (ctx)
                {
                case Ctx::library:
                    finish_library(*library_);
                    library_ = nullptr;
                    break;
                case Ctx::type:
                    in_cell_type_ = false;
                    break;
                case Ctx::cell:
                    finish_cell();
                    break;
                case Ctx::pin:
                    pin_ = stack_.back() == Ctx::bus ? &bus().own : nullptr;
                    break;
                case Ctx::timing:
                    timing_ = nullptr;
                    break;
                case Ctx::receiver_capacitance:
                    for (std::size_t i = receiver_first_; i < pin_->tables.size(); ++i)
                        pin_->tables[i].when = receiver_when_;
                    break;
                case Ctx::table:
                    if (stack_.back() == Ctx::library)
                        finish_driver_waveform();
                    table_ = nullptr;
                    break;
                case Ctx::ocv_derate:
                    finish_ocv_derate(stack_.back() == Ctx::library ? library_->ocv_derates : cell_.build.ocv_derates);
                    break;
                default:
                    break;
                }
            }

            void simple(std::string_view name, const Value &value, const Location &loc) override
            {
                attribute(name, std::vector<std::string>{std::string(value.text)}, loc);
            }

            void complex(std::string_view name, std::span<const Value> values, const Location &loc) override
            {
                std::vector<std::string> texts;
                for (const Value &value : values)
                    texts.emplace_back(value.text);
                attribute(name, std::move(texts), loc);
            }

            void set_file(std::string_view file) { file_ = file; }
            void set_options(const BuildOptions &options) { options_ = options; }

        private:
            // ---- errors and unsupported attributes ----

            void error(std::string_view id, int line, std::string text)
            {
                result_.errors.push_back(Error{std::string(id), std::format("{}:{}: {}", file_, line, text)});
            }

            void unsupported(std::string_view parent, std::string_view name)
            {
                if (!library_)
                    return;
                std::string key = parent.empty() ? std::string(name) : std::format("{}/{}", parent, name);
                ++unsupported_[std::move(key)];
            }

            Ctx skip_group(std::string_view parent, std::string_view name)
            {
                // Power groups are parsed and dropped; everything else LibraryBuild
                // has no field for is counted.
                if (name != "internal_power" && name != "leakage_power")
                    unsupported(parent, name);
                return Ctx::skip;
            }

            static std::string_view context_name(Ctx ctx)
            {
                switch (ctx)
                {
                case Ctx::library: return "library";
                case Ctx::templ: return "lu_table_template";
                case Ctx::operating_conditions: return "operating_conditions";
                case Ctx::wire_load: return "wire_load";
                case Ctx::wire_load_selection: return "wire_load_selection";
                case Ctx::type: return "type";
                case Ctx::cell: return "cell";
                case Ctx::pin: return "pin";
                case Ctx::bus: return "bus";
                case Ctx::timing: return "timing";
                case Ctx::table: return "table";
                case Ctx::ccs_table: return "output_current";
                case Ctx::ccs_vector: return "vector";
                case Ctx::receiver_capacitance: return "receiver_capacitance";
                case Ctx::ocv_derate: return "ocv_derate";
                case Ctx::ccsn_stage: return "ccsn_stage";
                case Ctx::hyperbolic: return "hyperbolic_noise";
                case Ctx::pg_pin: return "pg_pin";
                case Ctx::sequential: return "sequential";
                case Ctx::mode_definition: return "mode_definition";
                case Ctx::mode_value: return "mode_value";
                case Ctx::generated_clock: return "generated_clock";
                default: return "";
                }
            }

            std::string_view bus_kind_name() { return bus().kind == LibertyPinGroupKind::BUS ? "bus" : "bundle"; }

            std::optional<double> number(std::string_view text, int line, std::string_view what)
            {
                const Value value{text, false};
                if (auto n = value.number())
                    return n;
                error(bad_value_id, line, std::format("{} must be a number, not '{}'", what, text));
                return std::nullopt;
            }

            std::optional<bool> boolean(std::string_view text, int line, std::string_view what)
            {
                const std::string word = upper(trim(text));
                if (word == "TRUE")
                    return true;
                if (word == "FALSE")
                    return false;
                error(bad_value_id, line, std::format("{} must be true or false, not '{}'", what, text));
                return std::nullopt;
            }

            std::optional<std::vector<double>> numbers(std::string_view text, int line, std::string_view what)
            {
                std::vector<double> out;
                if (parse_numbers(text, out))
                    return out;
                error(bad_value_id, line, std::format("{} must be a list of numbers, not '{}'", what, text));
                return std::nullopt;
            }

            // ---- the library ----

            void start_library(const std::string &name, const Location &)
            {
                result_.libraries.emplace_back();
                library_ = &result_.libraries.back();
                LibertyLibraryData &data = library_->data;
                data.name = name;
                data.file = std::string(file_);
                // Liberty's defaults for a library that doesn't state them.
                data.time_unit = 1e-9;
                data.capacitance_unit = 1e-12;
                data.voltage_unit = 1.0;
                data.current_unit = 1e-3;
                data.resistance_unit = 1e3;
                data.power_unit = 1e-9;
                data.distance_unit = 1e-6;
                data.input_threshold_pct_rise = data.input_threshold_pct_fall = 50;
                data.output_threshold_pct_rise = data.output_threshold_pct_fall = 50;
                data.slew_lower_threshold_pct_rise = data.slew_lower_threshold_pct_fall = 20;
                data.slew_upper_threshold_pct_rise = data.slew_upper_threshold_pct_fall = 80;
                data.slew_derate_from_library = 1.0;
                templates_.clear();
                bus_types_.clear();
                unsupported_.clear();
                pending_.clear();
                waveform_uses_.clear();
                voltage_uses_.clear();
                skipped_ccs_ = false;
                skipped_noise_ = false;
                skipped_lvf_ = false;
                derate_lines_.clear();
                default_derate_line_ = default_distance_line_ = 0;
                data.ocv_arc_depth = 1.0;
            }

            Ctx library_group(std::string_view name, const std::string &arg0, const Location &loc)
            {
                if (name == "cell")
                {
                    cell_ = CellSpec{};
                    cell_.build.data.name = arg0;
                    cell_.line = loc.line;
                    cell_.types = bus_types_;
                    return Ctx::cell;
                }
                if (name.ends_with("_template") && name != "power_lut_template")
                {
                    template_name_ = arg0;
                    templates_[arg0] = Template{};
                    return Ctx::templ;
                }
                if (name == "operating_conditions")
                {
                    LibertyOperatingConditionsData data{};
                    data.name = arg0;
                    library_->operating_conditions.push_back(std::move(data));
                    return Ctx::operating_conditions;
                }
                if (name == "wire_load")
                {
                    LibertyWireLoadData data{};
                    data.name = arg0;
                    library_->wire_loads.push_back(std::move(data));
                    return Ctx::wire_load;
                }
                if (name == "wire_load_selection")
                {
                    LibertyWireLoadSelectionData data{};
                    data.name = arg0;
                    library_->wire_load_selections.push_back(std::move(data));
                    return Ctx::wire_load_selection;
                }
                if (name == "type")
                {
                    type_name_ = arg0;
                    bus_types_[arg0] = BusType{};
                    return Ctx::type;
                }
                if (name == "ocv_derate")
                    return start_ocv_derate(arg0, loc);
                if (name == "normalized_driver_waveform")
                {
                    if (skip_ccs())
                        return Ctx::skip;
                    waveform_ = TableSpec{LibertyTableKind::NORMALIZED_DRIVER_WAVEFORM, arg0, {}, {}, loc.line};
                    table_ = &waveform_;
                    return Ctx::table;
                }
                return skip_group("library", name);
            }

            // ---- cells, pins, buses ----

            static std::vector<std::string> names(std::span<const Value> args)
            {
                std::vector<std::string> out;
                for (const Value &arg : args)
                    for (std::string &name : split_names(arg.text))
                        out.push_back(std::move(name));
                return out;
            }

            BusSpec &bus() { return cell_.buses.back(); }

            Ctx cell_group(std::string_view name, std::span<const Value> args, const Location &loc)
            {
                const std::string arg0 = args.empty() ? std::string() : std::string(args[0].text);
                if (name == "pin")
                {
                    cell_.pins.push_back(PinSpec{names(args), {}, {}, loc.line});
                    pin_ = &cell_.pins.back();
                    return Ctx::pin;
                }
                if (name == "bus" || name == "bundle")
                {
                    BusSpec spec;
                    spec.kind = name == "bus" ? LibertyPinGroupKind::BUS : LibertyPinGroupKind::BUNDLE;
                    spec.name = arg0;
                    spec.line = loc.line;
                    spec.own.line = loc.line;
                    cell_.buses.push_back(std::move(spec));
                    pin_ = &bus().own;
                    return Ctx::bus;
                }
                if (name == "pg_pin")
                {
                    LibertyPgPinData data{};
                    data.name = arg0;
                    cell_.build.pg_pins.push_back(std::move(data));
                    return Ctx::pg_pin;
                }
                if (name == "type")
                {
                    type_name_ = arg0;
                    cell_.types[arg0] = BusType{};
                    in_cell_type_ = true;
                    return Ctx::type;
                }
                static const std::map<std::string, LibertySequentialKind, std::less<>> sequential_kinds{
                    {"ff", LibertySequentialKind::FF},
                    {"latch", LibertySequentialKind::LATCH},
                    {"ff_bank", LibertySequentialKind::FF_BANK},
                    {"latch_bank", LibertySequentialKind::LATCH_BANK},
                    {"statetable", LibertySequentialKind::STATETABLE},
                };
                if (auto kind = sequential_kinds.find(name); kind != sequential_kinds.end())
                {
                    SequentialSpec spec;
                    spec.kind = kind->second;
                    spec.line = loc.line;
                    for (const Value &arg : args)
                        spec.args.push_back(trim(arg.text));
                    cell_.sequentials.push_back(std::move(spec));
                    return Ctx::sequential;
                }
                if (name == "ocv_derate")
                    return start_ocv_derate(arg0, loc);
                if (name == "mode_definition")
                {
                    ModeSpec mode;
                    mode.data.name = trim(arg0);
                    cell_.modes.push_back(std::move(mode));
                    return Ctx::mode_definition;
                }
                if (name == "generated_clock")
                {
                    cell_.generated_clocks.push_back({trim(arg0), {}, loc.line});
                    return Ctx::generated_clock;
                }
                return skip_group("cell", name);
            }

            // A pin's (or bus's) CCS noise and hyperbolic noise groups; empty
            // for any other group.
            std::optional<Ctx> start_pin_noise(PinSpec &pin, std::string_view name, const std::string &arg0, const Location &loc)
            {
                const bool stage = name == "ccsn_first_stage" || name == "ccsn_last_stage" || name == "input_ccb" || name == "output_ccb";
                const bool hyperbolic = name == "hyperbolic_noise_high" || name == "hyperbolic_noise_low" ||
                                        name == "hyperbolic_noise_above_high" || name == "hyperbolic_noise_below_low";
                if (!stage && !hyperbolic)
                    return std::nullopt;
                if (skip_noise())
                    return Ctx::skip;
                if (stage)
                    return start_stage(pin.stages, name, arg0, loc);
                pin.hyperbolic.push_back(HyperbolicSpec{std::string(name.substr(std::string_view("hyperbolic_noise_").size())), {}, loc.line});
                hyperbolic_ = &pin.hyperbolic.back();
                return Ctx::hyperbolic;
            }

            Ctx start_stage(std::vector<StageSpec> &stages, std::string_view name, const std::string &arg0, const Location &loc)
            {
                using SK = LibertyCcsnStageKind;
                const SK kind = name == "ccsn_first_stage" ? SK::FIRST_STAGE
                                : name == "ccsn_last_stage" ? SK::LAST_STAGE
                                : name == "input_ccb"       ? SK::INPUT_CCB
                                                            : SK::OUTPUT_CCB;
                stages.push_back(StageSpec{kind, trim(arg0), {}, {}, loc.line});
                stage_ = &stages.back();
                return Ctx::ccsn_stage;
            }

            static std::optional<LibertyTableKind> vector_kind(std::string_view name)
            {
                using K = LibertyTableKind;
                if (name == "output_voltage_rise")
                    return K::OUTPUT_VOLTAGE_RISE;
                if (name == "output_voltage_fall")
                    return K::OUTPUT_VOLTAGE_FALL;
                if (name == "propagated_noise_high")
                    return K::PROPAGATED_NOISE_HIGH;
                if (name == "propagated_noise_low")
                    return K::PROPAGATED_NOISE_LOW;
                return std::nullopt;
            }

            // Whether LVF tables are left out; notes that some were.
            bool skip_lvf()
            {
                if (options_.skip_lvf)
                    skipped_lvf_ = true;
                return options_.skip_lvf;
            }

            // Whether noise data is left out; notes that some was.
            bool skip_noise()
            {
                if (options_.skip_noise)
                    skipped_noise_ = true;
                return options_.skip_noise;
            }

            Ctx start_ocv_derate(const std::string &name, const Location &loc)
            {
                derate_ = OcvDerateSpec{name, {}, loc.line};
                return Ctx::ocv_derate;
            }

            Ctx start_receiver_capacitance()
            {
                if (skip_ccs())
                    return Ctx::skip;
                receiver_first_ = pin_->tables.size();
                receiver_when_.clear();
                return Ctx::receiver_capacitance;
            }

            // Whether CCS data is left out; notes that some was.
            bool skip_ccs()
            {
                if (options_.skip_ccs)
                    skipped_ccs_ = true;
                return options_.skip_ccs;
            }

            Ctx start_timing(PinSpec &pin, const Location &loc)
            {
                pin.timings.push_back(TimingSpec{{}, {}, loc.line});
                timing_ = &pin.timings.back();
                return Ctx::timing;
            }

            // ---- attributes ----

            void attribute(std::string_view name, std::vector<std::string> values, const Location &loc)
            {
                if (stack_.empty() || values.empty())
                    return;
                const int line = loc.line;
                switch (stack_.back())
                {
                case Ctx::library: library_attribute(name, values, line); break;
                case Ctx::templ: template_attribute(name, values, line); break;
                case Ctx::operating_conditions: operating_conditions_attribute(name, values, line); break;
                case Ctx::wire_load: wire_load_attribute(name, values, line); break;
                case Ctx::wire_load_selection: wire_load_selection_attribute(name, values, line); break;
                case Ctx::type: type_attribute(name, values, line); break;
                case Ctx::cell: cell_attribute(name, values, line); break;
                case Ctx::pin: pin_->attributes.push_back(Attribute{std::string(name), std::move(values), line}); break;
                case Ctx::bus:
                    if (name == "bus_type")
                        bus().bus_type = trim(values[0]);
                    else if (name == "members")
                        for (const std::string &value : values)
                            for (std::string &member : split_names(value))
                                bus().members.push_back(std::move(member));
                    else
                        bus().own.attributes.push_back(Attribute{std::string(name), std::move(values), line});
                    break;
                case Ctx::timing: timing_->attributes.push_back(Attribute{std::string(name), std::move(values), line}); break;
                case Ctx::table: table_attribute(name, values, line); break;
                case Ctx::ccs_vector: vector_attribute(name, values, line); break;
                case Ctx::receiver_capacitance:
                    if (name == "when")
                    {
                        receiver_when_ = trim(values[0]);
                    }
                    else
                        unsupported("receiver_capacitance", name);
                    break;
                case Ctx::ccs_table: unsupported("output_current", name); break;
                case Ctx::ocv_derate: unsupported("ocv_derate", name); break;
                case Ctx::ccsn_stage: stage_->attributes.push_back(Attribute{std::string(name), std::move(values), line}); break;
                case Ctx::hyperbolic:
                {
                    static const std::array<std::string_view, 3> names{"height_coefficient", "area_coefficient", "width_coefficient"};
                    auto it = std::ranges::find(names, name);
                    if (it == names.end())
                        unsupported("hyperbolic_noise", name);
                    else if (auto n = number(values[0], line, name))
                        hyperbolic_->coefficients[it - names.begin()] = *n;
                    break;
                }
                case Ctx::pg_pin: pg_pin_attribute(name, values, line); break;
                case Ctx::sequential:
                    cell_.sequentials.back().attributes.push_back(Attribute{std::string(name), std::move(values), line});
                    break;
                case Ctx::mode_value:
                {
                    LibertyModeData &mode = cell_.modes.back().data;
                    if (name == "when")
                        mode.whens.back() = trim(values[0]);
                    else if (name == "sdf_cond")
                        mode.sdf_conds.back() = trim(values[0]);
                    else
                        unsupported("mode_value", name);
                    break;
                }
                case Ctx::generated_clock:
                    cell_.generated_clocks.back().attributes.push_back(Attribute{std::string(name), std::move(values), line});
                    break;
                default: break;
                }
            }

            void unit(std::string_view name, const std::string &text, Quantity quantity, double &out, int line)
            {
                if (auto scale = parse_unit(trim(text), quantity))
                    out = *scale;
                else
                    error(bad_unit_id, line, std::format("{} '{}': {}", name, text, scale.error().text));
            }

            void library_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyLibraryData &data = library_->data;
                const std::string &v = values[0];
                auto set_number = [&](double &field)
                {
                    if (auto n = number(v, line, name))
                        field = *n;
                };
                auto set_optional = [&](std::optional<double> &field, double scale)
                {
                    if (auto n = number(v, line, name))
                        field = *n * scale;
                };
                static const std::map<std::string, double LibertyLibraryData::*, std::less<>> thresholds{
                    {"input_threshold_pct_rise", &LibertyLibraryData::input_threshold_pct_rise},
                    {"input_threshold_pct_fall", &LibertyLibraryData::input_threshold_pct_fall},
                    {"output_threshold_pct_rise", &LibertyLibraryData::output_threshold_pct_rise},
                    {"output_threshold_pct_fall", &LibertyLibraryData::output_threshold_pct_fall},
                    {"slew_lower_threshold_pct_rise", &LibertyLibraryData::slew_lower_threshold_pct_rise},
                    {"slew_lower_threshold_pct_fall", &LibertyLibraryData::slew_lower_threshold_pct_fall},
                    {"slew_upper_threshold_pct_rise", &LibertyLibraryData::slew_upper_threshold_pct_rise},
                    {"slew_upper_threshold_pct_fall", &LibertyLibraryData::slew_upper_threshold_pct_fall},
                    {"slew_derate_from_library", &LibertyLibraryData::slew_derate_from_library},
                    {"nom_process", &LibertyLibraryData::nom_process},
                    {"nom_temperature", &LibertyLibraryData::nom_temperature},
                };
                if (auto it = thresholds.find(name); it != thresholds.end())
                    return set_number(data.*(it->second));
                if (name == "voltage_map")
                {
                    if (values.size() != 2)
                        return error(bad_value_id, line, "voltage_map takes a name and a voltage");
                    const std::string supply = trim(values[0]);
                    auto n = number(values[1], line, name);
                    if (!n)
                        return;
                    if (std::ranges::any_of(library_->voltages, [&](const LibertyVoltageData &x) { return x.name == supply; }))
                        return error(bad_value_id, line, std::format("voltage_map {} is given twice", supply));
                    LibertyVoltageData voltage{};
                    voltage.name = supply;
                    voltage.voltage = *n; // scaled when the library ends
                    library_->voltages.push_back(std::move(voltage));
                    return;
                }
                if (name == "delay_model")
                    data.delay_model = trim(v);
                else if (name == "time_unit")
                    unit(name, v, Quantity::time, data.time_unit, line);
                else if (name == "voltage_unit")
                    unit(name, v, Quantity::voltage, data.voltage_unit, line);
                else if (name == "current_unit")
                    unit(name, v, Quantity::current, data.current_unit, line);
                else if (name == "pulling_resistance_unit")
                    unit(name, v, Quantity::resistance, data.resistance_unit, line);
                else if (name == "leakage_power_unit")
                    unit(name, v, Quantity::power, data.power_unit, line);
                else if (name == "capacitive_load_unit")
                {
                    // capacitive_load_unit (number, unit)
                    std::optional<double> n = values.size() == 2 ? number(values[0], line, name) : std::nullopt;
                    if (values.size() != 2)
                        error(bad_unit_id, line, "capacitive_load_unit takes a number and a unit");
                    double scale = 0;
                    if (n && values.size() == 2)
                    {
                        unit(name, values[1], Quantity::capacitance, scale, line);
                        if (scale > 0)
                            data.capacitance_unit = *n * scale;
                    }
                }
                else if (name == "distance_unit")
                {
                    // Lengths are only scaled, so parse them by hand: um, mm, m.
                    const std::string text = trim(v);
                    std::size_t end = 0;
                    while (end < text.size() && (std::isdigit(static_cast<unsigned char>(text[end])) || text[end] == '.'))
                        ++end;
                    double count = 1;
                    if (end > 0)
                        std::from_chars(text.data(), text.data() + end, count);
                    const std::string suffix = text.substr(end);
                    static const std::map<std::string, double, std::less<>> lengths{
                        {"m", 1.0}, {"mm", 1e-3}, {"um", 1e-6}, {"nm", 1e-9}};
                    if (auto it = lengths.find(suffix); it != lengths.end())
                        data.distance_unit = count * it->second;
                    else
                        error(bad_unit_id, line, std::format("distance_unit '{}' isn't a length", v));
                }
                else if (name == "nom_voltage")
                {
                    if (auto n = number(v, line, name))
                        data.nom_voltage = *n; // scaled when the library ends
                }
                else if (name == "default_max_transition")
                    set_optional(pending_.max_transition, 1);
                else if (name == "default_max_capacitance")
                    set_optional(pending_.max_capacitance, 1);
                else if (name == "default_input_pin_cap")
                    set_optional(pending_.input_pin_cap, 1);
                else if (name == "default_output_pin_cap")
                    set_optional(pending_.output_pin_cap, 1);
                else if (name == "default_inout_pin_cap")
                    set_optional(pending_.inout_pin_cap, 1);
                else if (name == "default_max_fanout")
                    set_optional(data.default_max_fanout, 1);
                else if (name == "default_fanout_load")
                    set_optional(data.default_fanout_load, 1);
                else if (name == "default_wire_load")
                    data.default_wire_load = trim(v);
                else if (name == "default_wire_load_mode")
                    data.default_wire_load_mode = trim(v);
                else if (name == "default_wire_load_selection")
                    data.default_wire_load_selection = trim(v);
                else if (name == "default_operating_conditions")
                    data.default_operating_conditions = trim(v);
                else if (name == "default_ocv_derate_group")
                {
                    data.default_ocv_derate_group = trim(v);
                    default_derate_line_ = line;
                }
                else if (name == "default_ocv_derate_distance_group")
                {
                    data.default_ocv_derate_distance_group = trim(v);
                    default_distance_line_ = line;
                }
                else if (name == "ocv_arc_depth")
                {
                    if (auto n = number(v, line, name))
                        data.ocv_arc_depth = *n;
                }
                else if (name.starts_with("k_"))
                {
                    if (auto n = number(v, line, name))
                    {
                        data.k_factor_names.emplace_back(name);
                        data.k_factor_values.push_back(*n);
                    }
                }
                else
                    unsupported("library", name);
            }

            void template_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                Template &t = templates_[template_name_];
                for (int i = 0; i < 4; ++i)
                {
                    if (name == std::format("variable_{}", i + 1))
                    {
                        const std::string variable = trim(values[0]);
                        if (auto v = liberty_table_variable_from_string(upper(variable)); v && *v != LibertyTableVariable::NONE)
                            t.variables[i] = *v;
                        else
                        {
                            t.unsupported_variable = variable;
                            unsupported("lu_table_template", variable);
                        }
                        return;
                    }
                    if (name == std::format("index_{}", i + 1))
                    {
                        if (auto n = numbers(values[0], line, name))
                            t.index[i] = std::move(*n);
                        return;
                    }
                }
                unsupported("lu_table_template", name);
            }

            void operating_conditions_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyOperatingConditionsData &data = library_->operating_conditions.back();
                if (name == "tree_type")
                    data.tree_type = trim(values[0]);
                else if (name == "process" || name == "voltage" || name == "temperature")
                {
                    if (auto n = number(values[0], line, name))
                        (name == "process" ? data.process : name == "voltage" ? data.voltage : data.temperature) = *n;
                }
                else
                    unsupported("operating_conditions", name);
            }

            void wire_load_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyWireLoadData &data = library_->wire_loads.back();
                if (name == "fanout_length")
                {
                    if (values.size() < 2)
                        return error(bad_value_id, line, "fanout_length takes a fanout and a length");
                    auto fanout = number(values[0], line, name);
                    auto length = number(values[1], line, name);
                    if (fanout && length)
                    {
                        data.fanouts.push_back(static_cast<int>(*fanout));
                        data.lengths.push_back(*length);
                    }
                    return;
                }
                double *field = name == "resistance"    ? &data.resistance
                                : name == "capacitance" ? &data.capacitance
                                : name == "area"        ? &data.area
                                : name == "slope"       ? &data.slope
                                                        : nullptr;
                if (!field)
                    return unsupported("wire_load", name);
                if (auto n = number(values[0], line, name))
                    *field = *n;
            }

            void wire_load_selection_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyWireLoadSelectionData &data = library_->wire_load_selections.back();
                if (name != "wire_load_from_area")
                    return unsupported("wire_load_selection", name);
                if (values.size() != 3)
                    return error(bad_value_id, line, "wire_load_from_area takes a minimum area, a maximum area and a wire load");
                auto lo = number(values[0], line, name);
                auto hi = number(values[1], line, name);
                if (lo && hi)
                {
                    data.min_areas.push_back(*lo);
                    data.max_areas.push_back(*hi);
                    data.wire_loads.push_back(trim(values[2]));
                }
            }

            void type_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                auto &types = in_cell_type_ ? cell_.types : bus_types_;
                BusType &type = types[type_name_];
                if (name == "bit_from" || name == "bit_to")
                {
                    if (auto n = number(values[0], line, name))
                        (name == "bit_from" ? type.from : type.to) = static_cast<int>(*n);
                }
                // base_type, data_type, bit_width and downto follow from bit_from and bit_to.
            }

            void cell_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyCellData &data = cell_.build.data;
                const std::string &v = values[0];
                if (name == "area")
                {
                    if (auto n = number(v, line, name))
                        data.area = *n;
                }
                else if (name == "dont_use" || name == "dont_touch" || name == "is_macro_cell" || name == "pad_cell")
                {
                    if (auto b = boolean(v, line, name))
                        (name == "dont_use"     ? data.dont_use
                         : name == "dont_touch" ? data.dont_touch
                         : name == "pad_cell"   ? data.is_pad
                                                : data.is_macro) = *b;
                }
                else if (name == "cell_footprint")
                    data.footprint = trim(v);
                else if (name == "clock_gating_integrated_cell")
                    data.clock_gating = trim(v);
                else if (name == "ocv_derate_group" || name == "ocv_derate_distance_group")
                {
                    (name == "ocv_derate_group" ? data.ocv_derate_group : data.ocv_derate_distance_group) = trim(v);
                    cell_.derate_lines[std::string(name)] = line;
                }
                else if (name == "ocv_arc_depth")
                {
                    if (auto n = number(v, line, name))
                        data.ocv_arc_depth = *n;
                }
                else if (name == "is_level_shifter" || name == "is_isolation_cell" || name == "is_clock_isolation_cell" || name == "always_on")
                {
                    if (auto b = boolean(v, line, name))
                        (name == "is_level_shifter"    ? data.is_level_shifter
                         : name == "is_isolation_cell" ? data.is_isolation_cell
                         : name == "always_on"         ? data.always_on
                                                       : data.is_clock_isolation_cell) = *b;
                }
                else if (name == "level_shifter_type")
                {
                    if (auto t = liberty_level_shifter_type_from_string(upper(trim(v))); t && *t != LibertyLevelShifterType::NONE)
                        data.level_shifter_type = *t;
                    else
                        error(bad_value_id, line, std::format("level_shifter_type '{}' isn't LH, HL or HL_LH", trim(v)));
                }
                else if (name == "input_voltage_range" || name == "output_voltage_range")
                {
                    if (values.size() != 2)
                        return error(bad_value_id, line, std::format("{} takes two numbers", name));
                    auto lo = number(values[0], line, name), hi = number(values[1], line, name);
                    if (lo && hi)
                        (name == "input_voltage_range" ? data.input_voltage_range : data.output_voltage_range) =
                            std::vector<double>{*lo * library_->data.voltage_unit, *hi * library_->data.voltage_unit};
                }
                else if (name == "switch_cell_type")
                {
                    if (auto t = liberty_switch_cell_type_from_string(upper(trim(v))); t && *t != LibertySwitchCellType::NONE)
                        data.switch_cell_type = *t;
                    else
                        error(bad_value_id, line, std::format("switch_cell_type '{}' isn't coarse_grain or fine_grain", trim(v)));
                }
                else if (name == "retention_cell")
                    data.retention_cell = trim(v);
                else
                    unsupported("cell", name);
            }

            void table_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                TableSpec &table = *table_;
                if (name == "values")
                    table.values = values;
                else if (name == "index_1" || name == "index_2" || name == "index_3")
                    table.index[name.back() - '1'] = values[0];
                else if (name == "driver_waveform_name" && table.kind == LibertyTableKind::NORMALIZED_DRIVER_WAVEFORM)
                    table.name = trim(values[0]);
                else if (name == "orders" || name == "coefs")
                    table.polynomial = true;
                else if (name == "sigma_type" && table.statistic != LibertyTableStatistic::NOMINAL)
                {
                    // The reference leaves sigma_type out of constraint
                    // tables: counted and ignored there.
                    if (is_constraint(table.kind))
                        unsupported("ocv_constraint_table", name);
                    else if (auto t = liberty_sigma_type_from_string(upper(trim(values[0]))))
                        table.sigma_type = *t;
                    else
                        error(bad_value_id, line, std::format("sigma_type '{}' isn't early, late or early_and_late", trim(values[0])));
                }
                else if (table.kind == LibertyTableKind::OCV_DERATE_FACTORS && (name == "rf_type" || name == "derate_type" || name == "path_type"))
                {
                    const std::string word = upper(trim(values[0]));
                    bool ok = false;
                    if (name == "rf_type")
                    {
                        if (auto t = liberty_ocv_rf_type_from_string(word))
                            table.rf_type = *t, ok = true;
                    }
                    else if (name == "derate_type")
                    {
                        if (auto t = liberty_ocv_derate_type_from_string(word))
                            table.derate_type = *t, ok = true;
                    }
                    else if (auto t = liberty_ocv_path_type_from_string(word))
                        table.path_type = *t, ok = true;
                    if (!ok)
                        error(bad_value_id, line,
                              std::format("{} '{}' isn't one of {}", name, trim(values[0]),
                                          name == "rf_type" ? "rise, fall, rise_and_fall" : name == "derate_type" ? "early, late" : "clock, data, clock_and_data"));
                }
                else
                    unsupported("table", name);
            }

            void vector_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                VectorSpec &vector = table_->vectors.back();
                if (name == "reference_time")
                {
                    if (auto n = number(values[0], line, name))
                        vector.reference_time = *n;
                }
                else if (name == "index_1" || name == "index_2" || name == "index_3" || name == "index_4")
                {
                    if (auto n = numbers(values[0], line, name))
                        vector.index[name.back() - '1'] = std::move(*n);
                }
                else if (name == "values")
                {
                    std::vector<double> all;
                    for (const std::string &row : values)
                    {
                        auto n = numbers(row, line, name);
                        if (!n)
                            return;
                        all.insert(all.end(), n->begin(), n->end());
                    }
                    vector.values = std::move(all);
                }
                else
                    unsupported("vector", name);
            }

            void pg_pin_attribute(std::string_view name, const std::vector<std::string> &values, int line)
            {
                LibertyPgPinData &data = cell_.build.pg_pins.back();
                const int index = static_cast<int>(cell_.build.pg_pins.size()) - 1;
                const std::string v = trim(values[0]);
                if (name == "pg_type")
                {
                    if (auto t = liberty_pg_type_from_string(upper(v)); t && *t != LibertyPgType::NONE)
                        data.pg_type = *t;
                    else
                        error(bad_value_id, line, std::format("pg_type '{}' isn't one of primary_power, primary_ground, backup_power, "
                                                              "backup_ground, internal_power, internal_ground, pwell, nwell, deeppwell, deepnwell",
                                                              v));
                }
                else if (name == "voltage_name")
                {
                    data.voltage_name = v;
                    voltage_uses_.push_back(VoltageUse{v, std::format("cell {} pg_pin {}'s voltage_name", cell_.build.data.name, data.name), line});
                }
                else if (name == "user_pg_type")
                    data.user_pg_type = v;
                else if (name == "physical_connection")
                    data.physical_connection = v;
                else if (name == "direction")
                {
                    if (auto d = liberty_pin_direction_from_string(upper(v)))
                        data.direction = *d;
                    else
                        error(bad_value_id, line, std::format("direction '{}' isn't input, output, inout or internal", v));
                }
                else if (name == "std_cell_main_rail" || name == "permit_power_down")
                {
                    if (auto b = boolean(v, line, name))
                        (name == "std_cell_main_rail" ? data.std_cell_main_rail : data.permit_power_down) = *b;
                }
                else if (name == "related_bias_pin")
                    for (std::string &bias : split_names(v))
                    {
                        cell_.rail_uses.push_back(CellSpec::RailUse{-1, index, "related_bias_pin", bias, line});
                        data.related_bias_pins.push_back(std::move(bias));
                    }
                else if (name == "switch_function" || name == "pg_function")
                {
                    (name == "switch_function" ? data.switch_function : data.pg_function) = v;
                    cell_.pg_expressions.push_back(CellSpec::PgExpression{index, std::string(name), line});
                }
                else
                    unsupported("pg_pin", name);
            }

            // ---- finishing a cell ----

            int pin_index(const std::string &name) const
            {
                auto it = pin_names_.find(name);
                return it == pin_names_.end() ? -1 : it->second;
            }

            int add_pin(const std::string &name, int line)
            {
                if (int i = pin_index(name); i >= 0)
                    return i;
                LibertyPinData data{};
                data.name = name;
                data.bit = -1;
                data.direction = LibertyPinDirection::INPUT;
                cell_.build.pins.push_back(std::move(data));
                (void)line;
                const int index = static_cast<int>(cell_.build.pins.size()) - 1;
                pin_names_[name] = index;
                return index;
            }

            // The pins a name refers to: a pin, a bus or bundle (every bit
            // or member), a bus bit D[3] or a range D[0:3].
            std::vector<int> resolve(const std::string &name) const
            {
                if (int i = pin_index(name); i >= 0)
                    return {i};
                if (auto it = groups_.find(name); it != groups_.end())
                    return it->second;
                const std::size_t open = name.find('[');
                if (open != std::string::npos && name.back() == ']')
                {
                    const std::string base = name.substr(0, open);
                    const std::string range = name.substr(open + 1, name.size() - open - 2);
                    const std::size_t colon = range.find(':');
                    int a = 0, b = 0;
                    const auto parse = [](std::string_view s, int &out)
                    { return std::from_chars(s.data(), s.data() + s.size(), out).ec == std::errc{}; };
                    if (colon == std::string::npos ? parse(range, a) && parse(range, b)
                                                   : parse(std::string_view(range).substr(0, colon), a) &&
                                                         parse(std::string_view(range).substr(colon + 1), b))
                    {
                        std::vector<int> out;
                        const int step = a <= b ? 1 : -1;
                        for (int bit = a;; bit += step)
                        {
                            const int i = pin_index(std::format("{}[{}]", base, bit));
                            if (i < 0)
                                return {};
                            out.push_back(i);
                            if (bit == b)
                                break;
                        }
                        return out;
                    }
                }
                return {};
            }

            void apply_pin_attribute(int index, const Attribute &a)
            {
                LibertyPinData &pin = cell_.build.pins[index];
                const std::string &v = a.values[0];
                const double cap = library_->data.capacitance_unit;
                const double time = library_->data.time_unit;
                auto optional = [&](std::optional<double> &field, double scale)
                {
                    if (auto n = number(v, a.line, a.name))
                        field = *n * scale;
                };
                auto range = [&](std::optional<double> &lo, std::optional<double> &hi)
                {
                    if (a.values.size() != 2)
                        return error(bad_value_id, a.line, std::format("{} takes two numbers", a.name));
                    auto x = number(a.values[0], a.line, a.name), y = number(a.values[1], a.line, a.name);
                    if (x && y)
                        lo = *x * cap, hi = *y * cap;
                };
                const std::string_view n = a.name;
                if (n == "direction")
                {
                    if (auto d = liberty_pin_direction_from_string(upper(trim(v))))
                        pin.direction = *d;
                    else
                        error(bad_value_id, a.line, std::format("direction '{}' isn't input, output, inout or internal", v));
                }
                else if (n == "capacitance" || n == "rise_capacitance" || n == "fall_capacitance")
                {
                    if (auto x = number(v, a.line, n))
                    {
                        double &field = n == "capacitance" ? pin.capacitance : n == "rise_capacitance" ? pin.rise_capacitance : pin.fall_capacitance;
                        field = *x * cap;
                        if (n != "capacitance")
                            (n == "rise_capacitance" ? rise_set_ : fall_set_) = true;
                    }
                }
                else if (n == "rise_capacitance_range")
                    range(pin.rise_capacitance_min, pin.rise_capacitance_max);
                else if (n == "fall_capacitance_range")
                    range(pin.fall_capacitance_min, pin.fall_capacitance_max);
                else if (n == "max_capacitance")
                    optional(pin.max_capacitance, cap);
                else if (n == "min_capacitance")
                    optional(pin.min_capacitance, cap);
                else if (n == "max_transition")
                    optional(pin.max_transition, time);
                else if (n == "min_transition")
                    optional(pin.min_transition, time);
                else if (n == "max_fanout")
                    optional(pin.max_fanout, 1);
                else if (n == "min_fanout")
                    optional(pin.min_fanout, 1);
                else if (n == "fanout_load")
                    optional(pin.fanout_load, 1);
                else if (n == "min_pulse_width_high")
                    optional(pin.min_pulse_width_high, time);
                else if (n == "min_pulse_width_low")
                    optional(pin.min_pulse_width_low, time);
                else if (n == "min_period")
                    optional(pin.min_period, time);
                else if (n == "function" || n == "three_state" || n == "state_function" || n == "power_down_function")
                {
                    std::string LibertyPinData::*field = n == "function"         ? &LibertyPinData::function
                                                            : n == "three_state"    ? &LibertyPinData::three_state
                                                            : n == "state_function" ? &LibertyPinData::state_function
                                                                                    : &LibertyPinData::power_down_function;
                    pin.*field = trim(v);
                    expressions_.push_back(ExpressionField{index, field, n, a.line});
                }
                else if (n == "internal_node")
                    pin.internal_node = trim(v);
                else if (n.starts_with("clock_gate_") && n.ends_with("_pin"))
                {
                    static const std::map<std::string, LibertyClockGateRole, std::less<>> roles{
                        {"clock_gate_clock_pin", LibertyClockGateRole::CLOCK},
                        {"clock_gate_enable_pin", LibertyClockGateRole::ENABLE},
                        {"clock_gate_test_pin", LibertyClockGateRole::TEST},
                        {"clock_gate_obs_pin", LibertyClockGateRole::OBSERVE},
                        {"clock_gate_out_pin", LibertyClockGateRole::OUTPUT},
                    };
                    auto role = roles.find(n);
                    if (role == roles.end())
                        unsupported("pin", n);
                    else if (auto b = boolean(v, a.line, n); b && *b)
                        pin.clock_gate_role = role->second;
                }
                else if (n == "clock")
                {
                    if (auto b = boolean(v, a.line, n))
                        pin.is_clock = *b;
                }
                else if (n == "driver_waveform" || n == "driver_waveform_rise" || n == "driver_waveform_fall")
                {
                    if (skip_ccs())
                        return;
                    std::string LibertyPinData::*field = n == "driver_waveform"        ? &LibertyPinData::driver_waveform
                                                            : n == "driver_waveform_rise" ? &LibertyPinData::driver_waveform_rise
                                                                                          : &LibertyPinData::driver_waveform_fall;
                    pin.*field = trim(v);
                    waveform_uses_.push_back(WaveformUse{trim(v), std::format("cell {} pin {}", cell_.build.data.name, pin.name), a.line});
                }
                else if (n == "related_power_pin" || n == "related_ground_pin")
                {
                    (n == "related_power_pin" ? pin.related_power_pin : pin.related_ground_pin) = trim(v);
                    cell_.rail_uses.push_back(CellSpec::RailUse{index, -1, std::string(n), trim(v), a.line});
                }
                else if (n == "related_bias_pin")
                {
                    pin.related_bias_pins.clear();
                    for (std::string &bias : split_names(v))
                    {
                        cell_.rail_uses.push_back(CellSpec::RailUse{index, -1, "related_bias_pin", bias, a.line});
                        pin.related_bias_pins.push_back(std::move(bias));
                    }
                }
                else if (n == "input_signal_level" || n == "output_signal_level")
                {
                    (n == "input_signal_level" ? pin.input_signal_level : pin.output_signal_level) = trim(v);
                    voltage_uses_.push_back(VoltageUse{trim(v), std::format("cell {} pin {}'s {}", cell_.build.data.name, pin.name, n), a.line});
                }
                else if (n == "input_signal_level_high" || n == "input_signal_level_low" || n == "output_signal_level_high" ||
                         n == "output_signal_level_low")
                    optional(n == "input_signal_level_high"  ? pin.input_signal_level_high
                             : n == "input_signal_level_low" ? pin.input_signal_level_low
                             : n == "output_signal_level_high" ? pin.output_signal_level_high
                                                               : pin.output_signal_level_low,
                             library_->data.voltage_unit);
                else if (n == "level_shifter_data_pin" || n == "level_shifter_enable_pin" || n == "isolation_cell_data_pin" ||
                         n == "isolation_cell_enable_pin" || n == "clock_isolation_cell_clock_pin" || n == "switch_pin" || n == "always_on")
                {
                    if (auto b = boolean(v, a.line, n))
                        (n == "level_shifter_data_pin"      ? pin.level_shifter_data_pin
                         : n == "level_shifter_enable_pin"  ? pin.level_shifter_enable_pin
                         : n == "isolation_cell_data_pin"   ? pin.isolation_cell_data_pin
                         : n == "isolation_cell_enable_pin" ? pin.isolation_cell_enable_pin
                         : n == "switch_pin"                ? pin.switch_pin
                         : n == "always_on"                 ? pin.always_on
                                                            : pin.clock_isolation_cell_clock_pin) = *b;
                }
                else if (n == "isolation_enable_condition" || n == "switch_function" || n == "pg_function")
                {
                    std::string LibertyPinData::*field = n == "isolation_enable_condition" ? &LibertyPinData::isolation_enable_condition
                                                            : n == "switch_function"          ? &LibertyPinData::switch_function
                                                                                              : &LibertyPinData::pg_function;
                    pin.*field = trim(v);
                    expressions_.push_back(ExpressionField{index, field, n, a.line});
                }
                else if (n == "retention_pin")
                {
                    if (a.values.size() != 2)
                        return error(bad_value_id, a.line, "retention_pin takes a pin class and a disable value");
                    const std::string cls = trim(a.values[0]), value = trim(a.values[1]);
                    auto c = liberty_retention_pin_class_from_string(upper(cls));
                    if (!c || *c == LibertyRetentionPinClass::NONE)
                        return error(bad_value_id, a.line, std::format("retention_pin class '{}' isn't save, restore or save_restore", cls));
                    if (value != "0" && value != "1")
                        return error(bad_value_id, a.line, std::format("retention_pin disable value '{}' isn't 0 or 1", value));
                    pin.retention_pin_class = *c;
                    pin.retention_disable_value = value == "1" ? 1 : 0;
                }
                else
                    unsupported("pin", n);
            }

            // Applies a pin group's attributes to each pin it names, with
            // the library's default capacitance where none is given.
            void apply_pins(const std::vector<int> &pins, const PinSpec &spec)
            {
                std::vector<LibertyTableData> tables;
                for (const TableSpec &table : spec.tables)
                    if (auto made = make_table(table))
                        tables.push_back(std::move(*made));
                std::vector<StageBuild> stages;
                for (const StageSpec &stage : spec.stages)
                    if (auto made = make_stage(stage, false))
                    {
                        if (!made->data.name.empty())
                            ccb_names_.insert(made->data.name);
                        stages.push_back(std::move(*made));
                    }
                CellBuild &build = cell_.build;
                if (build.pin_stages.size() < build.pins.size())
                    build.pin_stages.resize(build.pins.size());
                const LibertyLibraryData &lib = library_->data;
                for (const HyperbolicSpec &h : spec.hyperbolic)
                {
                    if (!h.coefficients[0] || !h.coefficients[1] || !h.coefficients[2])
                    {
                        error(bad_value_id, h.line, std::format("hyperbolic_noise_{} needs height_coefficient, area_coefficient and width_coefficient", h.region));
                        continue;
                    }
                    const std::vector<double> si{*h.coefficients[0] * lib.voltage_unit, *h.coefficients[1] * lib.voltage_unit * lib.time_unit,
                                                 *h.coefficients[2] * lib.time_unit};
                    for (int i : pins)
                    {
                        LibertyPinData &pin = build.pins[i];
                        (h.region == "high"         ? pin.hyperbolic_noise_high
                         : h.region == "low"        ? pin.hyperbolic_noise_low
                         : h.region == "above_high" ? pin.hyperbolic_noise_above_high
                                                    : pin.hyperbolic_noise_below_low) = si;
                    }
                }
                for (int i : pins)
                {
                    rise_set_ = fall_set_ = false;
                    for (const Attribute &a : spec.attributes)
                        apply_pin_attribute(i, a);
                    if (rise_set_ || fall_set_)
                        explicit_rise_fall_.insert(i);
                    if (build.pin_tables.size() < build.pins.size())
                        build.pin_tables.resize(build.pins.size());
                    build.pin_tables[i].insert(build.pin_tables[i].end(), tables.begin(), tables.end());
                    if (build.pin_stages.size() < build.pins.size())
                        build.pin_stages.resize(build.pins.size());
                    for (const StageBuild &stage : stages)
                    {
                        // The reference puts a pin's first stage on an input
                        // and its last stage on an output (inout for either).
                        using SK = LibertyCcsnStageKind;
                        using D = LibertyPinDirection;
                        const D d = build.pins[i].direction;
                        const SK k = stage.data.kind;
                        if (((k == SK::FIRST_STAGE || k == SK::INPUT_CCB) && d == D::OUTPUT) ||
                            ((k == SK::LAST_STAGE || k == SK::OUTPUT_CCB) && d == D::INPUT))
                            error(bad_value_id, stage.line,
                                  std::format("{} can't be on {} pin {}", stage_group_name(k), le::to_string(d), build.pins[i].name));
                        build.pin_stages[i].push_back(stage);
                    }
                }
            }

            void finish_cell()
            {
                pin_names_.clear();
                ccb_names_.clear();
                groups_.clear();
                explicit_rise_fall_.clear();
                expressions_.clear();
                reported_.clear();
                CellBuild &build = cell_.build;

                // Buses and bundles: their bits or members, then their own
                // attributes, then those of the pin groups inside them.
                for (BusSpec &bus : cell_.buses)
                {
                    LibertyPinGroupData group{};
                    group.name = bus.name;
                    group.kind = bus.kind;
                    group.bus_type = bus.bus_type;
                    std::vector<int> bits;
                    if (bus.kind == LibertyPinGroupKind::BUS)
                    {
                        auto type = cell_.types.find(bus.bus_type);
                        if (type == cell_.types.end())
                        {
                            error(bad_value_id, bus.line, std::format("bus {} has unknown bus_type '{}'", bus.name, bus.bus_type));
                            continue;
                        }
                        group.bit_from = type->second.from;
                        group.bit_to = type->second.to;
                        const int step = group.bit_from <= group.bit_to ? 1 : -1;
                        for (int bit = group.bit_from;; bit += step)
                        {
                            const int i = add_pin(std::format("{}[{}]", bus.name, bit), bus.line);
                            build.pins[i].bus = bus.name;
                            build.pins[i].bit = bit;
                            bits.push_back(i);
                            if (bit == group.bit_to)
                                break;
                        }
                    }
                    else
                        for (const std::string &member : bus.members)
                        {
                            const int i = add_pin(member, bus.line);
                            build.pins[i].bus = bus.name;
                            bits.push_back(i);
                        }
                    for (int i : bits)
                        group.members.push_back(build.pins[i].name);
                    groups_[bus.name] = bits;
                    apply_pins(bits, bus.own);
                    for (const Attribute &a : bus.own.attributes)
                        if (a.name == "direction")
                            if (auto d = liberty_pin_direction_from_string(upper(trim(a.values[0]))))
                                group.direction = *d;
                    for (PinSpec &pin : bus.pins)
                        for (const std::string &name : pin.names)
                        {
                            std::vector<int> pins = resolve(name);
                            if (pins.empty() && bus.kind == LibertyPinGroupKind::BUNDLE)
                                pins = {add_pin(name, pin.line)};
                            if (pins.empty())
                                error(unknown_pin_id, pin.line, std::format("pin {} isn't a bit of bus {}", name, bus.name));
                            apply_pins(pins, pin);
                        }
                    build.pin_groups.push_back(std::move(group));
                }
                for (PinSpec &pin : cell_.pins)
                    for (const std::string &name : pin.names)
                    {
                        std::vector<int> pins = resolve(name);
                        if (pins.empty())
                            pins = {add_pin(name, pin.line)};
                        apply_pins(pins, pin);
                    }

                // Capacitance defaults: the library's per direction, and
                // rise and fall from capacitance when not given.
                const LibertyLibraryData &lib = library_->data;
                for (std::size_t i = 0; i < build.pins.size(); ++i)
                {
                    LibertyPinData &pin = build.pins[i];
                    const bool given = has_attribute(static_cast<int>(i), "capacitance");
                    if (!given)
                    {
                        const std::optional<double> &fallback = pin.direction == LibertyPinDirection::INPUT ? pending_.input_pin_cap
                                                                : pin.direction == LibertyPinDirection::OUTPUT ? pending_.output_pin_cap
                                                                                                               : pending_.inout_pin_cap;
                        if (fallback)
                            pin.capacitance = *fallback * lib.capacitance_unit;
                    }
                    if (!explicit_rise_fall_.contains(static_cast<int>(i)))
                        pin.rise_capacitance = pin.fall_capacitance = pin.capacitance;
                    else
                    {
                        if (!has_attribute(static_cast<int>(i), "rise_capacitance"))
                            pin.rise_capacitance = pin.capacitance;
                        if (!has_attribute(static_cast<int>(i), "fall_capacitance"))
                            pin.fall_capacitance = pin.capacitance;
                    }
                }

                // Sequentials, then every expression, now the names are known.
                build_sequentials();
                check_pin_expressions();
                finish_modes();
                finish_generated_clocks();
                auto check_whens = [&](const PinSpec &spec)
                {
                    for (const TableSpec &table : spec.tables)
                        expression(table.when, table.line, "when", -1, 0, false);
                    for (const StageSpec &stage : spec.stages)
                        for (const Attribute &a : stage.attributes)
                            if (a.name == "when")
                                expression(trim(a.values[0]), a.line, "when", -1, 0, false);
                };
                for (const BusSpec &bus : cell_.buses)
                {
                    check_whens(bus.own);
                    for (const PinSpec &pin : bus.pins)
                        check_whens(pin);
                }
                for (const PinSpec &pin : cell_.pins)
                    check_whens(pin);

                // Timing groups: one arc per related pin and pin.
                auto add_timings = [&](const std::vector<int> &to_pins, const std::vector<TimingSpec> &timings)
                {
                    for (const TimingSpec &timing : timings)
                        for (int to : to_pins)
                            add_arcs(to, timing);
                };
                for (BusSpec &bus : cell_.buses)
                {
                    if (auto it = groups_.find(bus.name); it != groups_.end())
                        add_timings(it->second, bus.own.timings);
                    for (PinSpec &pin : bus.pins)
                        for (const std::string &name : pin.names)
                            add_timings(resolve(name), pin.timings);
                }
                for (PinSpec &pin : cell_.pins)
                    for (const std::string &name : pin.names)
                        add_timings(resolve(name), pin.timings);
                infer_senses();
                resolve_rails();

                library_->cells.push_back(std::move(cell_.build));
                derate_lines_.push_back(std::move(cell_.derate_lines));
            }

            // ---- rails ----

            // Checks the pg_pin names pins and pg_pins give, and each pin's
            // pg_pin expressions, then picks every pin's power and ground
            // rail: its related_power_pin/related_ground_pin, else the
            // cell's only primary_power/primary_ground pg_pin.
            void resolve_rails()
            {
                CellBuild &build = cell_.build;
                auto pg_index = [&](std::string_view name)
                {
                    for (std::size_t i = 0; i < build.pg_pins.size(); ++i)
                        if (build.pg_pins[i].name == name)
                            return static_cast<int>(i);
                    return -1;
                };
                auto is_well = [](LibertyPgType t)
                {
                    using T = LibertyPgType;
                    return t == T::PWELL || t == T::NWELL || t == T::DEEPPWELL || t == T::DEEPNWELL;
                };
                for (const CellSpec::RailUse &use : cell_.rail_uses)
                {
                    const std::string owner = use.pin >= 0 ? std::format("pin {}", build.pins[use.pin].name)
                                                           : std::format("pg_pin {}", build.pg_pins[use.pg].name);
                    const int pg = pg_index(use.name);
                    if (pg < 0)
                        error(unknown_name_id, use.line,
                              std::format("{}'s {} {} isn't a pg_pin of cell {}", owner, use.attribute, use.name, build.data.name));
                    else if (use.attribute == "related_bias_pin" && !is_well(build.pg_pins[pg].pg_type))
                        error(bad_value_id, use.line,
                              std::format("{}'s related_bias_pin {} isn't a pwell, nwell, deeppwell or deepnwell pg_pin", owner, use.name));
                }
                for (const CellSpec::PgExpression &e : cell_.pg_expressions)
                {
                    const LibertyPgPinData &pg = build.pg_pins[e.pg];
                    expression(e.attribute == "pg_function" ? pg.pg_function : pg.switch_function, e.line, e.attribute, -1, 0,
                               e.attribute == "pg_function");
                }
                auto only = [&](LibertyPgType type)
                {
                    int found = -1;
                    for (std::size_t i = 0; i < build.pg_pins.size(); ++i)
                        if (build.pg_pins[i].pg_type == type)
                        {
                            if (found >= 0)
                                return -1;
                            found = static_cast<int>(i);
                        }
                    return found;
                };
                const int power = only(LibertyPgType::PRIMARY_POWER), ground = only(LibertyPgType::PRIMARY_GROUND);
                build.pin_power_pg.assign(build.pins.size(), -1);
                build.pin_ground_pg.assign(build.pins.size(), -1);
                for (std::size_t i = 0; i < build.pins.size(); ++i)
                {
                    const LibertyPinData &pin = build.pins[i];
                    build.pin_power_pg[i] = pin.related_power_pin.empty() ? power : pg_index(pin.related_power_pin);
                    build.pin_ground_pg[i] = pin.related_ground_pin.empty() ? ground : pg_index(pin.related_ground_pin);
                }
            }

            // ---- expressions and sequentials ----

            // Parses an expression of the cell and checks its names. On a bus
            // bit or bank bit (`bit` >= 0), a name of a bus, bundle or bank
            // `width` wide means its member `bit`. The result names only
            // pins, state variables and internal nodes (and pg pins if `pg`).
            std::optional<Function> expression(const std::string &text, int line, std::string_view what, int bit,
                                               std::size_t width, bool pg, bool *renamed = nullptr)
            {
                if (text.empty())
                    return std::nullopt;
                auto parsed = Function::parse(text);
                if (!parsed)
                {
                    if (reported_.insert(std::format("{}:{}", line, text)).second)
                        error(parsed.error().id, line, std::format("{}: {}", what, parsed.error().text));
                    return std::nullopt;
                }
                Function f = std::move(*parsed);
                if (bit >= 0)
                {
                    bool changed = false;
                    f = f.rename(
                        [&](const std::string &name)
                        {
                            auto it = vectors_.find(name);
                            if (it == vectors_.end() || it->second.size() != width)
                                return name;
                            changed = true;
                            return it->second[bit];
                        });
                    if (renamed)
                        *renamed = changed;
                }
                bool ok = true;
                for (const std::string &name : f.variables())
                {
                    if (scalars_.contains(name) || (pg && pg_names_.contains(name)))
                        continue;
                    ok = false;
                    if (!reported_.insert(std::format("{}:{}", line, name)).second)
                        continue;
                    if (auto it = vectors_.find(name); it != vectors_.end())
                        error(unknown_name_id, line,
                              std::format("{} \"{}\" names {}, {} bits wide, where one bit is meant", what, text, name, it->second.size()));
                    else
                        error(unknown_name_id, line,
                              std::format("{} \"{}\" names {}, which isn't a pin, state variable or internal node of cell {}", what, text,
                                          name, cell_.build.data.name));
                }
                if (!ok)
                    return std::nullopt;
                return f;
            }

            // The text to store: as written, or canonical when renamed per bit.
            static std::string stored(const std::string &text, const std::optional<Function> &f, bool renamed)
            {
                return renamed && f ? f->to_string() : text;
            }

            void build_sequentials()
            {
                CellBuild &build = cell_.build;
                scalars_.clear();
                vectors_.clear();
                pg_names_.clear();
                for (const LibertyPinData &pin : build.pins)
                    scalars_.insert(pin.name);
                for (const auto &[name, members] : groups_)
                    for (int i : members)
                        vectors_[name].push_back(build.pins[i].name);
                for (const LibertyPgPinData &pg : build.pg_pins)
                    pg_names_.insert(pg.name);

                // First every state variable and internal node, so that any
                // expression may name any of them.
                struct Pending
                {
                    const SequentialSpec *spec;
                    int bits;
                };
                std::vector<Pending> pending;
                for (const SequentialSpec &spec : cell_.sequentials)
                {
                    const bool bank = spec.kind == LibertySequentialKind::FF_BANK || spec.kind == LibertySequentialKind::LATCH_BANK;
                    if (spec.kind == LibertySequentialKind::STATETABLE)
                    {
                        if (spec.args.size() != 2)
                        {
                            error(bad_sequential_id, spec.line, "statetable takes its input nodes and its internal nodes");
                            continue;
                        }
                        for (std::string &node : split_names(spec.args[1]))
                            scalars_.insert(std::move(node));
                        pending.push_back({&spec, 1});
                        continue;
                    }
                    const std::string_view group = sequential_group(spec.kind);
                    if (spec.args.size() != (bank ? 3u : 2u) || spec.args[0].empty())
                    {
                        error(bad_sequential_id, spec.line,
                              bank ? std::format("{} takes two state variables and a width", group)
                                   : std::format("{} takes two state variables", group));
                        continue;
                    }
                    int bits = 1;
                    if (bank)
                    {
                        const Value value{spec.args[2], false};
                        const auto n = value.number();
                        if (!n || *n < 1 || *n != static_cast<int>(*n))
                        {
                            error(bad_sequential_id, spec.line, std::format("{} width '{}' isn't a positive integer", group, spec.args[2]));
                            continue;
                        }
                        bits = static_cast<int>(*n);
                    }
                    for (std::size_t v = 0; v < 2; ++v)
                    {
                        const std::string &variable = spec.args[v];
                        if (variable.empty())
                            continue;
                        if (!bank)
                        {
                            scalars_.insert(variable);
                            continue;
                        }
                        std::vector<std::string> members;
                        for (int k = 0; k < bits; ++k)
                        {
                            members.push_back(std::format("{}[{}]", variable, k));
                            scalars_.insert(members.back());
                        }
                        vectors_[variable] = std::move(members);
                    }
                    pending.push_back({&spec, bits});
                }

                for (const Pending &p : pending)
                {
                    if (p.spec->kind == LibertySequentialKind::STATETABLE)
                        add_statetable(*p.spec);
                    else
                        for (int k = 0; k < p.bits; ++k)
                            add_sequential(*p.spec, p.bits > 1 || p.spec->args.size() == 3 ? k : -1, p.bits);
                }

                // The cell's register class: its first ff or latch decides;
                // a statetable alone makes it STATETABLE.
                using R = LibertyRegisterClass;
                build.data.register_class = R::NONE;
                for (const LibertySequentialData &seq : build.sequentials)
                {
                    using K = LibertySequentialKind;
                    if (seq.kind == K::STATETABLE)
                    {
                        build.data.register_class = R::STATETABLE;
                        continue;
                    }
                    build.data.register_class = seq.kind == K::FF_BANK      ? R::FLIP_FLOP_BANK
                                                : seq.kind == K::LATCH_BANK ? R::LATCH_BANK
                                                : seq.kind == K::LATCH      ? R::LATCH
                                                : seq.clocked_on_also.empty() ? R::FLIP_FLOP
                                                                              : R::MASTER_SLAVE;
                    break;
                }
            }

            static std::string_view sequential_group(LibertySequentialKind kind)
            {
                switch (kind)
                {
                case LibertySequentialKind::FF: return "ff";
                case LibertySequentialKind::LATCH: return "latch";
                case LibertySequentialKind::FF_BANK: return "ff_bank";
                case LibertySequentialKind::LATCH_BANK: return "latch_bank";
                default: return "statetable";
                }
            }

            // One ff or latch, or bit `bit` of a bank `bits` wide.
            void add_sequential(const SequentialSpec &spec, int bit, int bits)
            {
                using K = LibertySequentialKind;
                const bool ff = spec.kind == K::FF || spec.kind == K::FF_BANK;
                const std::string_view group = sequential_group(spec.kind);
                LibertySequentialData data{};
                data.kind = spec.kind;
                data.bit = bit;
                data.bits = bits;
                auto variable = [&](const std::string &name) { return bit < 0 || name.empty() ? name : std::format("{}[{}]", name, bit); };
                data.variable_1 = variable(spec.args[0]);
                data.variable_2 = variable(spec.args[1]);
                data.name = data.variable_1;
                if (bit >= 0)
                    data.bank = spec.args[0];
                static const std::map<std::string, std::string LibertySequentialData::*, std::less<>> ff_fields{
                    {"clocked_on", &LibertySequentialData::clocked_on},
                    {"clocked_on_also", &LibertySequentialData::clocked_on_also},
                    {"next_state", &LibertySequentialData::next_state},
                    {"clear", &LibertySequentialData::clear},
                    {"preset", &LibertySequentialData::preset},
                };
                static const std::map<std::string, std::string LibertySequentialData::*, std::less<>> latch_fields{
                    {"enable", &LibertySequentialData::enable},
                    {"enable_also", &LibertySequentialData::enable_also},
                    {"data_in", &LibertySequentialData::data_in},
                    {"clear", &LibertySequentialData::clear},
                    {"preset", &LibertySequentialData::preset},
                };
                const auto &fields = ff ? ff_fields : latch_fields;
                for (const Attribute &a : spec.attributes)
                {
                    const std::string v = trim(a.values[0]);
                    if (auto it = fields.find(a.name); it != fields.end())
                    {
                        bool renamed = false;
                        auto f = expression(v, a.line, a.name, bit, static_cast<std::size_t>(bits), false, &renamed);
                        data.*(it->second) = stored(v, f, renamed);
                    }
                    else if (a.name == "clear_preset_var1" || a.name == "clear_preset_var2")
                    {
                        const std::string value = upper(v);
                        if (value.size() != 1 || std::string_view("LHNTX").find(value[0]) == std::string_view::npos)
                        {
                            if (bit <= 0)
                                error(bad_sequential_id, a.line, std::format("{} '{}' isn't L, H, N, T or X", a.name, v));
                        }
                        else
                            (a.name == "clear_preset_var1" ? data.clear_preset_var1 : data.clear_preset_var2) = value;
                    }
                    else if (bit <= 0)
                        unsupported(group, a.name);
                }
                if (bit <= 0)
                {
                    if (ff && (data.clocked_on.empty() || data.next_state.empty()))
                        error(bad_sequential_id, spec.line, std::format("{} ({}) needs clocked_on and next_state", group, spec.args[0]));
                    if (!ff && data.enable.empty() && data.clear.empty() && data.preset.empty())
                        error(bad_sequential_id, spec.line, std::format("{} ({}) needs enable, clear or preset", group, spec.args[0]));
                }
                mark_roles(data);
                cell_.build.sequentials.push_back(std::move(data));
            }

            void add_statetable(const SequentialSpec &spec)
            {
                LibertySequentialData data{};
                data.kind = LibertySequentialKind::STATETABLE;
                data.bit = -1;
                data.bits = 1;
                data.input_nodes = split_names(spec.args[0]);
                data.internal_nodes = split_names(spec.args[1]);
                if (data.internal_nodes.empty())
                    return error(bad_sequential_id, spec.line, "statetable has no internal nodes");
                data.name = data.internal_nodes[0];
                for (const std::string &node : data.input_nodes)
                    if (!scalars_.contains(node))
                        error(unknown_name_id, spec.line, std::format("statetable input node {} isn't a pin or internal node of cell {}", node,
                                                                      cell_.build.data.name));
                for (const Attribute &a : spec.attributes)
                {
                    if (a.name != "table")
                    {
                        unsupported("statetable", a.name);
                        continue;
                    }
                    // Rows are separated by commas; each is inputs : current : next.
                    std::string row;
                    auto finish_row = [&]
                    {
                        std::string text;
                        for (std::string &word : split_words(row))
                            text += (text.empty() ? "" : " ") + word;
                        row.clear();
                        if (text.empty())
                            return;
                        std::vector<std::size_t> counts;
                        std::size_t count = 0;
                        for (std::string &word : split_words(text))
                            if (word == ":")
                                counts.push_back(count), count = 0;
                            else
                                ++count;
                        counts.push_back(count);
                        if (counts.size() != 3 || counts[0] != data.input_nodes.size() || counts[1] != data.internal_nodes.size() ||
                            counts[2] != data.internal_nodes.size())
                            error(bad_sequential_id, a.line,
                                  std::format("statetable row \"{}\" needs {} input values : {} current values : {} next values", text,
                                              data.input_nodes.size(), data.internal_nodes.size(), data.internal_nodes.size()));
                        data.table.push_back(std::move(text));
                    };
                    for (char c : a.values[0])
                        if (c == ',')
                            finish_row();
                        else if (c == ':')
                            row += " : ";
                        else
                            row += c;
                    finish_row();
                }
                if (data.table.empty())
                    error(bad_sequential_id, spec.line, "statetable has no table");
                cell_.build.sequentials.push_back(std::move(data));
            }

            static std::vector<std::string> split_words(std::string_view text)
            {
                std::vector<std::string> out;
                std::string current;
                for (char c : text)
                    if (std::isspace(static_cast<unsigned char>(c)))
                    {
                        if (!current.empty())
                            out.push_back(std::move(current)), current.clear();
                    }
                    else
                        current += c;
                if (!current.empty())
                    out.push_back(std::move(current));
                return out;
            }

            // Marks the pins a register's expressions read.
            void mark_roles(const LibertySequentialData &data)
            {
                auto mark = [&](const std::string &text, bool LibertyPinData::*role)
                {
                    if (text.empty())
                        return;
                    auto f = Function::parse(text);
                    if (!f)
                        return;
                    for (const std::string &name : f->variables())
                        if (int i = pin_index(name); i >= 0)
                            cell_.build.pins[i].*role = true;
                };
                mark(data.clocked_on, &LibertyPinData::register_clock);
                mark(data.clocked_on_also, &LibertyPinData::register_clock);
                mark(data.enable, &LibertyPinData::register_clock);
                mark(data.enable_also, &LibertyPinData::register_clock);
                mark(data.next_state, &LibertyPinData::register_data);
                mark(data.data_in, &LibertyPinData::register_data);
                mark(data.clear, &LibertyPinData::register_clear);
                mark(data.preset, &LibertyPinData::register_preset);
            }

            // Checks each pin's expressions, renames bus and bank names per
            // bit, and records which state variable an output shows.
            void check_pin_expressions()
            {
                CellBuild &build = cell_.build;
                for (const ExpressionField &e : expressions_)
                {
                    LibertyPinData &pin = build.pins[e.pin];
                    int bit = -1;
                    std::size_t width = 0;
                    if (!pin.bus.empty())
                        if (auto it = groups_.find(pin.bus); it != groups_.end())
                        {
                            width = it->second.size();
                            bit = static_cast<int>(std::find(it->second.begin(), it->second.end(), e.pin) - it->second.begin());
                        }
                    std::string &text = pin.*(e.field);
                    bool renamed = false;
                    const bool pg = e.field == &LibertyPinData::power_down_function || e.field == &LibertyPinData::pg_function;
                    auto f = expression(text, e.line, e.name, bit, width, pg, &renamed);
                    text = stored(text, f, renamed);
                    if (e.field != &LibertyPinData::function || !f)
                        continue;
                    const Function::Node &root = f->nodes()[f->root()];
                    const bool inverted = root.op == Function::Op::not_;
                    const Function::Node &leaf = inverted ? f->nodes()[root.a] : root;
                    if (leaf.op != Function::Op::var)
                        continue;
                    const std::string &name = f->variables()[leaf.a];
                    if (pin_index(name) < 0)
                    {
                        pin.state_variable = name;
                        pin.state_inverted = inverted;
                    }
                }
            }

            void finish_modes()
            {
                for (ModeSpec &mode : cell_.modes)
                {
                    for (std::size_t i = 0; i < mode.data.whens.size(); ++i)
                        expression(mode.data.whens[i], mode.lines[i], "when", -1, 0, false);
                    cell_.build.modes.push_back(std::move(mode.data));
                }
            }

            void finish_generated_clocks()
            {
                const std::string &cell = cell_.build.data.name;
                std::set<std::string> taken;
                for (const GeneratedClockSpec &spec : cell_.generated_clocks)
                {
                    LibertyGeneratedClockData data{.name = spec.name};
                    const auto wrong = [&](int line, const std::string &why) { error(bad_value_id, line, std::format("generated_clock {} of cell {} {}", spec.name, cell, why)); };
                    if (spec.name.empty())
                        wrong(spec.line, "needs a name");
                    else if (!taken.insert(spec.name).second)
                        wrong(spec.line, "is there twice");
                    for (const Attribute &a : spec.attributes)
                    {
                        // Lists come as one string or as several values.
                        std::string all;
                        for (const std::string &value : a.values)
                            all += (all.empty() ? "" : ", ") + value;
                        if (a.name == "clock_pin" || a.name == "master_pin")
                        {
                            std::vector<std::string> pins;
                            const std::vector<std::string> names = split_names(a.values[0]);
                            if (names.empty())
                                wrong(a.line, std::format("has an empty {}", a.name));
                            for (const std::string &name : names)
                            {
                                const std::vector<int> found = resolve(name);
                                if (found.empty())
                                    error(unknown_pin_id, a.line, std::format("{} {} of generated_clock {} isn't a pin of cell {}", a.name, name, spec.name, cell));
                                for (const int pin : found)
                                    pins.push_back(cell_.build.pins[static_cast<std::size_t>(pin)].name);
                            }
                            if (a.name == "clock_pin")
                                data.clock_pins = std::move(pins);
                            else if (pins.size() > 1)
                                wrong(a.line, "has several master pins");
                            else if (!pins.empty())
                                data.master_pin = pins.front();
                        }
                        else if (a.name == "divided_by" || a.name == "multiplied_by")
                        {
                            if (const auto n = number(a.values[0], a.line, a.name))
                            {
                                if (*n < 1 || *n > 1e6 || *n != std::floor(*n))
                                    wrong(a.line, std::format("has {} {}, which isn't a whole number from 1", a.name, a.values[0]));
                                else
                                    (a.name == "divided_by" ? data.divided_by : data.multiplied_by) = static_cast<int>(*n);
                            }
                        }
                        else if (a.name == "invert")
                        {
                            if (const auto b = boolean(a.values[0], a.line, a.name))
                                data.invert = *b;
                        }
                        else if (a.name == "duty_cycle")
                        {
                            if (const auto n = number(a.values[0], a.line, a.name))
                            {
                                if (!(*n > 0 && *n < 100))
                                    wrong(a.line, "has a duty_cycle that isn't between 0 and 100");
                                else
                                    data.duty_cycle = *n;
                            }
                        }
                        else if (a.name == "edges")
                        {
                            if (const auto edges = numbers(all, a.line, a.name))
                            {
                                bool good = edges->size() >= 3 && edges->size() % 2 == 1 && edges->front() >= 1 && edges->back() <= 1e6;
                                for (std::size_t i = 0; i < edges->size(); ++i)
                                    good = good && (*edges)[i] == std::floor((*edges)[i]) && (i == 0 || (*edges)[i] >= (*edges)[i - 1]);
                                if (!good)
                                    wrong(a.line, "needs an odd number of edges, 3 or more, whole numbers from 1 that don't go down");
                                else
                                    data.edges.assign(edges->begin(), edges->end());
                            }
                        }
                        else if (a.name == "shifts")
                        {
                            if (const auto shifts = numbers(all, a.line, a.name))
                                for (const double shift : *shifts)
                                    data.shifts.push_back(shift * library_->data.time_unit);
                        }
                        else
                            unsupported("generated_clock", a.name);
                    }
                    const auto given = [&](std::string_view name) { return std::ranges::find(spec.attributes, name, &Attribute::name) != spec.attributes.end(); };
                    if (!given("clock_pin") || !given("master_pin"))
                        wrong(spec.line, "needs a clock_pin and a master_pin");
                    if (given("divided_by") + given("multiplied_by") + given("edges") > 1)
                        wrong(spec.line, "has more than one of divided_by, multiplied_by and edges");
                    if (given("duty_cycle") && !given("multiplied_by"))
                        wrong(spec.line, "has a duty_cycle without multiplied_by");
                    if (given("shifts") && data.shifts.size() != data.edges.size())
                        wrong(spec.line, "needs a shift for each of its edges");
                    cell_.build.generated_clocks.push_back(std::move(data));
                }
            }

            // Gives the cell a mode that a timing group names, where no
            // mode_definition has it: without a condition.
            void define_mode(const std::string &group, const std::string &value)
            {
                std::vector<LibertyModeData> &modes = cell_.build.modes;
                auto mode = std::ranges::find(modes, group, &LibertyModeData::name);
                if (mode == modes.end())
                {
                    mode = modes.insert(modes.end(), LibertyModeData{});
                    mode->name = group;
                }
                if (std::ranges::find(mode->values, value) != mode->values.end())
                    return;
                mode->values.push_back(value);
                mode->whens.emplace_back();
                mode->sdf_conds.emplace_back();
            }

            // timing_sense, when the library leaves it out of a
            // combinational arc, from the pin's function.
            void infer_senses()
            {
                using T = LibertyTimingType;
                CellBuild &build = cell_.build;
                for (ArcBuild &arc : build.arcs)
                {
                    const T type = arc.data.timing_type;
                    if (arc.data.timing_sense != LibertyTimingSense::NONE || arc.from_pin < 0 ||
                        (type != T::COMBINATIONAL && type != T::COMBINATIONAL_RISE && type != T::COMBINATIONAL_FALL))
                        continue;
                    const LibertyTimingSense sense = arc_sense(build.sequentials, build.pins[arc.to_pin], build.pins[arc.from_pin].name, arc.data.when);
                    if (sense == LibertyTimingSense::NONE)
                        continue;
                    arc.data.timing_sense = sense;
                    arc.data.timing_sense_inferred = true;
                }
            }

            bool has_attribute(int pin, std::string_view name) const
            {
                auto names_pin = [&](const PinSpec &spec)
                {
                    for (const Attribute &a : spec.attributes)
                        if (a.name == name)
                            for (const std::string &n : spec.names)
                                for (int i : resolve(n))
                                    if (i == pin)
                                        return true;
                    return false;
                };
                for (const PinSpec &spec : cell_.pins)
                    if (names_pin(spec))
                        return true;
                for (const BusSpec &bus : cell_.buses)
                {
                    if (cell_.build.pins[pin].bus == bus.name)
                        for (const Attribute &a : bus.own.attributes)
                            if (a.name == name)
                                return true;
                    for (const PinSpec &spec : bus.pins)
                        if (names_pin(spec))
                            return true;
                }
                return false;
            }

            void add_arcs(int to, const TimingSpec &timing)
            {
                ArcBuild base;
                base.to_pin = to;
                base.data.timing_type = LibertyTimingType::COMBINATIONAL;
                base.data.timing_sense = LibertyTimingSense::NONE;
                std::vector<int> related;
                bool has_related = false;
                for (const Attribute &a : timing.attributes)
                {
                    const std::string &v = a.values[0];
                    if (a.name == "related_pin" || a.name == "related_bus_pins")
                    {
                        has_related = true;
                        for (const std::string &name : split_names(v))
                        {
                            std::vector<int> pins = resolve(name);
                            if (pins.empty())
                                error(unknown_pin_id, a.line, std::format("related pin {} isn't a pin of cell {}", name, cell_.build.data.name));
                            related.insert(related.end(), pins.begin(), pins.end());
                        }
                    }
                    else if (a.name == "related_output_pin")
                    {
                        std::vector<int> pins = resolve(trim(v));
                        if (pins.size() != 1)
                            error(unknown_pin_id, a.line, std::format("related_output_pin {} isn't a pin of cell {}", v, cell_.build.data.name));
                        else
                            base.related_output_pin = pins[0];
                    }
                    else if (a.name == "timing_type")
                    {
                        if (auto t = liberty_timing_type_from_string(upper(trim(v))))
                            base.data.timing_type = *t;
                        else
                            error(bad_value_id, a.line, std::format("timing_type '{}' isn't a known one", v));
                    }
                    else if (a.name == "timing_sense")
                    {
                        if (auto s = liberty_timing_sense_from_string(upper(trim(v))); s && *s != LibertyTimingSense::NONE)
                            base.data.timing_sense = *s;
                        else
                            error(bad_value_id, a.line, std::format("timing_sense '{}' isn't positive_unate, negative_unate or non_unate", v));
                    }
                    else if (a.name == "when")
                    {
                        base.data.when = trim(v);
                        expression(base.data.when, a.line, "when", -1, 0, false);
                    }
                    else if (a.name == "sdf_cond")
                        base.data.sdf_cond = trim(v);
                    else if (a.name == "ocv_arc_depth")
                    {
                        if (auto n = number(v, a.line, a.name))
                            base.data.ocv_arc_depth = *n;
                    }
                    else if (a.name.starts_with("steady_state_resistance_"))
                    {
                        const std::string_view region = std::string_view(a.name).substr(std::string_view("steady_state_resistance_").size());
                        std::optional<double> *field = region == "high"         ? &base.data.steady_state_resistance_high
                                                       : region == "low"        ? &base.data.steady_state_resistance_low
                                                       : region == "above_high" ? &base.data.steady_state_resistance_above_high
                                                       : region == "below_low"  ? &base.data.steady_state_resistance_below_low
                                                                                : nullptr;
                        if (!field)
                            unsupported("timing", a.name);
                        else if (!skip_noise())
                            if (auto n = number(v, a.line, a.name))
                                *field = *n * library_->data.resistance_unit;
                    }
                    else if (a.name == "tied_off")
                    {
                        if (auto b = boolean(v, a.line, a.name))
                            base.data.tied_off = *b;
                    }
                    else if (a.name == "active_input_ccb" || a.name == "active_output_ccb" || a.name == "propagating_ccb")
                    {
                        if (skip_noise())
                            continue;
                        std::vector<std::string> &list = a.name == "active_input_ccb"    ? base.data.active_input_ccbs
                                                         : a.name == "active_output_ccb" ? base.data.active_output_ccbs
                                                                                         : base.data.propagating_ccbs;
                        for (const std::string &value : a.values)
                            for (std::string &name : split_names(value))
                            {
                                if (!ccb_names_.contains(name))
                                    error(unknown_name_id, a.line,
                                          std::format("{} {} isn't an input_ccb or output_ccb of cell {}", a.name, name, cell_.build.data.name));
                                list.push_back(std::move(name));
                            }
                    }
                    else if (a.name == "mode")
                    {
                        const std::string group = trim(v), value = a.values.size() == 2 ? trim(a.values[1]) : std::string();
                        if (group.empty() || value.empty())
                            error(bad_value_id, a.line, "mode needs the name of a mode_definition and of one of its values");
                        else if (!base.data.mode_name.empty() && (base.data.mode_name != group || base.data.mode_value != value))
                            error(bad_value_id, a.line, std::format("the timing group has two modes, {} {} and {} {}", base.data.mode_name, base.data.mode_value, group, value));
                        else
                        {
                            base.data.mode_name = group;
                            base.data.mode_value = value;
                            define_mode(group, value);
                        }
                    }
                    else
                        unsupported("timing", a.name);
                }
                for (const StageSpec &stage : timing.stages)
                    if (auto made = make_stage(stage, true))
                        base.stages.push_back(std::move(*made));
                for (std::size_t i = 0; i < timing.tables.size(); ++i)
                    for (std::size_t j = 0; j < i; ++j)
                    {
                        const TableSpec &a = timing.tables[i], &b = timing.tables[j];
                        if (a.statistic != LibertyTableStatistic::NOMINAL && a.kind == b.kind && a.statistic == b.statistic &&
                            a.sigma_type == b.sigma_type)
                            error(bad_table_id, a.line, std::format("the timing group has two {} {} tables with sigma_type {}",
                                                                    le::to_string(a.statistic), le::to_string(a.kind), le::to_string(a.sigma_type)));
                    }
                for (const TableSpec &spec : timing.tables)
                    if (auto table = !spec.vectors.empty() || spec.kind == LibertyTableKind::OUTPUT_CURRENT_RISE ||
                                             spec.kind == LibertyTableKind::OUTPUT_CURRENT_FALL
                                         ? make_ccs_table(spec)
                                         : make_table(spec))
                        base.tables.push_back(std::move(*table));
                if (base.data.tied_off)
                {
                    // A tied-off output holds only its I-V curves and
                    // steady-state resistance, for the level it's tied to.
                    using K = LibertyTableKind;
                    const std::string &function = cell_.build.pins[to].function;
                    for (const LibertyTableData &t : base.tables)
                    {
                        const bool wrong_level = (t.kind == K::STEADY_STATE_CURRENT_HIGH && function == "0") ||
                                                 (t.kind == K::STEADY_STATE_CURRENT_LOW && function == "1");
                        const bool not_iv = t.kind != K::STEADY_STATE_CURRENT_HIGH && t.kind != K::STEADY_STATE_CURRENT_LOW &&
                                            t.kind != K::STEADY_STATE_CURRENT_TRISTATE;
                        if (wrong_level)
                            error(bad_value_id, timing.line,
                                  std::format("tied_off pin {} (function {}) can't have {}", cell_.build.pins[to].name, function, group_name(t.kind)));
                        else if (not_iv && is_noise(t.kind))
                            error(bad_value_id, timing.line,
                                  std::format("tied_off pin {} can't have noise immunity or propagation ({})", cell_.build.pins[to].name,
                                              group_name(t.kind)));
                    }
                }
                if (!has_related)
                {
                    // No related pin: min_pulse_width, minimum_period, tied_off.
                    cell_.build.arcs.push_back(std::move(base));
                    return;
                }
                for (int from : related)
                {
                    ArcBuild arc = base;
                    arc.from_pin = from;
                    cell_.build.arcs.push_back(std::move(arc));
                }
            }

            std::optional<LibertyTableData> make_table(const TableSpec &spec)
            {
                if (spec.polynomial)
                {
                    // Polynomial models (orders, coefs) aren't modelled.
                    unsupported("polynomial", group_name(spec.kind));
                    return std::nullopt;
                }
                LibertyTableData table{};
                table.kind = spec.kind;
                table.template_name = spec.template_name;
                const LibertyLibraryData &lib = library_->data;
                std::array<std::vector<double>, 3> index;
                std::size_t dims = 0;
                if (spec.template_name != "scalar")
                {
                    auto it = templates_.find(spec.template_name);
                    if (it == templates_.end())
                    {
                        error(unknown_template_id, spec.line, std::format("table template {} isn't defined", spec.template_name));
                        return std::nullopt;
                    }
                    const Template &t = it->second;
                    if (!t.unsupported_variable.empty())
                    {
                        error(unknown_template_id, spec.line,
                              std::format("table template {} has variable {}, which isn't supported", spec.template_name, t.unsupported_variable));
                        return std::nullopt;
                    }
                    if (t.variables[3] != LibertyTableVariable::NONE)
                    {
                        error(unknown_template_id, spec.line,
                              std::format("table template {} has four variables; only vector tables take four", spec.template_name));
                        return std::nullopt;
                    }
                    for (int i = 0; i < 3; ++i)
                    {
                        if (t.variables[i] == LibertyTableVariable::NONE)
                            break;
                        dims = i + 1;
                        index[i] = t.index[i];
                        if (spec.index[i])
                        {
                            auto n = numbers(*spec.index[i], spec.line, std::format("index_{}", i + 1));
                            if (!n)
                                return std::nullopt;
                            index[i] = std::move(*n);
                        }
                    }
                    table.variable_1 = t.variables[0];
                    table.variable_2 = t.variables[1];
                    table.variable_3 = t.variables[2];
                }
                std::vector<double> values;
                for (const std::string &row : spec.values)
                {
                    std::vector<double> numbers_in_row;
                    if (!parse_numbers(row, numbers_in_row))
                    {
                        error(bad_table_id, spec.line, std::format("values: '{}' isn't a list of numbers", row));
                        return std::nullopt;
                    }
                    values.insert(values.end(), numbers_in_row.begin(), numbers_in_row.end());
                }
                std::size_t expected = 1;
                const std::array<LibertyTableVariable, 3> variables{table.variable_1, table.variable_2, table.variable_3};
                for (std::size_t i = 0; i < dims; ++i)
                {
                    if (index[i].empty())
                    {
                        error(bad_table_id, spec.line, std::format("index_{} is missing", i + 1));
                        return std::nullopt;
                    }
                    for (std::size_t j = 1; j < index[i].size(); ++j)
                        if (!(index[i][j] > index[i][j - 1]))
                        {
                            error(bad_table_id, spec.line, std::format("index_{} isn't strictly increasing", i + 1));
                            return std::nullopt;
                        }
                    expected *= index[i].size();
                    const AxisUnit unit = axis_unit(variables[i]);
                    const double scale = unit == AxisUnit::time          ? lib.time_unit
                                         : unit == AxisUnit::capacitance ? lib.capacitance_unit
                                         : unit == AxisUnit::voltage     ? lib.voltage_unit
                                         : unit == AxisUnit::distance    ? lib.distance_unit
                                                                         : 1.0;
                    for (double &x : index[i])
                        x *= scale;
                }
                if (values.size() != expected)
                {
                    error(bad_table_id, spec.line,
                          std::format("{} has {} values; its indexes need {}", spec.template_name, values.size(), expected));
                    return std::nullopt;
                }
                const double scale = value_scale(spec.kind, lib);
                for (double &v : values)
                    v *= scale;
                table.name = spec.name;
                table.when = spec.when;
                table.statistic = spec.statistic;
                table.sigma_type = spec.sigma_type;
                table.rf_type = spec.rf_type.value_or(LibertyOcvRfType::RISE_AND_FALL);
                table.derate_type = spec.derate_type.value_or(LibertyOcvDerateType::EARLY);
                table.path_type = spec.path_type.value_or(LibertyOcvPathType::CLOCK_AND_DATA);
                table.index_1 = arrays_.get(std::move(index[0]));
                table.index_2 = arrays_.get(std::move(index[1]));
                table.index_3 = arrays_.get(std::move(index[2]));
                table.values = arrays_.get(std::move(values));
                return table;
            }

            // A CCS output current table: one vector per point of its
            // (input transition, load) grid, packed into reference_times,
            // vector_offsets, times and currents. A grid point no vector
            // gives has an empty vector.
            // A vector table (CCS output current, CCSN output voltage and
            // propagated noise): one vector per point of its grid (the
            // template's variables other than time; one to three of them),
            // packed into reference_times, vector_offsets, times and currents
            // or voltages. A grid point no vector gives has an empty vector.
            std::optional<LibertyTableData> make_ccs_table(const TableSpec &spec)
            {
                using K = LibertyTableKind;
                const bool current = spec.kind == K::OUTPUT_CURRENT_RISE || spec.kind == K::OUTPUT_CURRENT_FALL;
                const std::string what = group_name(spec.kind);
                if (spec.vectors.empty())
                {
                    error(bad_table_id, spec.line, std::format("{} has no vectors", what));
                    return std::nullopt;
                }
                const std::string &template_name = spec.vectors[0].template_name;
                auto it = templates_.find(template_name);
                if (it == templates_.end())
                {
                    error(unknown_template_id, spec.vectors[0].line, std::format("table template {} isn't defined", template_name));
                    return std::nullopt;
                }
                const Template &t = it->second;
                if (!t.unsupported_variable.empty())
                {
                    error(unknown_template_id, spec.vectors[0].line,
                          std::format("table template {} has variable {}, which isn't supported", template_name, t.unsupported_variable));
                    return std::nullopt;
                }
                // The template's time axis holds each vector's times; the
                // others make the grid.
                int time_axis = -1;
                std::vector<int> grid_axes;
                for (int i = 0; i < 4; ++i)
                {
                    if (t.variables[i] == LibertyTableVariable::NONE)
                        break;
                    if (t.variables[i] == LibertyTableVariable::TIME && time_axis < 0)
                        time_axis = i;
                    else
                        grid_axes.push_back(i);
                }
                if (time_axis < 0 || grid_axes.empty() || grid_axes.size() > 3)
                {
                    error(unknown_template_id, spec.vectors[0].line,
                          std::format("table template {} needs a time variable and one to three others for vectors", template_name));
                    return std::nullopt;
                }
                const std::size_t dims = grid_axes.size();
                const LibertyLibraryData &lib = library_->data;
                auto scale = [&](int axis)
                {
                    switch (axis_unit(t.variables[axis]))
                    {
                    case AxisUnit::time: return lib.time_unit;
                    case AxisUnit::capacitance: return lib.capacitance_unit;
                    case AxisUnit::voltage: return lib.voltage_unit;
                    case AxisUnit::distance: return lib.distance_unit;
                    case AxisUnit::none: break;
                    }
                    return 1.0;
                };
                struct Point
                {
                    std::array<double, 3> at{};
                    const VectorSpec *vector = nullptr;
                    const std::vector<double> *times = nullptr;
                };
                std::vector<Point> points;
                std::array<std::vector<double>, 3> grid;
                for (const VectorSpec &v : spec.vectors)
                {
                    if (v.template_name != template_name)
                    {
                        error(bad_table_id, v.line, std::format("{}'s vectors use templates {} and {}; they must share one", what, template_name, v.template_name));
                        return std::nullopt;
                    }
                    auto index = [&](int axis) -> const std::vector<double> * { return v.index[axis] ? &*v.index[axis] : &t.index[axis]; };
                    Point point{{}, &v, index(time_axis)};
                    for (std::size_t g = 0; g < dims; ++g)
                    {
                        const std::vector<double> *values = index(grid_axes[g]);
                        if (values->size() != 1)
                        {
                            error(bad_table_id, v.line, std::format("vector index_{} must hold one value, not {}", grid_axes[g] + 1, values->size()));
                            return std::nullopt;
                        }
                        point.at[g] = (*values)[0];
                        grid[g].push_back((*values)[0]);
                    }
                    if (current && !v.reference_time)
                    {
                        error(bad_table_id, v.line, "vector has no reference_time");
                        return std::nullopt;
                    }
                    const std::vector<double> &times = *point.times;
                    if (times.empty())
                    {
                        error(bad_table_id, v.line, std::format("vector index_{} (time) is missing", time_axis + 1));
                        return std::nullopt;
                    }
                    for (std::size_t j = 1; j < times.size(); ++j)
                        if (!(times[j] > times[j - 1]))
                        {
                            error(bad_table_id, v.line, std::format("vector index_{} (time) isn't strictly increasing", time_axis + 1));
                            return std::nullopt;
                        }
                    if (!v.values || v.values->size() != times.size())
                    {
                        error(bad_table_id, v.line,
                              std::format("vector has {} values; its times need {}", v.values ? v.values->size() : 0, times.size()));
                        return std::nullopt;
                    }
                    points.push_back(point);
                }
                std::array<std::size_t, 3> n{1, 1, 1};
                for (std::size_t g = 0; g < dims; ++g)
                {
                    std::ranges::sort(grid[g]);
                    grid[g].erase(std::unique(grid[g].begin(), grid[g].end()), grid[g].end());
                    n[g] = grid[g].size();
                }
                const std::size_t count = n[0] * n[1] * n[2];
                std::vector<const Point *> at(count, nullptr);
                bool any_reference = false;
                for (const Point &p : points)
                {
                    std::size_t point = 0;
                    for (std::size_t g = 0; g < 3; ++g)
                    {
                        const std::size_t i = g < dims ? std::ranges::lower_bound(grid[g], p.at[g]) - grid[g].begin() : 0;
                        point = point * n[g] + i;
                    }
                    if (at[point])
                    {
                        error(bad_table_id, p.vector->line, std::format("{} has two vectors at the same grid point", what));
                        return std::nullopt;
                    }
                    at[point] = &p;
                    any_reference = any_reference || p.vector->reference_time.has_value();
                }
                const double value_scale = current ? lib.current_unit : lib.voltage_unit;
                std::vector<double> reference_times(count, 0.0), times, values;
                std::vector<unsigned int> offsets;
                offsets.reserve(count + 1);
                for (const Point *p : at)
                {
                    offsets.push_back(static_cast<unsigned int>(times.size()));
                    if (!p)
                        continue;
                    reference_times[offsets.size() - 1] = p->vector->reference_time.value_or(0.0) * lib.time_unit;
                    for (double x : *p->times)
                        times.push_back(x * lib.time_unit);
                    for (double x : *p->vector->values)
                        values.push_back(x * value_scale);
                }
                offsets.push_back(static_cast<unsigned int>(times.size()));
                LibertyTableData table{};
                table.kind = spec.kind;
                table.template_name = template_name;
                // The grid's variables, then TIME where there is room.
                std::array<LibertyTableVariable, 3> variables{LibertyTableVariable::NONE, LibertyTableVariable::NONE,
                                                              LibertyTableVariable::NONE};
                for (std::size_t g = 0; g < dims; ++g)
                    variables[g] = t.variables[grid_axes[g]];
                if (dims < 3)
                    variables[dims] = LibertyTableVariable::TIME;
                table.variable_1 = variables[0];
                table.variable_2 = variables[1];
                table.variable_3 = variables[2];
                for (std::size_t g = 0; g < dims; ++g)
                    for (double &x : grid[g])
                        x *= scale(grid_axes[g]);
                table.index_1 = arrays_.get(std::move(grid[0]));
                table.index_2 = arrays_.get(std::move(grid[1]));
                table.index_3 = arrays_.get(std::move(grid[2]));
                if (current || any_reference)
                    table.reference_times = arrays_.get(std::move(reference_times));
                table.vector_offsets = SharedArray<unsigned int>(offsets);
                table.times = SharedArray<double>(times);
                (current ? table.currents : table.voltages) = SharedArray<double>(values);
                return table;
            }

            static std::string_view stage_group_name(LibertyCcsnStageKind kind)
            {
                switch (kind)
                {
                case LibertyCcsnStageKind::FIRST_STAGE: return "ccsn_first_stage";
                case LibertyCcsnStageKind::LAST_STAGE: return "ccsn_last_stage";
                case LibertyCcsnStageKind::INPUT_CCB: return "input_ccb";
                case LibertyCcsnStageKind::OUTPUT_CCB: return "output_ccb";
                }
                return "";
            }

            // A CCS noise stage: its attributes, checked, and its tables.
            // `check_when`: whether every pin of the cell is known yet, to
            // check its when (a pin's stages are checked later).
            std::optional<StageBuild> make_stage(const StageSpec &spec, bool check_when)
            {
                StageBuild stage;
                stage.line = spec.line;
                LibertyCcsnStageData &data = stage.data;
                data.kind = spec.kind;
                data.name = spec.name;
                data.is_needed = true;
                const std::string_view group = stage_group_name(spec.kind);
                if ((spec.kind == LibertyCcsnStageKind::INPUT_CCB || spec.kind == LibertyCcsnStageKind::OUTPUT_CCB) && spec.name.empty())
                    error(bad_value_id, spec.line, std::format("{} needs a name", group));
                bool inverting_given = false;
                const double cap = library_->data.capacitance_unit;
                for (const Attribute &a : spec.attributes)
                {
                    const std::string &v = a.values[0];
                    if (a.name == "is_needed" || a.name == "is_inverting" || a.name == "is_pass_gate")
                    {
                        if (auto b = boolean(v, a.line, a.name))
                        {
                            (a.name == "is_needed" ? data.is_needed : a.name == "is_inverting" ? data.is_inverting : data.is_pass_gate) = *b;
                            inverting_given = inverting_given || a.name == "is_inverting";
                        }
                    }
                    else if (a.name == "stage_type")
                    {
                        if (auto t = liberty_ccsn_stage_type_from_string(upper(trim(v))); t && *t != LibertyCcsnStageType::NONE)
                            data.stage_type = *t;
                        else
                            error(bad_value_id, a.line, std::format("stage_type '{}' isn't pull_up, pull_down or both", trim(v)));
                    }
                    else if (a.name == "miller_cap_rise" || a.name == "miller_cap_fall")
                    {
                        if (auto n = number(v, a.line, a.name))
                            (a.name == "miller_cap_rise" ? data.miller_cap_rise : data.miller_cap_fall) = *n * cap;
                    }
                    else if (a.name == "related_ccb_node")
                        data.related_ccb_node = trim(v);
                    else if (a.name == "when")
                    {
                        data.when = trim(v);
                        if (check_when)
                            expression(data.when, a.line, "when", -1, 0, false);
                    }
                    else if (a.name == "mode")
                    {
                        data.mode_name = trim(a.values[0]);
                        if (a.values.size() > 1)
                            data.mode_value = trim(a.values[1]);
                    }
                    else if (a.name == "input_signal_level" || a.name == "output_signal_level")
                        data.signal_level = trim(v);
                    else
                        unsupported(group, a.name);
                }
                if (data.is_needed && !inverting_given)
                    error(bad_value_id, spec.line, std::format("{} needs is_inverting when is_needed is true", group));
                for (const TableSpec &t : spec.tables)
                    if (auto table = t.kind == LibertyTableKind::DC_CURRENT ? make_table(t) : make_ccs_table(t))
                        stage.tables.push_back(std::move(*table));
                return stage;
            }

            // At the end of an ocv_derate group: its tables, checked; a
            // group of the same name in the same place is replaced.
            void finish_ocv_derate(std::vector<OcvDerateBuild> &groups)
            {
                const OcvDerateSpec &spec = derate_;
                OcvDerateBuild group;
                group.data.name = spec.name;
                group.line = spec.line;
                if (spec.tables.empty())
                    return error(bad_value_id, spec.line, std::format("ocv_derate {} has no ocv_derate_factors", spec.name));
                for (const TableSpec &t : spec.tables)
                {
                    if (!t.rf_type || !t.derate_type || !t.path_type)
                    {
                        error(bad_value_id, t.line, std::format("ocv_derate_factors needs rf_type, derate_type and path_type"));
                        continue;
                    }
                    auto table = make_table(t);
                    if (!table)
                        continue;
                    using V = LibertyTableVariable;
                    const std::array<V, 3> v{table->variable_1, table->variable_2, table->variable_3};
                    const bool axes_ok = (v[0] == V::NONE || v[0] == V::PATH_DEPTH || v[0] == V::PATH_DISTANCE) &&
                                         (v[1] == V::NONE || ((v[1] == V::PATH_DEPTH || v[1] == V::PATH_DISTANCE) && v[1] != v[0])) && v[2] == V::NONE;
                    if (!axes_ok)
                    {
                        error(unknown_template_id, t.line,
                              std::format("ocv_derate_factors template {} must be indexed by path_depth, path_distance or both", t.template_name));
                        continue;
                    }
                    group.tables.push_back(std::move(*table));
                }
                std::erase_if(groups, [&](const OcvDerateBuild &g) { return g.data.name == spec.name; });
                groups.push_back(std::move(group));
            }

            // Every ocv_derate group a cell or the library names must exist;
            // a distance group's tables are indexed by path_distance alone.
            void check_ocv_names(const LibraryBuild &library)
            {
                auto find = [](const std::vector<OcvDerateBuild> &groups, const std::string &name) -> const OcvDerateBuild *
                {
                    for (const OcvDerateBuild &g : groups)
                        if (g.data.name == name)
                            return &g;
                    return nullptr;
                };
                std::set<const OcvDerateBuild *> distance_checked;
                auto check_distance = [&](const OcvDerateBuild &g)
                {
                    if (!distance_checked.insert(&g).second)
                        return;
                    for (const LibertyTableData &t : g.tables)
                        if (t.variable_1 == LibertyTableVariable::PATH_DEPTH || t.variable_2 != LibertyTableVariable::NONE)
                        {
                            error(unknown_template_id, g.line,
                                  std::format("ocv_derate {} is a distance group, so its tables must be indexed by path_distance alone", g.data.name));
                            return;
                        }
                };
                const LibertyLibraryData &lib = library.data;
                if (!lib.default_ocv_derate_group.empty() && !find(library.ocv_derates, lib.default_ocv_derate_group))
                    error(unknown_name_id, default_derate_line_,
                          std::format("default_ocv_derate_group {} isn't an ocv_derate group of the library", lib.default_ocv_derate_group));
                if (!lib.default_ocv_derate_distance_group.empty())
                {
                    if (const OcvDerateBuild *g = find(library.ocv_derates, lib.default_ocv_derate_distance_group))
                        check_distance(*g);
                    else
                        error(unknown_name_id, default_distance_line_,
                              std::format("default_ocv_derate_distance_group {} isn't an ocv_derate group of the library",
                                          lib.default_ocv_derate_distance_group));
                }
                for (std::size_t c = 0; c < library.cells.size(); ++c)
                {
                    const CellBuild &cell = library.cells[c];
                    for (const auto &[attribute, line] : derate_lines_[c])
                    {
                        const bool distance = attribute == "ocv_derate_distance_group";
                        const std::string &name = distance ? cell.data.ocv_derate_distance_group : cell.data.ocv_derate_group;
                        const OcvDerateBuild *g = find(cell.ocv_derates, name);
                        if (!g)
                            g = find(library.ocv_derates, name);
                        if (!g)
                            error(unknown_name_id, line,
                                  std::format("cell {}'s {} {} isn't an ocv_derate group of the cell or the library", cell.data.name, attribute, name));
                        else if (distance)
                            check_distance(*g);
                    }
                }
            }

            // At the end of a normalized_driver_waveform group.
            void finish_driver_waveform()
            {
                for (const LibertyTableData &existing : library_->driver_waveforms)
                    if (existing.name == waveform_.name)
                    {
                        error(bad_table_id, waveform_.line,
                              waveform_.name.empty() ? std::string("the library has two default normalized_driver_waveforms")
                                                     : std::format("the library has two normalized_driver_waveforms named {}", waveform_.name));
                        return;
                    }
                if (auto table = make_table(waveform_))
                    library_->driver_waveforms.push_back(std::move(*table));
            }

            // At a library's end: scales what waited for the units and
            // records what wasn't modelled.
            void finish_library(LibraryBuild &library)
            {
                check_ocv_names(library);
                for (const WaveformUse &use : waveform_uses_)
                    if (std::ranges::none_of(library.driver_waveforms, [&](const LibertyTableData &w) { return w.name == use.name; }))
                        error(unknown_name_id, use.line, std::format("{} names driver waveform {}, which the library doesn't define", use.where, use.name));
                if (skipped_ccs_)
                    library.data.skipped.push_back("ccs");
                if (skipped_noise_)
                    library.data.skipped.push_back("noise");
                if (skipped_lvf_)
                    library.data.skipped.push_back("lvf");
                LibertyLibraryData &data = library.data;
                data.nom_voltage *= data.voltage_unit;
                for (LibertyVoltageData &v : library.voltages)
                    v.voltage *= data.voltage_unit;
                auto voltage = [&](const std::string &name) -> const LibertyVoltageData *
                {
                    auto it = std::ranges::find(library.voltages, name, &LibertyVoltageData::name);
                    return it == library.voltages.end() ? nullptr : &*it;
                };
                for (const VoltageUse &use : voltage_uses_)
                    if (!voltage(use.name))
                        error(unknown_name_id, use.line, std::format("{} {} isn't in the library's voltage_map", use.where, use.name));
                for (CellBuild &cell : library.cells)
                    for (LibertyPgPinData &pg : cell.pg_pins)
                        if (const LibertyVoltageData *v = voltage(pg.voltage_name))
                            pg.voltage = v->voltage;
                if (pending_.max_transition)
                    data.default_max_transition = *pending_.max_transition * data.time_unit;
                if (pending_.max_capacitance)
                    data.default_max_capacitance = *pending_.max_capacitance * data.capacitance_unit;
                if (pending_.input_pin_cap)
                    data.default_input_pin_cap = *pending_.input_pin_cap * data.capacitance_unit;
                if (pending_.output_pin_cap)
                    data.default_output_pin_cap = *pending_.output_pin_cap * data.capacitance_unit;
                if (pending_.inout_pin_cap)
                    data.default_inout_pin_cap = *pending_.inout_pin_cap * data.capacitance_unit;
                for (LibertyOperatingConditionsData &oc : library.operating_conditions)
                    oc.voltage *= data.voltage_unit;
                for (auto &[name, count] : unsupported_)
                {
                    data.unsupported_attributes.push_back(name);
                    data.unsupported_counts.push_back(count);
                }
            }

        private:
            // A voltage_map name a pg_pin or pin gives, checked when the
            // library ends.
            struct VoltageUse
            {
                std::string name;
                std::string where;
                int line = 0;
            };
            std::vector<VoltageUse> voltage_uses_;

            struct WaveformUse
            {
                std::string name;
                std::string where;
                int line = 0;
            };

            struct PendingDefaults
            {
                std::optional<double> max_transition, max_capacitance, input_pin_cap, output_pin_cap, inout_pin_cap;
                void clear() { *this = PendingDefaults{}; }
            };

            BuildResult &result_;
            BuildOptions options_;
            std::string_view file_;
            std::vector<Ctx> stack_;
            LibraryBuild *library_ = nullptr;
            std::map<std::string, Template, std::less<>> templates_;
            std::string template_name_;
            std::map<std::string, BusType, std::less<>> bus_types_;
            std::string type_name_;
            bool in_cell_type_ = false;
            std::map<std::string, int> unsupported_;
            PendingDefaults pending_;
            CellSpec cell_;
            PinSpec *pin_ = nullptr;
            TimingSpec *timing_ = nullptr;
            TableSpec *table_ = nullptr;
            TableSpec waveform_;
            StageSpec *stage_ = nullptr;
            HyperbolicSpec *hyperbolic_ = nullptr;
            bool skipped_noise_ = false;
            bool skipped_lvf_ = false;
            std::set<std::string, std::less<>> ccb_names_; // while finishing a cell
            OcvDerateSpec derate_;
            std::vector<std::map<std::string, int>> derate_lines_; // by cell
            int default_derate_line_ = 0, default_distance_line_ = 0;
            std::vector<WaveformUse> waveform_uses_;
            std::size_t receiver_first_ = 0;
            std::string receiver_when_;
            bool skipped_ccs_ = false;
            ArrayPool arrays_;
            // While finishing a cell:
            std::unordered_map<std::string, int> pin_names_;
            std::unordered_map<std::string, std::vector<int>> groups_;
            std::set<int> explicit_rise_fall_;
            bool rise_set_ = false, fall_set_ = false;
            std::vector<ExpressionField> expressions_;
            std::set<std::string> reported_; // errors already given, by line
            std::set<std::string, std::less<>> scalars_; // pins, state variables, internal nodes
            std::map<std::string, std::vector<std::string>, std::less<>> vectors_; // buses, bundles, banks
            std::set<std::string, std::less<>> pg_names_;
        };
    }

    LibertyTimingSense arc_timing_sense(const CellBuild &cell, const ArcBuild &arc)
    {
        if (arc.from_pin < 0 || arc.to_pin < 0)
            return LibertyTimingSense::NONE;
        return arc_sense(cell.sequentials, cell.pins[arc.to_pin], cell.pins[arc.from_pin].name, arc.data.when);
    }

    LibertyTimingSense timing_sense(Unateness unateness)
    {
        switch (unateness)
        {
        case Unateness::positive: return LibertyTimingSense::POSITIVE_UNATE;
        case Unateness::negative: return LibertyTimingSense::NEGATIVE_UNATE;
        case Unateness::non_unate: return LibertyTimingSense::NON_UNATE;
        case Unateness::independent: break;
        }
        return LibertyTimingSense::NONE;
    }

    BuildResult build_text(std::string_view text, std::string_view file, const BuildOptions &options)
    {
        BuildResult result;
        Builder builder(result);
        builder.set_file(file);
        builder.set_options(options);
        ParseResult parsed = parse_text(text, file, builder, options.parse);
        result.errors.insert(result.errors.begin(), parsed.errors.begin(), parsed.errors.end());
        for (LibraryBuild &library : result.libraries)
            library.data.sha256 = parsed.sha256;
        return result;
    }

    Result<BuildResult> build_file(const std::string &path, const BuildOptions &options)
    {
        BuildResult result;
        Builder builder(result);
        builder.set_file(path);
        builder.set_options(options);
        Result<ParseResult> parsed = parse_file(path, builder, options.parse);
        if (!parsed)
            return std::unexpected(parsed.error());
        result.errors.insert(result.errors.begin(), parsed->errors.begin(), parsed->errors.end());
        for (LibraryBuild &library : result.libraries)
            library.data.sha256 = parsed->sha256;
        return result;
    }

    std::vector<Result<BuildResult>> build_files(const std::vector<std::string> &paths, const BuildOptions &options)
    {
        std::vector<Result<BuildResult>> results(paths.size(), fail("LIB-003", "not built"));
        oneapi::tbb::parallel_for(oneapi::tbb::blocked_range<std::size_t>(0, paths.size(), 1),
                                  [&](const oneapi::tbb::blocked_range<std::size_t> &range)
                                  {
                                      for (std::size_t i = range.begin(); i < range.end(); ++i)
                                          results[i] = build_file(paths[i], options);
                                  });
        return results;
    }
}
