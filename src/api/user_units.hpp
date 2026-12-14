#pragma once

// Naming the session's user units (UserUnits) as text: "ns", "fF",
// "kohm", "mV", "uA", "nW", "GHz" - an SI prefix (f p n u m k M G, or
// none) and the quantity's symbol.

#include "generated/database/property.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <expected>
#include <string>
#include <string_view>
#include <utility>

namespace le
{
    struct UserUnitQuantity
    {
        PropertyValue::Unit unit;
        std::string_view name;   // the quantity's schema type, e.g. "time"
        std::string_view symbol; // its SI unit's symbol, e.g. "s"
    };

    inline constexpr std::array<UserUnitQuantity, 7> kUserUnitQuantities{{
        {PropertyValue::Unit::TIME, "time", "s"},
        {PropertyValue::Unit::CAPACITANCE, "capacitance", "F"},
        {PropertyValue::Unit::RESISTANCE, "resistance", "ohm"},
        {PropertyValue::Unit::VOLTAGE, "voltage", "V"},
        {PropertyValue::Unit::CURRENT, "current", "A"},
        {PropertyValue::Unit::POWER, "power", "W"},
        {PropertyValue::Unit::FREQUENCY, "frequency", "Hz"},
    }};

    namespace user_units_detail
    {
        inline constexpr std::array<std::pair<std::string_view, double>, 9> kPrefixes{{
            {"f", 1e-15},
            {"p", 1e-12},
            {"n", 1e-9},
            {"u", 1e-6},
            {"m", 1e-3},
            {"", 1.0},
            {"k", 1e3},
            {"M", 1e6},
            {"G", 1e9},
        }};

        inline bool same_symbol(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }
    }

    /// @brief The quantity named `name` ("time", ...), or nullptr.
    inline const UserUnitQuantity *find_user_unit_quantity(std::string_view name)
    {
        for (const UserUnitQuantity &quantity : kUserUnitQuantities)
            if (quantity.name == name)
                return &quantity;
        return nullptr;
    }

    /// @brief SI units per one `text` of `quantity` ("ns" is 1e-9 for
    /// time). The symbol's case is ignored ("kOhm", "mv"), the prefix's isn't.
    inline std::expected<double, std::string> parse_user_unit(const UserUnitQuantity &quantity, std::string_view text)
    {
        for (const auto &[prefix, scale] : user_units_detail::kPrefixes)
            if (text.starts_with(prefix) && user_units_detail::same_symbol(text.substr(prefix.size()), quantity.symbol))
                return scale;
        return std::unexpected("\"" + std::string(text) + "\" isn't a " + std::string(quantity.name) + " unit: an SI prefix (f p n u m k M G) and " +
                               std::string(quantity.symbol) + ", e.g. n" + std::string(quantity.symbol));
    }

    /// @brief `scale` SI units of `quantity` as text: "ns" for 1e-9 s.
    inline std::string format_user_unit(const UserUnitQuantity &quantity, double scale)
    {
        for (const auto &[prefix, prefix_scale] : user_units_detail::kPrefixes)
            if (std::abs(scale - prefix_scale) <= 1e-9 * prefix_scale)
                return std::string(prefix) + std::string(quantity.symbol);
        char text[32];
        std::snprintf(text, sizeof text, "%g", scale);
        return std::string(text) + " " + std::string(quantity.symbol);
    }
}
