TEMPLATE = """
#pragma once
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace {{schema.namespace}}
{
    /**
        @brief One name/value row of an object's schema-derived property
        table (see each generated to_properties() function). An unset
        optional field's row is NONE: it reads as empty, not as 0.
    */
    struct PropertyValue
    {
        enum class Type
        {
            STRING,
            INT,
            DOUBLE,
            NONE,
            BOOL,
        };

        // What a value measures - DBU (a length in database units) or
        // DBU2 (an area in database units squared) marks a raw INT dbu
        // value from get_field(), so a consumer working in microns
        // (-filter, chained property paths) can convert it; TIME through
        // FREQUENCY mark a DOUBLE in SI units, shown and compared in the
        // session's UserUnits. NONE for everything else.
        enum class Unit
        {
            NONE,
            DBU,
            DBU2,
            TIME,
            CAPACITANCE,
            RESISTANCE,
            VOLTAGE,
            CURRENT,
            POWER,
            FREQUENCY,
        };

        std::string name;
        Type type;
        std::string string_value;
        int64_t int_value = 0;
        double double_value = 0.0;
        Unit unit = Unit::NONE;

        /// @brief A string; `unit` tags a Tcl list of numbers in that unit.
        static PropertyValue make_string(std::string name, std::string value, Unit unit = Unit::NONE)
        {
            return PropertyValue{.name = std::move(name), .type = Type::STRING, .string_value = std::move(value), .unit = unit};
        }

        static PropertyValue make_int(std::string name, int64_t value, Unit unit = Unit::NONE)
        {
            return PropertyValue{.name = std::move(name), .type = Type::INT, .int_value = value, .unit = unit};
        }

        static PropertyValue make_double(std::string name, double value, Unit unit = Unit::NONE)
        {
            return PropertyValue{.name = std::move(name), .type = Type::DOUBLE, .double_value = value, .unit = unit};
        }

        /// @brief A bool, read back as int_value 1 or 0.
        static PropertyValue make_bool(std::string name, bool value)
        {
            return PropertyValue{.name = std::move(name), .type = Type::BOOL, .int_value = value};
        }

        /// @brief No value: an unset optional field.
        static PropertyValue make_none(std::string name)
        {
            return PropertyValue{.name = std::move(name), .type = Type::NONE};
        }

        /// @brief Whether there is a value (the field isn't an unset optional).
        bool has_value() const { return type != Type::NONE; }
    };

    /// @brief A bool as Tcl and every property table show it.
    inline std::string bool_text(bool value) { return value ? "true" : "false"; }

    /// @brief `value` as text: a double in the shortest form that reads
    /// back exactly, a bool as true or false.
    inline std::string format_property_text(const PropertyValue &value)
    {
        switch (value.type)
        {
        case PropertyValue::Type::STRING:
            return value.string_value;
        case PropertyValue::Type::INT:
            return std::to_string(value.int_value);
        case PropertyValue::Type::DOUBLE:
            return std::format("{}", value.double_value);
        case PropertyValue::Type::BOOL:
            return bool_text(value.int_value != 0);
        case PropertyValue::Type::NONE:
            return {};
        }
        return {};
    }

    /**
        @brief A session's units for physical quantities: how many SI units
        (seconds, farads, ohms, volts, amperes, watts, hertz) one user unit
        is. Values are stored in SI; Tcl, -filter and the Properties panel
        use these.
    */
    struct UserUnits
    {
        double time = 1e-9;         // ns
        double capacitance = 1e-12; // pF
        double resistance = 1e3;    // kOhm
        double voltage = 1.0;       // V
        double current = 1e-3;      // mA
        double power = 1e-3;        // mW
        double frequency = 1e6;     // MHz

        bool operator==(const UserUnits &) const = default;

        /// @brief SI units per user unit of `unit`'s quantity; nullptr for
        /// a unit that isn't a physical quantity.
        const double *scale(PropertyValue::Unit unit) const
        {
            return const_cast<UserUnits *>(this)->scale(unit);
        }
        double *scale(PropertyValue::Unit unit)
        {
            switch (unit)
            {
            case PropertyValue::Unit::TIME:
                return &time;
            case PropertyValue::Unit::CAPACITANCE:
                return &capacitance;
            case PropertyValue::Unit::RESISTANCE:
                return &resistance;
            case PropertyValue::Unit::VOLTAGE:
                return &voltage;
            case PropertyValue::Unit::CURRENT:
                return &current;
            case PropertyValue::Unit::POWER:
                return &power;
            case PropertyValue::Unit::FREQUENCY:
                return &frequency;
            default:
                return nullptr;
            }
        }
    };

    /// @brief Whether `unit` is a physical quantity (TIME ... FREQUENCY).
    inline bool is_physical_unit(PropertyValue::Unit unit) { return UserUnits{}.scale(unit) != nullptr; }

    /// @brief An SI value of `unit`'s quantity in user units.
    inline double to_user_units(double si, PropertyValue::Unit unit, const UserUnits &units)
    {
        const double *scale = units.scale(unit);
        return scale ? si / *scale : si;
    }

    /// @brief A value in user units of `unit`'s quantity in SI.
    inline double from_user_units(double user, PropertyValue::Unit unit, const UserUnits &units)
    {
        const double *scale = units.scale(unit);
        return scale ? user * *scale : user;
    }

    /**
        @brief Converts a raw `dbu`-typed value (database units) to
        microns, given the owning Technology's own dbu-per-micron ratio.
        Every `dbu` field (schema.py TYPEMAP) is a raw int64_t with no
        unit-conversion context of its own - to_properties()/
        to_property_string() take `dbu_per_um` as a parameter for exactly
        this reason.
    */
    inline double to_um(int64_t value_dbu, double dbu_per_um)
    {
        return static_cast<double>(value_dbu) / dbu_per_um;
    }

    /**
        @brief to_um() for a `dbu2` value - an area in database units
        squared, converted to square microns.
    */
    inline double to_um2(int64_t value_dbu2, double dbu_per_um)
    {
        return static_cast<double>(value_dbu2) / (dbu_per_um * dbu_per_um);
    }

    /**
        @brief A PropertyValue's number in microns (DBU) or square microns
        (DBU2) - its raw number for any other unit.
    */
    inline double property_value_in_um(const PropertyValue &value, double dbu_per_um)
    {
        if (value.unit == PropertyValue::Unit::DBU)
            return to_um(value.int_value, dbu_per_um);
        if (value.unit == PropertyValue::Unit::DBU2)
            return to_um2(value.int_value, dbu_per_um);
        return value.type == PropertyValue::Type::DOUBLE ? value.double_value : static_cast<double>(value.int_value);
    }

    /**
        @brief Formats a microns value for display, trimming trailing
        zero decimal digits in groups of three - this project's own
        dbu/um convention: a database-microns value like 1000 gives
        exactly 3 significant decimal digits, so a *partial* trim (e.g.
        "0.34" instead of "0.340") would misrepresent that precision as
        coarser than it is.
    */
    inline std::string format_coordinate_um(double value)
    {
        std::string formatted = std::to_string(value); // always exactly 6 decimal digits
        const size_t dot = formatted.find('.');
        if (dot == std::string::npos)
            return formatted;

        size_t end = formatted.size();
        while (end - dot - 1 >= 3 && formatted.compare(end - 3, 3, "000") == 0)
            end -= 3;

        if (end == dot + 1) // stripped every decimal digit - drop the bare "." too
            end = dot;

        return formatted.substr(0, end);
    }

    /**
        @brief Joins a list of embedded (non-pooled) Klass values into one
        Tcl-list-friendly string for to_properties() (INDEXED_POOLS export
        style) - each item wrapped in its own "{...}" so a Tcl foreach/
        lindex can walk the list, with that item's own to_property_string()
        (already brace-balanced - every generated to_property_string()
        opens "Name{" and closes with a matching " }", and - unlike
        to_string() - recurses fully into any list/reference fields that
        item itself has, e.g. Polygon's own points list) supplying the
        full contents in place of a bare "<field>_count". Relies on
        argument-dependent lookup to find each element type's own
        to_property_string() overload, so this only compiles at the call
        site in a generated struct header that has already #include'd it
        - never called directly, only from generated to_properties()/
        to_property_string() bodies. `dbu_per_um` threads through to each
        element's own to_property_string() so a `dbu` field nested inside
        the list's element type still converts to microns.
    */
    /**
        @brief `text` as one Tcl list element: as is when it needs no
        quoting, else braced, or backslash-escaped when braces can't hold
        it (unbalanced braces or a trailing backslash).
    */
    inline std::string tcl_list_element(std::string_view text)
    {
        if (text.empty())
            return "{}";
        bool plain = text.front() != '#';
        int depth = 0;
        bool braceable = text.back() != '\\\\';
        for (const char c : text)
        {
            switch (c)
            {
            case '{':
                ++depth;
                plain = false;
                break;
            case '}':
                braceable = braceable && --depth >= 0;
                plain = false;
                break;
            case ' ': case '\\t': case '\\n': case '\\r': case '\\v': case '\\f':
            case '[': case ']': case '$': case '"': case ';': case '\\\\':
                plain = false;
                break;
            default:
                break;
            }
        }
        if (plain)
            return std::string(text);
        if (braceable && depth == 0)
            return "{" + std::string(text) + "}";
        std::string escaped;
        for (const char c : text)
        {
            switch (c)
            {
            case '\\n': escaped += "\\\\n"; continue;
            case '\\t': escaped += "\\\\t"; continue;
            case '\\r': escaped += "\\\\r"; continue;
            case '\\v': escaped += "\\\\v"; continue;
            case '\\f': escaped += "\\\\f"; continue;
            case ' ': case '{': case '}': case '[': case ']': case '$': case '"': case ';': case '\\\\': case '#':
                escaped += '\\\\';
                break;
            default:
                break;
            }
            escaped += c;
        }
        return escaped;
    }

    /**
        @brief A list of plain values as a Tcl list: each item through
        `format` (to a string), then quoted as one element.
    */
    template <typename List, typename Format>
    inline std::string to_tcl_list(const List &items, Format &&format)
    {
        std::string result;
        bool first = true;
        for (const auto &item : items)
        {
            if (!first)
                result += " ";
            first = false;
            result += tcl_list_element(format(item));
        }
        return result;
    }

    template <typename List>
    inline std::string to_property_list_string(const List &items, double dbu_per_um)
    {
        std::string result;
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            if (i != 0)
                result += " ";
            result += "{" + to_property_string(items[i], dbu_per_um) + "}";
        }
        return result;
    }
}
"""
