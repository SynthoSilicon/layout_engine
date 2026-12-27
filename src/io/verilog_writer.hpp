#pragma once

#include "../database/database.hpp"

#include <cstddef>
#include <expected>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace le
{
    struct VerilogWriteOptions
    {
        /// Also write modules with nothing in them. They are otherwise taken
        /// to be cells the library defines, which an empty module would hide.
        bool empty_modules = false;
    };

    struct VerilogWriteReport
    {
        size_t modules = 0;
        size_t instances = 0;
        /// Referenced modules not written, as they have nothing in them or
        /// only logic that wasn't kept, and have no LEF either.
        std::vector<std::string> left_out;
    };

    /// @brief Whether `name` is a keyword of Verilog or SystemVerilog.
    bool is_verilog_keyword(std::string_view name);

    /// @brief Writes `top`'s module and each module below it, once each and
    /// children first, as a structural Verilog netlist that read_netlist
    /// reads back as the same objects. An error, naming what, if any of it
    /// can't be written correctly; `out` then holds part of a netlist.
    std::expected<VerilogWriteReport, std::string> write_verilog(std::ostream &out, const Root &root, SchematicId top,
                                                                 const VerilogWriteOptions &options = {});
}
