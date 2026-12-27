#pragma once
#include <memory>
#include <span>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "slang/diagnostics/Diagnostics.h"
#include "slang/syntax/SyntaxFwd.h"
#include "slang/syntax/SyntaxTree.h"

namespace le
{
    /// @brief The leaf-cell instances of one module that its body no longer
    /// has.
    struct ModuleLeafInstances
    {
        std::vector<const slang::syntax::HierarchicalInstanceSyntax *> instances; // in source order
        // Unconnected-port warnings slang would have given for them, by kind.
        // slang still gives the first of each kind (`shown_per_kind`).
        std::map<slang::DiagCode, size_t> warnings;
    };

    using LeafInstances = std::unordered_map<const slang::syntax::ModuleDeclarationSyntax *, ModuleLeafInstances>;

    /// @brief Takes the instances of leaf cells that need no elaboration out
    /// of `trees`, so elaborating them doesn't build a module body and
    /// expressions for each one: about 7 KB an instance.
    ///
    /// An instance is taken only if slang would connect it exactly as written:
    /// its cell is a module of scalar ports and nothing else; each connection
    /// is by name to a scalar net of the enclosing module, a constant select
    /// of a vector one, `1'b0`, `1'b1` or nothing; and nothing else in the
    /// files mentions the instance's name, or a net's that nothing declares
    /// (Verilog makes that a scalar wire). All others stay for slang, and so
    /// does every instance slang would report an error for.
    ///
    /// The instances point into `trees`, which must outlive them.
    LeafInstances take_leaf_instances(std::span<const std::shared_ptr<slang::syntax::SyntaxTree>> trees, size_t shown_per_kind);

    /// @brief The connection of `instance` to `port`, or null.
    const slang::syntax::NamedPortConnectionSyntax *find_connection(const slang::syntax::HierarchicalInstanceSyntax &instance,
                                                                    std::string_view port);

    /// @brief A connection of a taken instance: the net's name, or a constant
    /// ('0' or '1'), or neither if it is left open.
    struct LeafConnection
    {
        std::string net;
        char constant = 0;
    };

    /// @brief What a taken instance's `connection` is to.
    LeafConnection read_leaf_connection(const slang::syntax::NamedPortConnectionSyntax &connection);
}
