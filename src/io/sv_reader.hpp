#pragma once
#include <string>
#include <unordered_map>
#include <vector>
#include "../database/database.hpp"
#include "spdlog/spdlog.h"

namespace le
{
    /// @brief Reads SystemVerilog/Verilog source into the logical
    /// connectivity data model (Schematic/Port/Net/Instance/Pin), using
    /// the slang frontend.
    /// Two entry points, matching this project's read_lef/read_def
    /// convention of one function per distinct reading mode: read_netlist
    /// (full elaboration, for gate-level netlists where parameter/
    /// generate resolution must be accurate) and read_rtl (syntax-only,
    /// tolerant of invalid/unsupported content - see Instance.rtl_text).
    class SVReader
    {
    public:
        /// @brief Full-elaboration flavor. Builds a slang::ast::Compilation
        /// over `filenames` together, force-elaborating the design so
        /// parameter/generate-block resolution is accurate (instance
        /// names/counts reflect real elaboration, not source text). Per
        /// distinct module definition: populates Port/Net from its port
        /// list, and one Instance+Pin set per elaborated instance under
        /// it. A module instantiated but never defined in `filenames`
        /// (a leaf/standard cell, the common case for real gate-level
        /// netlists) gets an Instance with reference_name set and
        /// reference_design left unresolved - see link_unresolved_instances.
        /// An Instance gets one Pin per bit of each port, on the Net of the
        /// bit connected to it, whether that is a whole signal, a constant
        /// select, or a (nested, replicated) concatenation of them; a
        /// constant bit has no Net and is kept in Pin.raw_expression. Widths
        /// that differ are aligned at the last bit, as Verilog does.
        /// Calls link_unresolved_instances itself at the end. Returns 0 on
        /// success (matching read_lef/read_def's convention), nonzero if
        /// no file could be read, or if a connection can't be represented
        /// (logic such as `a & b`, a select by a signal, or a connection of
        /// several bits to a cell with no module to say how they are
        /// numbered) - keeping the rest would leave nets silently cut.
        int read_netlist(std::vector<std::string> filenames, Root &root, std::string library_name);

        /// @brief Syntax-only flavor (slang::syntax::SyntaxTree, no
        /// elaboration/parameter resolution) - tolerates invalid or
        /// unsupported content. Two passes: first collects every ANSI-
        /// style module port list (name/direction only, no bit width -
        /// unlike read_netlist, there's no elaborated Type to ask, and a
        /// parameter-driven width isn't evaluated) across all `filenames`
        /// together, so a positional connection instantiating a module
        /// defined in a different file of this same read still resolves;
        /// second pass populates each module's Design/Schematic. A module
        /// whose own header isn't ANSI-style or has a diagnostic in its
        /// own range becomes a single logic-cloud Instance covering the
        /// whole body (Instance.rtl_text set, no Ports). Otherwise, each
        /// top-level member is either a diagnostic-clean module
        /// instantiation (extracted as a real Instance + Pins - named and
        /// positional connections both handled, matched by name/header
        /// order respectively) or becomes its own logic-cloud Instance
        /// (procedural blocks, assigns, generate constructs, or an
        /// instantiation with its own diagnostic). A connection's value is
        /// classified from its own verbatim source text (a bare
        /// identifier, or identifier[literal-digits] for a bit-select) -
        /// anything else (concatenation, a non-literal index, a constant
        /// tie) becomes Pin.raw_expression only, since no port's width is
        /// known here; those that name a signal are reported in one
        /// warning. Calls link_unresolved_instances itself at the
        /// end. Returns 0 on success, nonzero if no file could be read.
        int read_rtl(std::vector<std::string> filenames, Root &root, std::string library_name);

        /// @brief Re-resolves Instance.reference_design for every Instance
        /// in `root` whose reference_design is currently unset, matching
        /// reference_name against Design.name. Separate/re-runnable (not
        /// just inline at the end of a read) because it must also pick up
        /// Designs created by a LATER read_netlist/read_rtl/read_lef call
        /// on the same Root - the normal real flow is read the netlist,
        /// then read the leaf-cell LEF, then re-link. Returns the number
        /// of Instances newly resolved by this call.
        static size_t link_unresolved_instances(Root &root);

        /// @brief Messages produced by the most recent read_netlist()/
        /// read_rtl() call - slang diagnostics (already formatted) plus
        /// this class's own synthesized messages. Cleared and repopulated
        /// at the start of every read_netlist()/read_rtl() call, same
        /// convention as LEFReader::messages().
        const std::vector<std::string> &messages() const { return messages_; }

    private:
        // read_rtl without the rollback: may return an error with objects created.
        int read_rtl_contents(std::vector<std::string> filenames, Root &root, std::string library_name);
        // read_netlist without the rollback: may return an error with objects created.
        int read_netlist_contents(std::vector<std::string> filenames, Root &root, std::string library_name);
        /// @brief The Design module `name` goes into for this read - the
        /// same one for every instance of it, even after the first gave a
        /// LEF cell its Schematic.
        DesignId design_for(Root &root, const std::string &name);

        Root *root_ = nullptr;
        LibraryId library_id_;
        std::unordered_map<std::string, DesignId> read_designs_;
        std::vector<std::string> messages_;
    };
}
