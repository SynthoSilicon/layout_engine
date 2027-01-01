#pragma once
// The units a Liberty file names its values in, as SI scales.

#include "../io/liberty_error.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

namespace le::liberty
{
    enum class Quantity
    {
        time,         // seconds
        capacitance,  // farads
        resistance,   // ohms
        voltage,      // volts
        current,      // amperes
        power,        // watts
    };
    inline constexpr std::size_t quantity_count = 6;

    /// @brief The SI base unit's symbol: s, F, ohm, V, A, W.
    std::string_view si_symbol(Quantity quantity);

    /// @brief Parses a unit such as `1ns`, `10ps`, `1pf`, `1kohm`, `1mV`, `1uA`,
    /// `1nW` (the forms Liberty and SDC use) into the SI value of one such
    /// unit. The base symbol is case-insensitive; the prefix is not (`m` is
    /// milli, `M` mega). A missing number means 1.
    Result<double> parse_unit(std::string_view text, Quantity quantity);

    /// @brief A unit's name from its SI scale: 1e-9 time is `ns`, 1e-12
    /// capacitance `pF`, 1e3 resistance `kohm`; a scale with no prefix is
    /// written with its number (`10ps`).
    std::string format_unit(double scale, Quantity quantity);
}
