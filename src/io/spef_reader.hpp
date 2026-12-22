#pragma once

// Parses SPEF (IEEE 1481) text into plain structs. It knows nothing of the
// database: le::edit::read_spef resolves the names and makes the
// NetParasitics.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace le
{
    /// @brief One `*D_NET` (a network) or `*R_NET` (a reduced pi model),
    /// in SI units. Every name is in spef_names.hpp's form, with the name
    /// map applied.
    struct SpefNet
    {
        /// @brief A `*CONN` entry: a port (`*P`) or an instance pin (`*I`).
        struct Conn
        {
            uint32_t node = 0;
            bool port = false;
        };
        struct Resistor
        {
            uint32_t a = 0;
            uint32_t b = 0;
            double ohms = 0;
        };
        struct Capacitor
        {
            uint32_t node = 0;
            double farads = 0;
        };
        /// @brief A capacitance from `node` to the node named `other`,
        /// usually another net's. At most one per (node, other): repeats
        /// are added up.
        struct Coupling
        {
            uint32_t node = 0;
            std::string other;
            double farads = 0;
        };
        /// @brief In microns.
        struct Location
        {
            double x = 0;
            double y = 0;
        };
        /// @brief `*C2_R1_C1`: C2 is at the driver, C1 beyond R1.
        struct Reduced
        {
            double near = 0;
            double r = 0;
            double far = 0;
        };

        std::string name;
        size_t line = 0;
        /// @brief Each node's name: the `*CONN` entries in file order, then
        /// the others in name order.
        std::vector<std::string> nodes;
        /// @brief One per node, or empty if the file leaves any out.
        std::vector<Location> locations;
        /// @brief An `*R_NET` without `*CONN` has its driver, unless
        /// that is a node of the net itself.
        std::vector<Conn> conns;
        std::vector<Resistor> resistors;
        std::vector<Capacitor> capacitors;
        std::vector<Coupling> couplings;
        std::optional<Reduced> reduced;
        size_t inductors = 0;
    };

    struct SpefFile
    {
        std::vector<SpefNet> nets;
        /// @brief `*INDUC` entries, in every net.
        size_t inductors = 0;
        /// @brief `*D_PNET`, `*R_PNET`, `*DEFINE` and `*PDEFINE` sections.
        size_t ignored_sections = 0;
    };

    /// @brief Parses SPEF text, each net as its own oneTBB task; the result
    /// is the same for any thread count. Values given as min:typ:max are
    /// the typical one. An error is the first in the file, as
    /// `source:line: what`.
    std::expected<SpefFile, std::string> parse_spef(std::string_view text, std::string_view source);
}
