#include "sv_reader.hpp"
#include "leaf_instances.hpp"
#include "read_rollback.hpp"

#include "../database/hierarchical_resolver.hpp"
#include "../database/library_helpers.hpp"

#include <fmt/ranges.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "slang/ast/Compilation.h"
#include "slang/ast/Scope.h"
#include "slang/ast/Symbol.h"
#include "slang/ast/ASTContext.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Lookup.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/ConversionExpression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/types/NetType.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/DiagnosticEngine.h"
#include "slang/numeric/ConstantValue.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/text/SourceManager.h"

namespace le
{
    namespace
    {
        // A Pin's name is unique within its Instance, so a port connected
        // twice (invalid Verilog that read_rtl still parses) keeps its first
        // connection.
        void create_pin_or_warn(Root &root, const PinData &data)
        {
            if (root.create_pin(data).valid())
                return;
            const InstanceData *instance = root.get_instance(data.instance);
            spdlog::warn("instance {} connects pin {} more than once; keeping the first connection", instance ? instance->name : std::string(),
                         data.name);
        }

        // slang::DiagnosticEngine::reportAll's own report already
        // formats each diagnostic on its own line ("<file>:<line>:<col>:
        // error|warning|note: <text>", per slang's own convention) - this
        // just picks a matching spdlog level per line rather than
        // re-parsing/re-formatting it, mirroring LEFReader/DEFReader's
        // own log_error/log_warning dual (spdlog + messages_) reporting.
        void log_diagnostic_line(const std::string &line)
        {
            if (line.find(": error:") != std::string::npos)
                spdlog::error("{}", line);
            else if (line.find(": warning:") != std::string::npos)
                spdlog::warn("{}", line);
            else
                spdlog::info("{}", line);
        }

        // How many diagnostics of one kind (slang's DiagCode) are reported in
        // full: a flat netlist can repeat one per instance (an unconnected
        // supply pin on every cell), and formatting millions of them would
        // dominate the read.
        constexpr size_t kDiagnosticsPerKind = 10;

        // Logs `diagnostics` and keeps each line in `messages`: the first
        // kDiagnosticsPerKind of each kind in full, then one line per kind
        // saying how many more there were. `counts` starts as how many there
        // are of each kind besides `diagnostics`, which must then include
        // kDiagnosticsPerKind of it to show.
        void report_diagnostics(const slang::SourceManager &source_manager, const slang::Diagnostics &diagnostics,
                                std::vector<std::string> &messages, std::map<slang::DiagCode, size_t> counts = {})
        {
            std::map<slang::DiagCode, size_t> seen;
            slang::Diagnostics shown;
            for (const slang::Diagnostic &diagnostic : diagnostics)
            {
                ++counts[diagnostic.code];
                if (++seen[diagnostic.code] <= kDiagnosticsPerKind)
                    shown.push_back(diagnostic);
            }
            const std::string report = slang::DiagnosticEngine::reportAll(source_manager, shown);
            size_t line_start = 0;
            while (line_start <= report.size())
            {
                const size_t line_end = report.find('\n', line_start);
                const std::string line =
                    report.substr(line_start, line_end == std::string::npos ? std::string::npos : line_end - line_start);
                if (!line.empty())
                {
                    log_diagnostic_line(line);
                    messages.push_back(line);
                }
                if (line_end == std::string::npos)
                    break;
                line_start = line_end + 1;
            }
            for (const auto &[code, count] : counts)
            {
                if (count <= kDiagnosticsPerKind)
                    continue;
                const std::string line = fmt::format("read_verilog: {} more {} diagnostics not shown", count - kDiagnosticsPerKind,
                                                     slang::toString(code));
                spdlog::warn("{}", line);
                messages.push_back(line);
            }
        }

        // Things a read's one summary line names: the first
        // kDiagnosticsPerKind, and how many there were.
        struct ShownItems
        {
            std::vector<std::string> shown;
            size_t count = 0;

            void add(std::string item)
            {
                if (++count <= kDiagnosticsPerKind)
                    shown.push_back(std::move(item));
            }

            // "2 `text`: item, item", or empty if there are none.
            std::string line(std::string_view text) const
            {
                if (count == 0)
                    return {};
                return fmt::format("{} {}: {}{}", count, text, fmt::join(shown, ", "), count > shown.size() ? ", ..." : "");
            }

            // Logs a warning of `text` and the items, unless there are none.
            void warn(const std::string &text, std::vector<std::string> &messages) const
            {
                if (count == 0)
                    return;
                const std::string line = "read_verilog: " + this->line(text);
                spdlog::warn("{}", line);
                messages.push_back("WARNING: " + line);
            }
        };

        // Each view can only be read once per design: every module
        // declared in `trees` whose Design already
        // has a Schematic is an error, reported (all of them) before the
        // read creates anything. Returns false if there was any.
        bool check_no_existing_schematics(const Root &root, const std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> &trees,
                                          const std::string &library_name, const char *caller, std::vector<std::string> &messages)
        {
            // Only the target library's own Design can clash: a same-named
            // Design elsewhere that already has a Schematic leaves this
            // read to make its own (le::get_or_create_design).
            const LibraryId library_id = root.get_library_by_name(library_name);
            if (!library_id.valid())
                return true;
            bool ok = true;
            for (const auto &tree : trees)
            {
                auto visitor = slang::syntax::makeSyntaxVisitor(
                    [&](auto &self, const slang::syntax::ModuleDeclarationSyntax &node)
                    {
                        const std::string name(node.header->name.valueText());
                        const DesignId design_id = root.get_design_by_name(library_id, name);
                        if (design_id.valid() && root.get_design_schematic(design_id).valid())
                        {
                            const std::string msg = fmt::format(
                                "{}: design {} already has a Schematic view - each view can only be read once per design.", caller, name);
                            spdlog::error("{}", msg);
                            messages.push_back("ERROR: " + msg);
                            ok = false;
                        }
                        self.visitDefault(node);
                    });
                tree->root().visit(visitor);
            }
            return ok;
        }

        SchematicId get_or_create_schematic(Root &root, DesignId design_id)
        {
            SchematicId id = root.get_design_schematic(design_id);
            if (!id.valid())
                id = root.create_schematic(SchematicData{.design = design_id});
            return id;
        }

        // Every module declared in `trees`, the names a parameter variant
        // must not take.
        std::unordered_set<std::string> declared_module_names(const std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> &trees)
        {
            std::unordered_set<std::string> names;
            for (const auto &tree : trees)
            {
                auto visitor = slang::syntax::makeSyntaxVisitor(
                    [&](auto &self, const slang::syntax::ModuleDeclarationSyntax &node)
                    {
                        names.emplace(node.header->name.valueText());
                        self.visitDefault(node);
                    });
                tree->root().visit(visitor);
            }
            return names;
        }

        // One overridable (non-local) parameter of an elaborated module
        // body. `value` is decimal for a known non-negative integer, so
        // `8` and `8'd8` compare equal and can appear in a name.
        struct BodyParameter
        {
            std::string name;
            std::string value;
            std::string text; // the value as Verilog writes it
            bool decimal = false;
        };

        // `value` as Verilog writes it, all of it.
        std::string constant_text(const slang::ConstantValue &value)
        {
            if (value.isReal() || value.isShortReal())
            {
                std::string text = value.toString();
                return text.find_first_of(".en") == std::string::npos ? text + ".0" : text;
            }
            if (value.isString())
            {
                std::string text = "\"";
                for (const char c : value.str())
                    if (c == '"' || c == '\\')
                        text += fmt::format("\\{}", c);
                    else if (static_cast<unsigned char>(c) < ' ' || static_cast<unsigned char>(c) > '~')
                        text += fmt::format("\\{:03o}", static_cast<unsigned char>(c));
                    else
                        text += c;
                return text + "\"";
            }
            return value.toString(slang::SVInt::MAX_BITS, /*exactUnknowns=*/true, /*useAssignmentPatterns=*/true);
        }

        // `expression` as it was written, without spaces, if it is a number,
        // a string or a real; else empty.
        std::string literal_text(const slang::syntax::SyntaxNode &expression)
        {
            using slang::syntax::SyntaxKind;
            switch (expression.kind)
            {
            case SyntaxKind::IntegerVectorExpression:
            {
                const auto &vector = expression.as<slang::syntax::IntegerVectorExpressionSyntax>();
                return fmt::format("{}{}{}", vector.size.rawText(), vector.base.rawText(), vector.value.rawText());
            }
            case SyntaxKind::IntegerLiteralExpression:
            case SyntaxKind::UnbasedUnsizedLiteralExpression:
            case SyntaxKind::RealLiteralExpression:
            case SyntaxKind::StringLiteralExpression:
                return std::string(expression.as<slang::syntax::LiteralExpressionSyntax>().literal.rawText());
            default:
                return {};
            }
        }

        // Instance.parameters' form of a parameter's value.
        std::string parameter_entry(std::string_view name, std::string_view value) { return fmt::format("{}={}", name, value); }

        std::vector<BodyParameter> overridable_parameters(const slang::ast::InstanceBodySymbol &body)
        {
            std::vector<BodyParameter> parameters;
            for (const slang::ast::ParameterSymbolBase *parameter : body.getParameters())
            {
                if (parameter->isLocalParam())
                    continue;
                BodyParameter entry{.name = std::string(parameter->symbol.name)};
                if (parameter->symbol.kind == slang::ast::SymbolKind::TypeParameter)
                {
                    entry.value = "type " + parameter->symbol.as<slang::ast::TypeParameterSymbol>().getTypeAlias().getCanonicalType().toString();
                    entry.text = entry.value.substr(5);
                }
                else
                {
                    const slang::ConstantValue &value = parameter->symbol.as<slang::ast::ParameterSymbol>().getValue();
                    entry.decimal = value.isInteger() && !value.integer().hasUnknown() &&
                                    !(value.integer().isSigned() && value.integer().isNegative());
                    entry.value = entry.decimal ? value.integer().toString(slang::LiteralBase::Decimal, false) : value.toString(slang::SVInt::MAX_BITS);
                    entry.text = constant_text(value);
                }
                parameters.push_back(std::move(entry));
            }
            return parameters;
        }

        // The overridable parameters of `definition` with their default
        // values, or nullopt if one has no default (then no body has the
        // defaults, and a default body would only add diagnostics).
        std::optional<std::vector<BodyParameter>> default_parameters(slang::ast::Compilation &compilation, const slang::ast::DefinitionSymbol &definition)
        {
            for (const auto &parameter : definition.parameters)
                if (!parameter.isLocalParam && !parameter.hasDefault())
                    return std::nullopt;
            return overridable_parameters(slang::ast::InstanceSymbol::createDefault(compilation, definition).body);
        }

        // Design Compiler's name for a module elaborated with non-default
        // parameters: the module name plus `_<PARAM><value>` per differing
        // parameter, in declaration order. A value that isn't a
        // non-negative integer, or a name past kMaxVariantNameLength, gives
        // `<module>_<hash of the differing parameters>` instead.
        std::string variant_name(const std::string &module, const std::vector<BodyParameter> &differing)
        {
            constexpr std::size_t kMaxVariantNameLength = 255;
            std::string name = module;
            bool all_decimal = true;
            for (const BodyParameter &parameter : differing)
            {
                all_decimal = all_decimal && parameter.decimal;
                name += "_" + parameter.name + parameter.value;
            }
            if (all_decimal && name.size() <= kMaxVariantNameLength)
                return name;
            uint64_t hash = 14695981039346656037ull; // FNV-1a: stable across runs and builds
            for (const BodyParameter &parameter : differing)
                for (const char c : parameter.name + "=" + parameter.value + ";")
                    hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ull;
            return fmt::format("{}_{:016x}", module, hash);
        }

        // Plain (non-bus) get-or-create by name - the form every scalar
        // Net/Port and every Pin connection reference uses. A per-bit
        // Net/Port of a multi-bit bus (see get_or_create_bus_bit_net/port
        // below) is *also* found via this exact lookup when a Pin
        // connection reaches its bracketed name ("address[7]") before the
        // owning port's own bus-splitting pass does - matching by name
        // is enough to converge on the same object either way, since a
        // Pin connection alone (unlike populate_ports below) never has a
        // NetBus/PortBus id in hand to backfill.
        NetId get_or_create_net(Root &root, SchematicId schematic_id, const std::string &name)
        {
            NetId id = root.get_net_by_name(schematic_id, name);
            if (!id.valid())
                id = root.create_net(NetData{.schematic = schematic_id, .name = name});
            return id;
        }

        PortId get_or_create_port(Root &root, SchematicId schematic_id, const std::string &name,
                                   SignalDirection direction, NetId net_id = NetId{})
        {
            PortId id = root.get_port_by_name(schematic_id, name);
            if (!id.valid())
                id = root.create_port(
                    PortData{.schematic = schematic_id, .name = name, .direction = direction, .net = net_id});
            return id;
        }

        NetBusId get_or_create_net_bus(Root &root, SchematicId schematic_id, const std::string &name, int msb,
                                        int lsb)
        {
            NetBusId id = root.get_net_bus_by_name(schematic_id, name);
            if (!id.valid())
                id = root.create_net_bus(NetBusData{.schematic = schematic_id, .name = name, .msb = msb, .lsb = lsb});
            return id;
        }

        PortBusId get_or_create_port_bus(Root &root, SchematicId schematic_id, const std::string &name, int msb,
                                          int lsb)
        {
            PortBusId id = root.get_port_bus_by_name(schematic_id, name);
            if (!id.valid())
                id = root.create_port_bus(
                    PortBusData{.schematic = schematic_id, .name = name, .msb = msb, .lsb = lsb});
            return id;
        }

        // One bit of a multi-bit bus - named with the DEF-style bracketed
        // form directly ("address[7]"), so DEF hierarchical name matching
        // needs zero bit-select-aware logic
        // anywhere: it just resolves a Net/Net's own plain name like any
        // other. Reuses get_or_create_net/port's own plain by-name lookup
        // (a Pin connection to this same bit may have already created it
        // without knowing about the bus at all) and backfills .bus/
        // .bit_index if not already set, rather than assuming this call
        // is always the first to touch it.
        NetId get_or_create_bus_bit_net(Root &root, SchematicId schematic_id, const std::string &bus_name, int bit,
                                         NetBusId bus_id)
        {
            const std::string name = fmt::format("{}[{}]", bus_name, bit);
            const NetId id = get_or_create_net(root, schematic_id, name);
            const NetData *data = root.get_net(id);
            if (data && !data->bus.valid())
                root.update_net(id, schematic_id, std::optional<NetBusId>(bus_id), std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                std::optional<int>(bit), std::nullopt, std::nullopt);
            return id;
        }

        PortId get_or_create_bus_bit_port(Root &root, SchematicId schematic_id, const std::string &bus_name, int bit,
                                           PortBusId bus_id, SignalDirection direction, NetId net_id)
        {
            const std::string name = fmt::format("{}[{}]", bus_name, bit);
            const PortId id = get_or_create_port(root, schematic_id, name, direction, net_id);
            const PortData *data = root.get_port(id);
            if (data && !data->bus.valid())
                root.update_port(id, schematic_id, std::optional<PortBusId>(bus_id), std::nullopt, std::nullopt,
                                 std::nullopt, std::nullopt, std::optional<int>(bit));
            return id;
        }

        // Bus [msb:lsb] range for a port/net's own declared type - unset
        // (scalar) for anything that isn't a real packed vector, matching
        // Port.msb/lsb's own "unset = scalar 1-bit" schema convention.
        void bit_range_from_type(const slang::ast::Type &type, std::optional<int> &msb, std::optional<int> &lsb)
        {
            if (!type.isIntegral() || type.isScalar())
                return;
            const auto range = type.getFixedRange();
            msb = range.left;
            lsb = range.right;
        }

        // Appends the name of every bit of a signal `name` of type `type`,
        // leftmost (most significant) first: "a" for a scalar, "a[3]" for a
        // vector's bit, "a[0][3]" for an array of vectors. A packed struct,
        // enum or integer is numbered from its width down to 0. False for a
        // type that isn't made of bits.
        bool append_bit_names(const std::string &name, const slang::ast::Type &type, std::vector<std::string> &out)
        {
            const slang::ast::Type &canonical = type.getCanonicalType();
            const auto append_elements = [&](slang::ConstantRange range, const slang::ast::Type &element)
            {
                const int step = range.left >= range.right ? -1 : 1;
                for (int index = range.left;; index += step)
                {
                    if (!append_bit_names(fmt::format("{}[{}]", name, index), element, out))
                        return false;
                    if (index == range.right)
                        return true;
                }
            };
            if (canonical.kind == slang::ast::SymbolKind::PackedArrayType)
            {
                const auto &array = canonical.as<slang::ast::PackedArrayType>();
                return append_elements(array.range, array.elementType);
            }
            if (canonical.kind == slang::ast::SymbolKind::FixedSizeUnpackedArrayType)
            {
                const auto &array = canonical.as<slang::ast::FixedSizeUnpackedArrayType>();
                return append_elements(array.range, array.elementType);
            }
            if (canonical.isIntegral() && canonical.getBitWidth() > 1)
            {
                for (int bit = int(canonical.getBitWidth()) - 1; bit >= 0; --bit)
                    out.push_back(fmt::format("{}[{}]", name, bit));
                return true;
            }
            if (!canonical.isIntegral() && !canonical.isFloating())
                return false;
            out.push_back(name);
            return true;
        }

        // Makes the Net named `name` in `schematic_id`, created if needed, a
        // supply of use `use`: supply1 is POWER and tied to 1, supply0 is
        // GROUND and tied to 0.
        void set_supply_net(Root &root, SchematicId schematic_id, const std::string &name, SignalUse use)
        {
            NetData *net = root.get_net(get_or_create_net(root, schematic_id, name));
            if (!net)
                return;
            if (!net->use)
                net->use = use;
            net->constant = use == SignalUse::POWER ? LogicValue::ONE : LogicValue::ZERO;
        }

        // The value of '0', '1', 'x' or 'z'.
        LogicValue logic_value(char constant)
        {
            return constant == '0' ? LogicValue::ZERO : constant == '1' ? LogicValue::ONE : constant == 'z' ? LogicValue::Z : LogicValue::X;
        }

        // A supply0 net is GROUND, a supply1 net POWER.
        std::optional<SignalUse> supply_net_use(slang::ast::NetType::NetKind kind)
        {
            if (kind == slang::ast::NetType::Supply0)
                return SignalUse::GROUND;
            if (kind == slang::ast::NetType::Supply1)
                return SignalUse::POWER;
            return std::nullopt;
        }

        std::optional<SignalUse> supply_net_use(slang::parsing::TokenKind kind)
        {
            if (kind == slang::parsing::TokenKind::Supply0Keyword)
                return SignalUse::GROUND;
            if (kind == slang::parsing::TokenKind::Supply1Keyword)
                return SignalUse::POWER;
            return std::nullopt;
        }

        // Every Port of `schematic_id` with no use of its own takes its Net's.
        void ports_take_net_use(Root &root, SchematicId schematic_id)
        {
            for (const PortId port_id : root.get_schematic_ports(schematic_id))
            {
                PortData *port = root.get_port(port_id);
                const NetData *net = port ? root.get_net(port->net) : nullptr;
                if (port && !port->use && net && net->use)
                    port->use = net->use;
            }
        }

        // Calls `fn` with every member of `scope` and of the generate blocks
        // and instance arrays in it that are part of the design.
        template <typename Fn>
        void for_each_member(const slang::ast::Scope &scope, Fn &&fn)
        {
            const auto block_members = [&](const slang::ast::GenerateBlockSymbol &block)
            {
                if (!block.isUninstantiated)
                    for_each_member(block, fn);
            };
            for (const auto &member : scope.members())
            {
                fn(member);
                if (const auto *block = member.as_if<slang::ast::GenerateBlockSymbol>())
                    block_members(*block);
                else if (const auto *array = member.as_if<slang::ast::GenerateBlockArraySymbol>())
                    for (const auto *entry : array->entries)
                        block_members(*entry);
                else if (const auto *instances = member.as_if<slang::ast::InstanceArraySymbol>())
                    for_each_member(*instances, fn);
            }
        }

        // `symbol`'s name within its module, as Verilog's hierarchical names
        // are: "w", or "g[0].w" in a generate loop g and "b.w" in a
        // conditional block b. An unnamed block is genblk1, genblk2, ... An
        // instance of an array u [1:0] is "u[1]" or "u[0]".
        std::string name_in_module(const slang::ast::Symbol &symbol)
        {
            std::string name(symbol.name);
            const slang::ast::Scope *scope = symbol.getParentScope();
            if (const auto *instance = symbol.as_if<slang::ast::InstanceSymbolBase>(); instance && !instance->arrayPath.empty())
            {
                name = instance->getArrayName();
                slang::SmallVector<slang::ConstantRange> dimensions;
                instance->getArrayDimensions(dimensions);
                for (size_t i = 0; i < dimensions.size(); ++i)
                    name += fmt::format("[{}]", dimensions[i].lower() + int(instance->arrayPath[i]));
                while (scope && scope->asSymbol().kind == slang::ast::SymbolKind::InstanceArray)
                    scope = scope->asSymbol().getParentScope();
            }
            for (; scope; scope = scope->asSymbol().getParentScope())
            {
                const auto *block = scope->asSymbol().as_if<slang::ast::GenerateBlockSymbol>();
                if (!block)
                    break;
                const slang::ast::Scope *parent = block->getParentScope();
                const auto *array = parent ? parent->asSymbol().as_if<slang::ast::GenerateBlockArraySymbol>() : nullptr;
                if (array)
                {
                    const auto *index = block->getArrayIndex();
                    const auto value = index ? index->as<int64_t>() : std::nullopt;
                    name = fmt::format("{}[{}].{}", array->getExternalName(), value ? std::to_string(*value) : index ? index->toString() : "", name);
                    scope = parent;
                }
                else
                {
                    name = fmt::format("{}.{}", block->getExternalName(), name);
                }
            }
            return name;
        }

        // The module body `scope` is in, or is.
        const slang::ast::Scope *module_scope(const slang::ast::Scope *scope)
        {
            using slang::ast::SymbolKind;
            while (scope && (scope->asSymbol().kind == SymbolKind::GenerateBlock || scope->asSymbol().kind == SymbolKind::GenerateBlockArray ||
                             scope->asSymbol().kind == SymbolKind::InstanceArray))
                scope = scope->asSymbol().getParentScope();
            return scope;
        }

        // The supply nets (supply0/supply1, ports included) declared in a
        // module's body, one Net per bit of a vector.
        void set_supply_net_uses(Root &root, SchematicId schematic_id, const slang::ast::InstanceBodySymbol &body)
        {
            for_each_member(body, [&](const slang::ast::Symbol &member)
                            {
                const auto *net = member.as_if<slang::ast::NetSymbol>();
                const std::optional<SignalUse> use = net ? supply_net_use(net->netType.netKind) : std::nullopt;
                if (!use)
                    return;
                std::vector<std::string> names;
                append_bit_names(name_in_module(*net), net->getType(), names);
                for (const std::string &name : names)
                    set_supply_net(root, schematic_id, name, *use); });
            ports_take_net_use(root, schematic_id);
        }

        std::string source_text(const slang::SourceManager &source_manager, slang::SourceRange range)
        {
            const auto text = source_manager.getSourceText(range.start().buffer());
            const size_t start = range.start().offset();
            const size_t end = range.end().offset();
            if (start > end || end > text.size())
                return {};
            return std::string(text.substr(start, end - start));
        }
    }

    namespace
    {
        SignalDirection signal_direction_from_parser(slang::ast::ArgumentDirection direction)
        {
            switch (direction)
            {
            case slang::ast::ArgumentDirection::In:
                return SignalDirection::INPUT;
            case slang::ast::ArgumentDirection::Out:
                return SignalDirection::OUTPUT;
            case slang::ast::ArgumentDirection::InOut:
                return SignalDirection::INOUT;
            case slang::ast::ArgumentDirection::Ref:
                // Not a real signal direction (used for task/function ref
                // arguments, not module ports) - InOut is the closest
                // conservative stand-in this database's own vocabulary has.
                return SignalDirection::INOUT;
            }
            return SignalDirection::INOUT;
        }

        // Connections a netlist read can't represent. Any of them fails the
        // read: keeping the rest would leave nets silently cut.
        class ConnectionErrors
        {
        public:
            explicit ConnectionErrors(const slang::SourceManager &source_manager) : source_manager_(source_manager) {}

            void add(slang::SourceLocation location, const std::string &text)
            {
                if (++count_ <= kDiagnosticsPerKind)
                    shown_.push_back(fmt::format("{}:{}: {}", source_manager_.getFileName(location), source_manager_.getLineNumber(location), text));
            }

            // Logs them and adds them to `messages`. False if there were none.
            bool report(std::vector<std::string> &messages) const
            {
                const auto log = [&](const std::string &line)
                {
                    spdlog::error("{}", line);
                    messages.push_back("ERROR: " + line);
                };
                for (const std::string &line : shown_)
                    log(line);
                if (count_ > shown_.size())
                    log(fmt::format("read_verilog: {} more connections or names that can't be read not shown", count_ - shown_.size()));
                return count_ > 0;
            }

            const slang::SourceManager &source_manager() const { return source_manager_; }

        private:
            const slang::SourceManager &source_manager_;
            std::vector<std::string> shown_;
            size_t count_ = 0;
        };

        // Creates an Instance, or adds an error if another in its Schematic
        // has its name: `u[1]` of an array and an escaped \u[1] , say.
        InstanceId create_instance_or_error(Root &root, const InstanceData &data, slang::SourceLocation location, ConnectionErrors &errors)
        {
            const InstanceId id = root.create_instance(data);
            if (!id.valid())
                errors.add(location, fmt::format("instance {} has the name of another instance of its module. Rename one of them", data.name));
            return id;
        }

        // One bit of a connection: a net, a constant ('0', '1', 'x' or 'z'),
        // or neither when unconnected.
        struct ConnectedBit
        {
            std::string net;
            char constant = 0;
        };

        // Fits `bits` to `width` as Verilog does, aligned at the least
        // significant (last) bit. Bits added on the left are unconnected.
        void fit_width(std::vector<ConnectedBit> &bits, size_t width)
        {
            if (bits.size() > width)
                bits.erase(bits.begin(), bits.end() - std::ptrdiff_t(width));
            else
                bits.insert(bits.begin(), width - bits.size(), ConnectedBit{});
        }

        // Splits a connection's elaborated expression into bits.
        class ConnectionBits
        {
        public:
            ConnectionBits(const slang::ast::Scope &scope, const slang::SourceManager &source_manager)
                : scope_(scope), source_manager_(source_manager) {}

            // Appends the bits of `expression`, leftmost first. False with
            // error() set if any of it can't be represented.
            bool append(const slang::ast::Expression &expression, std::vector<ConnectedBit> &out)
            {
                using slang::ast::ExpressionKind;
                switch (expression.kind)
                {
                // An output or inout port's connection is an assignment to
                // the connected signal, its left-hand side.
                case ExpressionKind::Assignment:
                    return append(expression.as<slang::ast::AssignmentExpression>().left(), out);
                case ExpressionKind::NamedValue:
                case ExpressionKind::HierarchicalValue:
                case ExpressionKind::ElementSelect:
                {
                    const std::optional<Reference> reference = resolve(expression);
                    if (!reference)
                        return append_unnamed_select(expression, out);
                    return append_reference(expression, *reference, out);
                }
                case ExpressionKind::RangeSelect:
                    return append_range(expression.as<slang::ast::RangeSelectExpression>(), out);
                case ExpressionKind::Concatenation:
                    for (const auto *operand : expression.as<slang::ast::ConcatenationExpression>().operands())
                        if (!operand->type->isVoid() && !append(*operand, out)) // void: a replication of zero
                            return false;
                    return true;
                case ExpressionKind::Replication:
                {
                    const auto &replication = expression.as<slang::ast::ReplicationExpression>();
                    const std::optional<int> count = evaluate_index(replication.count());
                    std::vector<ConnectedBit> bits;
                    if (!count)
                        return fail(expression);
                    if (!append(replication.concat(), bits))
                        return false;
                    for (int i = 0; i < *count; ++i)
                        out.insert(out.end(), bits.begin(), bits.end());
                    return true;
                }
                case ExpressionKind::Conversion:
                    return append_conversion(expression.as<slang::ast::ConversionExpression>(), out);
                case ExpressionKind::Invalid:
                {
                    // slang has reported why. What it names is still
                    // connected: an inout port on a variable, say, or tied
                    // to a constant.
                    const auto *child = expression.as<slang::ast::InvalidExpression>().child;
                    if (child)
                        return append(*child, out);
                    if (error_.empty())
                        error_ = "its expression has the error reported above";
                    return false;
                }
                default:
                    return append_constant(expression, out);
                }
            }

            const std::string &error() const { return error_; }

        private:
            // A net or variable, or an element of one: the start of its
            // bits' names, and its type.
            struct Reference
            {
                std::string name;
                const slang::ast::Type *type;
            };

            bool fail(const slang::ast::Expression &expression)
            {
                if (error_.empty())
                    error_ = fmt::format("'{}' is not a net, a constant, or a constant select or concatenation of them",
                                         source_text(source_manager_, expression.sourceRange));
                return false;
            }

            slang::ConstantValue evaluate(const slang::ast::Expression &expression) const
            {
                if (const auto *constant = expression.getConstant())
                    return *constant;
                slang::ast::EvalContext context(slang::ast::ASTContext(scope_, slang::ast::LookupLocation::max));
                return expression.eval(context);
            }

            std::optional<int> evaluate_index(const slang::ast::Expression &expression) const
            {
                const slang::ConstantValue value = evaluate(expression);
                return value.isInteger() ? value.integer().as<int>() : std::nullopt;
            }

            // Unset for anything else, with error_ set if it's a select
            // outside its signal's range.
            std::optional<Reference> resolve(const slang::ast::Expression &expression)
            {
                const auto *hierarchical = expression.as_if<slang::ast::HierarchicalValueExpression>();
                if (hierarchical || expression.kind == slang::ast::ExpressionKind::NamedValue)
                {
                    const slang::ast::ValueSymbol &symbol = hierarchical ? hierarchical->symbol : expression.as<slang::ast::NamedValueExpression>().symbol;
                    if (symbol.kind != slang::ast::SymbolKind::Net && symbol.kind != slang::ast::SymbolKind::Variable)
                        return std::nullopt;
                    // g[0].w is in this module; u.w, in another, isn't one of its nets.
                    if (hierarchical && module_scope(symbol.getParentScope()) != module_scope(&scope_))
                        return std::nullopt;
                    return Reference{name_in_module(symbol), &symbol.getType()};
                }
                if (expression.kind != slang::ast::ExpressionKind::ElementSelect)
                    return std::nullopt;
                const auto &select = expression.as<slang::ast::ElementSelectExpression>();
                std::optional<Reference> base = resolve(select.value());
                const std::optional<int> index = base ? evaluate_index(select.selector()) : std::nullopt;
                if (!index || !in_range(expression, *base->type, *index))
                    return std::nullopt;
                return Reference{fmt::format("{}[{}]", base->name, *index), expression.type};
            }

            bool in_range(const slang::ast::Expression &select, const slang::ast::Type &type, int index)
            {
                if (type.hasFixedRange() && type.getFixedRange().containsPoint(index))
                    return true;
                if (error_.empty())
                    error_ = fmt::format("'{}' selects a bit that doesn't exist", source_text(source_manager_, select.sourceRange));
                return false;
            }

            bool append_names(const slang::ast::Expression &expression, const std::string &name, const slang::ast::Type &type,
                              std::vector<ConnectedBit> &out)
            {
                std::vector<std::string> names;
                if (!append_bit_names(name, type, names))
                    return fail(expression);
                for (std::string &bit : names)
                    out.push_back({.net = std::move(bit)});
                return true;
            }

            bool append_reference(const slang::ast::Expression &expression, const Reference &reference, std::vector<ConnectedBit> &out)
            {
                if (reference.type->isScalar())
                {
                    out.push_back({.net = reference.name});
                    return true;
                }
                return append_names(expression, reference.name, *reference.type, out);
            }

            // The elements `select`, an element or range select, picks from
            // its value. Unset if they aren't constant or don't exist.
            std::optional<slang::ConstantRange> selected_range(const slang::ast::Expression &select)
            {
                std::optional<slang::ConstantRange> range;
                const slang::ast::Type *type = nullptr;
                if (const auto *element = select.as_if<slang::ast::ElementSelectExpression>())
                {
                    type = element->value().type;
                    if (const std::optional<int> index = evaluate_index(element->selector()))
                        range = slang::ConstantRange{*index, *index};
                }
                else
                {
                    const auto &ranged = select.as<slang::ast::RangeSelectExpression>();
                    type = ranged.value().type;
                    const std::optional<int> left = evaluate_index(ranged.left()), right = evaluate_index(ranged.right());
                    if (!left || !right || !type->hasFixedRange())
                        return std::nullopt;
                    if (ranged.getSelectionKind() == slang::ast::RangeSelectionKind::Simple)
                        range = slang::ConstantRange{*left, *right};
                    else
                        range = slang::ConstantRange::getIndexedRange(*left, *right, type->getFixedRange().isDescending(),
                                                                      ranged.getSelectionKind() == slang::ast::RangeSelectionKind::IndexedUp);
                }
                if (!range || !in_range(select, *type, range->left) || !in_range(select, *type, range->right))
                    return std::nullopt;
                return range;
            }

            // A constant, or a select from something that isn't itself a net
            // or an element of one, such as a part-select or a concatenation:
            // slang builds these for the nets of a `.name({a, b})` port.
            bool append_unnamed_select(const slang::ast::Expression &expression, std::vector<ConnectedBit> &out)
            {
                if (error_.empty() && append_value(evaluate(expression), out))
                    return true;
                const slang::ast::Expression *value = nullptr;
                if (const auto *element = expression.as_if<slang::ast::ElementSelectExpression>())
                    value = &element->value();
                else if (const auto *ranged = expression.as_if<slang::ast::RangeSelectExpression>())
                    value = &ranged->value();
                if (!error_.empty() || !value || value->kind == slang::ast::ExpressionKind::NamedValue)
                    return fail(expression);
                const std::optional<slang::ConstantRange> range = selected_range(expression);
                std::vector<ConnectedBit> bits;
                if (!range || !append(*value, bits))
                    return fail(expression);
                const slang::ConstantRange whole = value->type->getFixedRange();
                const size_t element_width = bits.size() / whole.width();
                const size_t first = size_t(std::abs(range->left - whole.left)) * element_width;
                const size_t last = (size_t(std::abs(range->right - whole.left)) + 1) * element_width;
                if (first >= last || last > bits.size())
                    return fail(expression);
                out.insert(out.end(), bits.begin() + std::ptrdiff_t(first), bits.begin() + std::ptrdiff_t(last));
                return true;
            }

            bool append_range(const slang::ast::RangeSelectExpression &select, std::vector<ConnectedBit> &out)
            {
                const std::optional<Reference> base = resolve(select.value());
                if (!base)
                    return append_unnamed_select(select, out);
                const std::optional<slang::ConstantRange> range = selected_range(select);
                if (!range)
                    return fail(select);
                const slang::ast::Type *element = base->type->getArrayElementType(); // null for a struct or integer
                const int step = range->left >= range->right ? -1 : 1;
                for (int index = range->left;; index += step)
                {
                    const std::string name = fmt::format("{}[{}]", base->name, index);
                    if (!element)
                        out.push_back({.net = name});
                    else if (!append_names(select, name, *element, out))
                        return false;
                    if (index == range->right)
                        return true;
                }
            }

            // A change of width: truncated on the left, or extended with the
            // sign bit or 0.
            bool append_conversion(const slang::ast::ConversionExpression &conversion, std::vector<ConnectedBit> &out)
            {
                if (append_value(evaluate(conversion), out))
                    return true;
                const slang::ast::Expression &operand = conversion.operand();
                std::vector<ConnectedBit> bits;
                if (!append(operand, bits))
                    return false;
                if (conversion.type->isIntegral() && operand.type->isIntegral())
                {
                    const size_t width = conversion.type->getBitWidth();
                    const ConnectedBit extension = operand.type->isSigned() && !bits.empty() ? bits.front() : ConnectedBit{.constant = '0'};
                    if (bits.size() < width)
                        bits.insert(bits.begin(), width - bits.size(), extension);
                    fit_width(bits, width);
                }
                else if (!conversion.type->isEquivalent(*operand.type))
                {
                    return fail(conversion);
                }
                out.insert(out.end(), bits.begin(), bits.end());
                return true;
            }

            static bool append_value(const slang::ConstantValue &value, std::vector<ConnectedBit> &out)
            {
                if (!value.isInteger())
                    return false;
                const slang::SVInt &integer = value.integer();
                for (int bit = int(integer.getBitWidth()) - 1; bit >= 0; --bit)
                    out.push_back({.constant = integer[bit].toChar()});
                return true;
            }

            bool append_constant(const slang::ast::Expression &expression, std::vector<ConnectedBit> &out)
            {
                return (error_.empty() && append_value(evaluate(expression), out)) || fail(expression);
            }

            const slang::ast::Scope &scope_;
            const slang::SourceManager &source_manager_;
            std::string error_;
        };

        // The names of `port`'s bits, leftmost first, each with its
        // direction. False for a port with no name or no bits: a null port,
        // an interface, or `module m({a, b})`.
        bool port_bits(const slang::ast::Symbol &port, std::vector<std::string> &names, std::vector<SignalDirection> &directions)
        {
            const std::string name(port.name);
            if (name.empty())
                return false;
            if (const auto *single = port.as_if<slang::ast::PortSymbol>())
            {
                if (!append_bit_names(name, single->getType(), names))
                    return false;
                directions.assign(names.size(), signal_direction_from_parser(single->direction));
                return true;
            }
            // `.name({a, b})`: a vector numbered down to 0.
            const auto *multi = port.as_if<slang::ast::MultiPortSymbol>();
            if (!multi || !multi->getType().isIntegral())
                return false;
            for (const slang::ast::PortSymbol *part : multi->ports)
                directions.insert(directions.end(), part->getType().getBitWidth(), signal_direction_from_parser(part->direction));
            for (size_t bit = directions.size(); bit-- > 0;)
                names.push_back(fmt::format("{}[{}]", name, bit));
            return true;
        }

        // Appends the nets inside the module that `port`'s bits are.
        bool append_internal_nets(const slang::ast::PortSymbol &port, ConnectionBits &reader, std::vector<ConnectedBit> &out)
        {
            if (const slang::ast::Expression *expression = port.getInternalExpr())
                return reader.append(*expression, out);
            std::vector<std::string> names;
            if (!port.internalSymbol || !append_bit_names(std::string(port.internalSymbol->name), port.getType(), names))
                return false;
            for (std::string &name : names)
                out.push_back({.net = std::move(name)});
            return true;
        }

        // A port that isn't one scalar or vector of its own name: it renames,
        // selects from or joins nets inside the module, or is an array.
        void populate_mapped_port(Root &root, SchematicId schematic_id, const slang::ast::InstanceBodySymbol &body,
                                  const slang::ast::Symbol &port, ConnectionErrors &errors)
        {
            const std::string name(port.name);
            ConnectionBits reader(body, errors.source_manager());
            std::vector<std::string> names;
            std::vector<SignalDirection> directions;
            std::vector<ConnectedBit> nets;
            bool ok = port_bits(port, names, directions);
            if (const auto *multi = port.as_if<slang::ast::MultiPortSymbol>(); ok && multi)
                ok = std::ranges::all_of(multi->ports, [&](const slang::ast::PortSymbol *part) { return append_internal_nets(*part, reader, nets); });
            else if (ok)
                ok = append_internal_nets(port.as<slang::ast::PortSymbol>(), reader, nets);
            if (!ok || nets.size() != names.size())
            {
                errors.add(port.location, fmt::format("module {}: port {} can't be read{}{}", body.name, name.empty() ? "with no name" : name,
                                                      reader.error().empty() ? "" : ": ", reader.error()));
                return;
            }

            std::optional<int> msb, lsb;
            if (const auto *single = port.as_if<slang::ast::PortSymbol>())
                bit_range_from_type(single->getType(), msb, lsb);
            else
                msb = int(names.size()) - 1, lsb = 0;
            const bool vector = msb && lsb && size_t(std::abs(*msb - *lsb)) + 1 == names.size();
            const PortBusId bus_id = vector ? get_or_create_port_bus(root, schematic_id, name, *msb, *lsb) : PortBusId{};
            for (size_t i = 0; i < names.size(); ++i)
            {
                const NetId net_id = nets[i].net.empty() ? NetId{} : get_or_create_net(root, schematic_id, nets[i].net);
                if (vector)
                    get_or_create_bus_bit_port(root, schematic_id, name, *msb >= *lsb ? *msb - int(i) : *msb + int(i), bus_id, directions[i], net_id);
                else
                    get_or_create_port(root, schematic_id, names[i], directions[i], net_id);
            }
        }

        // Whether a port is a scalar or one-dimensional vector on the net of
        // its own name.
        bool is_plain_port(const slang::ast::PortSymbol &port)
        {
            if (port.getInternalExpr() || !port.internalSymbol || port.internalSymbol->name != port.name)
                return false;
            const slang::ast::Type &type = port.getType();
            if (type.isFloating())
                return true;
            return type.isIntegral() && (type.isScalar() || type.getFixedRange().width() == type.getBitWidth());
        }

        void populate_ports(Root &root, SchematicId schematic_id, const slang::ast::InstanceBodySymbol &body, ConnectionErrors &errors)
        {
            for (const auto *port_symbol : body.getPortList())
            {
                const auto *single = port_symbol->as_if<slang::ast::PortSymbol>();
                if (single && single->isNullPort)
                    continue; // connects to nothing inside the module
                if (!single || !is_plain_port(*single))
                {
                    populate_mapped_port(root, schematic_id, body, *port_symbol, errors);
                    continue;
                }

                const auto &port = *single;
                std::optional<int> msb, lsb;
                bit_range_from_type(port.getType(), msb, lsb);

                const std::string name(port.name);
                const SignalDirection direction = signal_direction_from_parser(port.direction);

                if (msb.has_value() && lsb.has_value())
                {
                    // A multi-bit port has no Port/Net object of its own -
                    // it's fully replaced by one Port+Net per bit, named
                    // with the DEF-style bracketed form ("address[7]") so
                    // DEF hierarchical name matching needs zero bit-
                    // select-aware logic (see schema.py's own PortBus/
                    // NetBus comment). NetBus is created first, same
                    // "reference created before the thing that points at
                    // it" convention the single-Net-per-port case below
                    // already used.
                    const NetBusId net_bus_id = get_or_create_net_bus(root, schematic_id, name, *msb, *lsb);
                    const PortBusId port_bus_id = get_or_create_port_bus(root, schematic_id, name, *msb, *lsb);
                    const int lo = std::min(*msb, *lsb);
                    const int hi = std::max(*msb, *lsb);
                    for (int bit = lo; bit <= hi; ++bit)
                    {
                        const NetId net_id = get_or_create_bus_bit_net(root, schematic_id, name, bit, net_bus_id);
                        get_or_create_bus_bit_port(root, schematic_id, name, bit, port_bus_id, direction, net_id);
                    }
                }
                else
                {
                    // Scalar (1-bit) port - unchanged from before bus
                    // splitting existed. Verilog gives every port an
                    // implicit net of the same name - created first so the
                    // Port record below can reference it directly
                    // (Port.net, not the other way around - Net has no
                    // back-reference to any Pin/Port, matching Pin.net's
                    // own shape uniformly for every connection endpoint).
                    const NetId net_id = get_or_create_net(root, schematic_id, name);
                    get_or_create_port(root, schematic_id, name, direction, net_id);
                }
            }
        }

        void set_pin_connection(Root &root, SchematicId schematic_id, PinData &pin_data, const ConnectedBit &bit)
        {
            if (!bit.net.empty())
                pin_data.net = get_or_create_net(root, schematic_id, bit.net);
            else if (bit.constant)
                pin_data.raw_expression = fmt::format("1'b{}", bit.constant);
        }

        // One Pin per bit of each port, named as the port's own bits are
        // (populate_ports), so the two match by name across the hierarchy.
        void populate_pins(Root &root, InstanceId instance_id, SchematicId parent_schematic_id,
                            const slang::ast::InstanceSymbol &instance, ConnectionErrors &errors)
        {
            // slang connects each net of a `.name({a, b})` port separately:
            // the bits of `name` each one is.
            struct Part
            {
                std::string_view port;
                std::vector<std::string> names;
                std::vector<SignalDirection> directions;
            };
            std::unordered_map<const slang::ast::Symbol *, Part> parts;
            for (const slang::ast::Symbol *port : instance.body.getPortList())
            {
                const auto *multi = port->as_if<slang::ast::MultiPortSymbol>();
                std::vector<std::string> names;
                std::vector<SignalDirection> directions;
                if (!multi || !port_bits(*multi, names, directions))
                    continue;
                size_t first = 0;
                for (const slang::ast::PortSymbol *part : multi->ports)
                {
                    const size_t end = first + part->getType().getBitWidth();
                    parts[part] = {multi->name,
                                   {names.begin() + std::ptrdiff_t(first), names.begin() + std::ptrdiff_t(end)},
                                   {directions.begin() + std::ptrdiff_t(first), directions.begin() + std::ptrdiff_t(end)}};
                    first = end;
                }
            }

            for (const auto *connection : instance.getPortConnections())
            {
                std::vector<std::string> names;
                std::vector<SignalDirection> directions;
                std::string_view port_name = connection->port.name;
                if (const auto part = parts.find(&connection->port); part != parts.end())
                {
                    port_name = part->second.port;
                    names = part->second.names;
                    directions = part->second.directions;
                }
                else if (!port_bits(connection->port, names, directions))
                    continue; // null, or populate_ports reports it
                const slang::ast::Expression *expression = connection->getExpression();
                std::vector<ConnectedBit> bits;
                if (expression)
                {
                    ConnectionBits reader(*instance.getParentScope(), errors.source_manager());
                    // One that doesn't fit an array says nothing of which
                    // instance gets which bits.
                    const bool unsplit = expression->bad() && !instance.arrayPath.empty();
                    if (unsplit || !reader.append(*expression, bits))
                    {
                        errors.add(expression->sourceRange.start() ? expression->sourceRange.start() : instance.location,
                                   fmt::format("instance {}: port {} can't be connected: {}", name_in_module(instance), port_name,
                                               unsplit ? "it doesn't fit the instance array, as reported above" : reader.error()));
                        continue;
                    }
                }
                fit_width(bits, names.size());
                for (size_t i = 0; i < names.size(); ++i)
                {
                    PinData pin_data{.instance = instance_id, .name = std::move(names[i]), .direction = directions[i]};
                    set_pin_connection(root, parent_schematic_id, pin_data, bits[i]);
                    // A number of the port's own width is kept as written.
                    if (names.size() == 1 && bits[i].constant && expression->kind != slang::ast::ExpressionKind::Conversion && expression->syntax)
                        if (std::string text = literal_text(*expression->syntax); !text.empty())
                            pin_data.raw_expression = std::move(text);
                    create_pin_or_warn(root, pin_data);
                }
            }
        }

        // A leaf cell as its taken instances (leaf_instances.hpp) see it.
        struct LeafCell
        {
            DesignId design;
            std::vector<std::string> ports;
            std::vector<SignalDirection> directions;
        };

        // populate_pins for a taken instance.
        void populate_leaf_pins(Root &root, InstanceId instance_id, SchematicId parent_schematic_id, const LeafCell &cell,
                                const slang::syntax::HierarchicalInstanceSyntax &instance)
        {
            for (size_t i = 0; i < cell.ports.size(); ++i)
            {
                PinData pin_data{.instance = instance_id, .name = cell.ports[i], .direction = cell.directions[i]};
                if (const auto *connection = find_connection(instance, cell.ports[i]))
                {
                    const LeafConnection to = read_leaf_connection(*connection);
                    set_pin_connection(root, parent_schematic_id, pin_data, {.net = to.net, .constant = to.constant});
                }
                create_pin_or_warn(root, pin_data);
            }
        }

        bool is_identifier_char(char c, bool first)
        {
            return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$' ||
                   (!first && std::isdigit(static_cast<unsigned char>(c)));
        }

        bool is_identifier(const std::string &text)
        {
            if (text.empty() || !is_identifier_char(text[0], true))
                return false;
            for (size_t i = 1; i < text.size(); ++i)
                if (!is_identifier_char(text[i], false))
                    return false;
            return true;
        }

        // Classifies a connection's value from its verbatim source text, as
        // read_rtl has no elaborated Expression: a bare identifier, or
        // identifier[digits] (a literal bit-select; a parameter-driven index
        // is not evaluated). Anything else falls back to raw_expression.
        //
        // Peels trailing "[digits]" groups one at a time off `text` (e.g.
        // "block_reg[0][31]" peels to base "block_reg" plus indices
        // ["0","31"], in original left-to-right order - a single-index
        // bus bit-select like "address[3]" is just the one-group case of
        // the same loop). Stops as soon as a trailing group isn't purely
        // numeric, writing whatever's left (possibly all of `text`, if no
        // group peeled at all) into `remainder`.
        std::vector<std::string> peel_trailing_bracket_indices(std::string_view text, std::string &remainder)
        {
            std::vector<std::string> indices;
            remainder = std::string(text);
            while (!remainder.empty() && remainder.back() == ']')
            {
                const size_t bracket = remainder.rfind('[');
                if (bracket == std::string::npos)
                    break;
                const std::string index_part = remainder.substr(bracket + 1, remainder.size() - bracket - 2);
                const bool index_is_numeric =
                    !index_part.empty() &&
                    std::all_of(index_part.begin(), index_part.end(),
                                [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
                if (!index_is_numeric)
                    break;
                indices.push_back(index_part);
                remainder = remainder.substr(0, bracket);
            }
            std::reverse(indices.begin(), indices.end());
            return indices;
        }

        void classify_simple_connection_text(Root &root, SchematicId schematic_id, PinData &pin_data,
                                              const std::string &text)
        {
            if (is_identifier(text))
            {
                pin_data.net = get_or_create_net(root, schematic_id, text);
                return;
            }

            // A Verilog escaped identifier (`\name `, terminated by
            // whitespace per IEEE 1800 - needed since a plain identifier
            // can't contain '['/']' at all, the common case for a
            // synthesizer-flattened unpacked-array-element name),
            // optionally followed by a real bit-select on that (now
            // vector-typed) escaped name - e.g. `\block_reg[0] [31]`,
            // confirmed verbatim against real synthesized Verilog output,
            // not hypothetical. The escaped name's own brackets are kept
            // literally (dropping only the leading backslash and
            // terminating whitespace), then any further bracket groups in
            // the trailer are peeled the same way as the plain-identifier
            // case below, reusing peel_trailing_bracket_indices.
            if (text.size() > 1 && text.front() == '\\')
            {
                const size_t ws = text.find_first_of(" \t\r\n", 1);
                if (ws == std::string::npos)
                {
                    // No embedded whitespace at all - the whole text
                    // (after the leading backslash) is the escaped name
                    // itself, with no further bit-select trailer. This is
                    // actually the common case: the identifier's own
                    // terminating whitespace is lexical trivia, excluded
                    // from a single token's own source range - it only
                    // shows up (handled below) when a genuine second
                    // token, like a following real bit-select, shares the
                    // wider connection expression's own source range.
                    pin_data.net = get_or_create_net(root, schematic_id, text.substr(1));
                    return;
                }
                else
                {
                    const std::string escaped_name = text.substr(1, ws - 1);
                    const size_t trailer_start = text.find_first_not_of(" \t\r\n", ws);
                    const std::string trailer =
                        trailer_start == std::string::npos ? std::string() : text.substr(trailer_start);

                    if (trailer.empty())
                    {
                        pin_data.net = get_or_create_net(root, schematic_id, escaped_name);
                        return;
                    }
                    std::string remainder;
                    const auto indices = peel_trailing_bracket_indices(trailer, remainder);
                    if (!indices.empty() && remainder.empty())
                    {
                        std::string name = escaped_name;
                        for (const auto &index : indices)
                            name += "[" + index + "]";
                        pin_data.net = get_or_create_net(root, schematic_id, name);
                        return;
                    }
                }
            }
            else
            {
                std::string remainder;
                const auto indices = peel_trailing_bracket_indices(text, remainder);
                if (!indices.empty() && is_identifier(remainder))
                {
                    // That bit's own Net (e.g. "address[3]").
                    std::string name = remainder;
                    for (const auto &index : indices)
                        name += "[" + index + "]";
                    pin_data.net = get_or_create_net(root, schematic_id, name);
                    return;
                }
            }

            // Not split into nets: without the ports' widths there's no
            // telling which bit goes where. read_rtl warns about it.
            pin_data.raw_expression = text;
        }

        // The parameter values `instance`, of an undefined cell, is given, as
        // Instance.parameters has them. One given by position is `$param<N>`.
        std::vector<std::string> undefined_cell_parameters(const slang::ast::UninstantiatedDefSymbol &instance, ConnectionErrors &errors)
        {
            const auto *syntax = instance.getSyntax();
            const auto *instantiation = syntax && syntax->parent ? syntax->parent->as_if<slang::syntax::HierarchyInstantiationSyntax>() : nullptr;
            if (!instantiation || !instantiation->parameters)
                return {};
            std::vector<std::string> parameters;
            size_t position = 0;
            for (const slang::syntax::ParamAssignmentSyntax *assignment : instantiation->parameters->parameters)
            {
                std::string name = fmt::format("$param{}", position++);
                const slang::syntax::ExpressionSyntax *value = nullptr;
                if (const auto *named = assignment->as_if<slang::syntax::NamedParamAssignmentSyntax>())
                {
                    name = std::string(named->name.valueText());
                    value = named->expr;
                    if (!value)
                        continue; // `.W()`: the default
                }
                else
                {
                    value = &*assignment->as<slang::syntax::OrderedParamAssignmentSyntax>().expr;
                }
                std::string text = literal_text(*value);
                if (text.empty())
                {
                    // It can name parameters of the module around it, which
                    // the database doesn't have.
                    const slang::ast::ASTContext context(*instance.getParentScope(), slang::ast::LookupLocation::after(instance));
                    const slang::ast::Expression &expression = slang::ast::Expression::bind(*value, context);
                    slang::ast::EvalContext eval(context);
                    if (const slang::ConstantValue constant = expression.bad() ? slang::ConstantValue{} : expression.eval(eval))
                        text = constant_text(constant);
                }
                if (text.empty())
                    errors.add(value->sourceRange().start(), fmt::format("instance {}: the value of parameter {} is not a constant", name_in_module(instance), name));
                parameters.push_back(parameter_entry(name, text));
            }
            return parameters;
        }

        // The expression a connection to an undefined cell is, or null for
        // a sequence or property.
        const slang::syntax::ExpressionSyntax *connection_expression(const slang::syntax::PropertyExprSyntax &property)
        {
            if (property.kind != slang::syntax::SyntaxKind::SimplePropertyExpr)
                return nullptr;
            const auto &sequence = *property.as<slang::syntax::SimplePropertyExprSyntax>().expr;
            if (sequence.kind != slang::syntax::SyntaxKind::SimpleSequenceExpr)
                return nullptr;
            const auto &simple = sequence.as<slang::syntax::SimpleSequenceExprSyntax>();
            return simple.repetition ? nullptr : &*simple.expr;
        }

        // Why `symbol` is an instance array that can't be read, or empty.
        std::string_view unreadable_array(const slang::ast::Symbol &symbol)
        {
            if (const auto *array = symbol.as_if<slang::ast::InstanceArraySymbol>())
            {
                if (array->elements.empty())
                    return "its range has the error reported above";
                const slang::ast::Symbol *element = array->elements.front();
                if (const auto *inner = element->as_if<slang::ast::InstanceArraySymbol>(); inner && !inner->elements.empty())
                {
                    while (inner && !inner->elements.empty())
                    {
                        element = inner->elements.front();
                        inner = element->as_if<slang::ast::InstanceArraySymbol>();
                    }
                    // Gates are left out, whatever their array.
                    if (element->kind != slang::ast::SymbolKind::PrimitiveInstance)
                        return "it has more than one dimension";
                }
            }
            else if (symbol.kind == slang::ast::SymbolKind::UninstantiatedDef)
            {
                const auto *syntax = symbol.getSyntax() ? symbol.getSyntax()->as_if<slang::syntax::HierarchicalInstanceSyntax>() : nullptr;
                if (syntax && syntax->decl && !syntax->decl->dimensions.empty())
                    return "its cell has no module or LEF cell to say how connections are split. Read its LEF first, or give it a module";
            }
            return {};
        }

        // Pin population for an undefined leaf cell (a standard cell like
        // BUF_X1, never defined in the files given to read_netlist - only
        // LEF defines it physically). A synthesized netlist can be almost
        // entirely such instances. slang's own getPortConnections() gives
        // no usable expression for them, so each one is bound here from its
        // syntax. The cell's ports aren't known, so only one-bit connections
        // can be: naming the bits of a wider one would be a guess.
        void populate_pins_for_uninstantiated(Root &root, InstanceId instance_id, SchematicId parent_schematic_id,
                                               const slang::ast::UninstantiatedDefSymbol &instance, ConnectionErrors &errors)
        {
            const auto *syn = instance.getSyntax();
            if (!syn || syn->kind != slang::syntax::SyntaxKind::HierarchicalInstance)
                return; // no usable syntax to recover connections from - leave this instance pinless rather than guess

            const slang::ast::Scope &scope = *instance.getParentScope();
            const auto &hierarchical_instance = syn->as<slang::syntax::HierarchicalInstanceSyntax>();
            size_t positional_index = 0;
            for (const auto *connection : hierarchical_instance.connections)
            {
                PinData pin_data{.instance = instance_id};
                const slang::syntax::PropertyExprSyntax *value_node = nullptr;
                std::string_view identifier; // the connection, when it's only a name

                if (connection->kind == slang::syntax::SyntaxKind::NamedPortConnection)
                {
                    const auto &named = connection->as<slang::syntax::NamedPortConnectionSyntax>();
                    pin_data.name = std::string(named.name.valueText());
                    value_node = named.expr;
                    if (!value_node && !named.openParen)
                        identifier = named.name.valueText(); // `.A` means `.A(A)`
                }
                else if (connection->kind == slang::syntax::SyntaxKind::OrderedPortConnection)
                {
                    const auto &ordered = connection->as<slang::syntax::OrderedPortConnectionSyntax>();
                    // No real port list exists for an undefined module to
                    // resolve a position against (unlike read_rtl's own
                    // ports_by_module, built from real ANSI port headers) -
                    // always the "$pos<N>" fallback here.
                    pin_data.name = fmt::format("$pos{}", positional_index);
                    value_node = ordered.expr;
                    ++positional_index;
                }
                else if (connection->kind == slang::syntax::SyntaxKind::WildcardPortConnection)
                {
                    errors.add(connection->sourceRange().start(),
                               fmt::format("instance {}: .* can't be connected: cell {} has no module or LEF cell to say what its ports are",
                                           instance.name, instance.definitionName));
                    continue;
                }
                else
                {
                    ++positional_index; // an empty position
                    continue;
                }

                const auto fail = [&](const std::string &why)
                {
                    errors.add(connection->sourceRange().start(),
                               fmt::format("instance {}: port {} can't be connected: {}", name_in_module(instance), pin_data.name, why));
                };
                const slang::syntax::ExpressionSyntax *syntax = value_node ? connection_expression(*value_node) : nullptr;
                if (syntax && syntax->kind == slang::syntax::SyntaxKind::IdentifierName)
                    identifier = syntax->as<slang::syntax::IdentifierNameSyntax>().identifier.valueText();

                std::vector<ConnectedBit> bits;
                ConnectionBits reader(scope, errors.source_manager());
                bool ok = true;
                if (!identifier.empty())
                {
                    const slang::ast::Symbol *symbol = slang::ast::Lookup::unqualified(scope, identifier);
                    std::vector<std::string> names;
                    if (symbol && (symbol->kind == slang::ast::SymbolKind::Net || symbol->kind == slang::ast::SymbolKind::Variable) &&
                        append_bit_names(name_in_module(*symbol), symbol->as<slang::ast::ValueSymbol>().getType(), names))
                    {
                        for (std::string &name : names)
                            bits.push_back({.net = std::move(name)});
                    }
                    else if (!syntax)
                    {
                        fail(fmt::format("there is no net {}", identifier));
                        continue;
                    }
                }
                if (bits.empty() && syntax)
                    ok = reader.append(slang::ast::Expression::bind(
                                           *syntax, slang::ast::ASTContext(scope, slang::ast::LookupLocation::after(instance),
                                                                           slang::ast::ASTFlags::NonProcedural)),
                                       bits);
                else if (value_node && !syntax)
                    ok = false;

                if (!ok)
                {
                    fail(reader.error().empty() ? "it is not an expression" : reader.error());
                    continue;
                }
                const bool constant = !bits.empty() && std::ranges::all_of(bits, [](const ConnectedBit &bit) { return bit.constant != 0; });
                if (constant)
                {
                    // Of anything but a number, such as a parameter of the
                    // module around it, the value.
                    std::string text = literal_text(*syntax);
                    if (text.empty())
                    {
                        text = fmt::format("{}'b", bits.size());
                        for (const ConnectedBit &bit : bits)
                            text += bit.constant;
                    }
                    pin_data.raw_expression = std::move(text);
                }
                else if (bits.size() > 1)
                {
                    fail(fmt::format("cell {} has no module or LEF cell to say how its {} bits are numbered. Read its LEF first, or give it a module",
                                     instance.definitionName, bits.size()));
                    continue;
                }
                else if (!bits.empty())
                    set_pin_connection(root, parent_schematic_id, pin_data, bits.front());
                create_pin_or_warn(root, pin_data);
            }
        }
    }

    namespace
    {
        // Joins a Schematic's Nets by joined_to.
        class NetJoiner
        {
        public:
            NetJoiner(Root &root, SchematicId schematic_id) : root_(root), schematic_id_(schematic_id) {}

            // Records that `net` is the same signal as `source`, which
            // drives it. A net already joined keeps that, and the end of its
            // chain is joined instead; nets already one signal are left
            // alone, so chains never loop.
            void join(NetId net, NetId source)
            {
                const NetId from = last(net), to = last(source);
                if (from == to)
                    return;
                root_.update_net(from, schematic_id_, std::nullopt, std::optional<NetId>(source), std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                last_.insert_or_assign(from.index, to);
            }

        private:
            // The last Net along `net`'s joined_to chain. Each step shortens
            // the way there, so a long chain isn't walked again and again.
            NetId last(NetId net)
            {
                for (auto it = last_.find(net.index); it != last_.end(); it = last_.find(net.index))
                {
                    if (const auto next = last_.find(it->second.index); next != last_.end())
                        it->second = next->second;
                    net = it->second;
                }
                return net;
            }

            Root &root_;
            SchematicId schematic_id_;
            std::unordered_map<std::uint32_t, NetId> last_; // by Net index: a Net further along its chain
        };

        // What a netlist read says about its assigns once it's done.
        struct AssignReport
        {
            ShownItems logic, gates, blocks, kinds, cells;
            ShownItems models; // modules with logic or gates but no instances

            static constexpr std::string_view kLogic = "assign(s) of logic", kGates = "built-in gate(s) or UDP(s)",
                                              kBlocks = "always or initial block(s) or alias(es)", kKinds = "net(s) of a kind other than wire";

            void warn(bool any_instance, std::vector<std::string> &messages) const
            {
                if (!any_instance)
                    models.warn("module(s) with only logic or built-in gates, which aren't read, and no instances were read", messages);
                gates.warn(fmt::format("{} left out, as they are instances of no cell", kGates), messages);
                logic.warn(fmt::format("{} left out, as only a net can be joined to a net", kLogic), messages);
                blocks.warn(fmt::format("{} left out", kBlocks), messages);
                kinds.warn(fmt::format("{} read as wires", kKinds), messages);
                cells.warn("module(s) join nets by assign but have no instances, so an instance of one is a cell and signals don't connect through it",
                           messages);
            }
        };

        // What a net of `kind` is called if it doesn't act as a wire, else empty.
        std::string_view special_kind(slang::ast::NetType::NetKind kind)
        {
            using slang::ast::NetType;
            switch (kind)
            {
            case NetType::WAnd:
                return "wand";
            case NetType::WOr:
                return "wor";
            case NetType::TriAnd:
                return "triand";
            case NetType::TriOr:
                return "trior";
            case NetType::Tri0:
                return "tri0";
            case NetType::Tri1:
                return "tri1";
            case NetType::TriReg:
                return "trireg";
            case NetType::UserDefined:
                return "nettype";
            default:
                return {};
            }
        }

        // Joins the nets of `assign y = a`, bit by bit, and ties those of
        // `assign y = 1'b0`. Both Nets of a join stay, so either name still
        // finds the signal. What is neither goes into Schematic.left_out.
        // `self_joined` gets the names of nets assigned to one of the same
        // name: `assign w[0] = \w[0] ;`.
        void populate_assigns(Root &root, SchematicId schematic_id, const slang::ast::InstanceBodySymbol &body, const std::string &design_name,
                              const slang::SourceManager &source_manager, AssignReport &report, std::unordered_set<std::string> &self_joined)
        {
            // Without instances the module is a cell's model: its logic is
            // what the cell does, not wiring.
            const bool is_cell = root.get_schematic_instances(schematic_id).empty();
            NetJoiner joiner(root, schematic_id);
            bool joins = false;
            ShownItems logic, gates, blocks, kinds; // this module's
            const auto leave_out = [&](ShownItems &own, ShownItems &all, const std::string &item)
            {
                own.add(item);
                if (!is_cell)
                    all.add(fmt::format("{}: {}", design_name, item));
            };
            const auto join = [&](const std::vector<ConnectedBit> &left, std::vector<ConnectedBit> right)
            {
                fit_width(right, left.size());
                for (size_t i = 0; i < left.size(); ++i)
                {
                    if (left[i].net.empty())
                        continue;
                    if (right[i].constant)
                        root.get_net(get_or_create_net(root, schematic_id, left[i].net))->constant = logic_value(right[i].constant);
                    if (right[i].net.empty())
                        continue;
                    if (left[i].net == right[i].net)
                        self_joined.insert(left[i].net);
                    joiner.join(get_or_create_net(root, schematic_id, left[i].net), get_or_create_net(root, schematic_id, right[i].net));
                    joins = true;
                }
            };
            for_each_member(body, [&](const slang::ast::Symbol &member)
                            {
                if (const auto *net = member.as_if<slang::ast::NetSymbol>())
                    if (const std::string_view kind = special_kind(net->netType.netKind); !kind.empty())
                        leave_out(kinds, report.kinds, fmt::format("{} {}", kind, name_in_module(*net)));
                ConnectionBits reader(body, source_manager);
                std::vector<ConnectedBit> left, right;
                const slang::ast::Expression *value = nullptr;
                std::string text;
                bool ok = true;
                if (const auto *assign = member.as_if<slang::ast::ContinuousAssignSymbol>())
                {
                    const slang::ast::Expression *expression = &assign->getAssignment();
                    if (const auto *invalid = expression->as_if<slang::ast::InvalidExpression>(); invalid && invalid->child)
                        expression = invalid->child; // slang has reported why
                    text = source_text(source_manager, expression->sourceRange);
                    const auto *assignment = expression->as_if<slang::ast::AssignmentExpression>();
                    ok = assignment && reader.append(assignment->left(), left);
                    value = ok ? &assignment->right() : nullptr;
                }
                else if (const auto *net = member.as_if<slang::ast::NetSymbol>(); net && net->getInitializer())
                {
                    value = net->getInitializer();
                    text = fmt::format("{} = {}", name_in_module(*net), source_text(source_manager, value->sourceRange));
                    std::vector<std::string> names;
                    ok = append_bit_names(name_in_module(*net), net->getType(), names);
                    for (std::string &name : names)
                        left.push_back({.net = std::move(name)});
                }
                else if (const auto *variable = member.as_if<slang::ast::VariableSymbol>(); variable && variable->getInitializer())
                {
                    leave_out(logic, report.logic, fmt::format("{} = {}", name_in_module(*variable), source_text(source_manager, variable->getInitializer()->sourceRange)));
                    return;
                }
                else
                {
                    const size_t line = source_manager.getLineNumber(member.location);
                    if (const auto *gate = member.as_if<slang::ast::PrimitiveInstanceSymbol>())
                    {
                        const std::string name = name_in_module(*gate);
                        leave_out(gates, report.gates, fmt::format("{}{}{}", gate->primitiveType.name, name.empty() ? "" : " ", name));
                    }
                    else if (const auto *block = member.as_if<slang::ast::ProceduralBlockSymbol>())
                        leave_out(blocks, report.blocks,
                                  fmt::format("{} on line {}", block->procedureKind == slang::ast::ProceduralBlockKind::Initial ? "initial" : "always", line));
                    else if (member.kind == slang::ast::SymbolKind::NetAlias)
                        leave_out(blocks, report.blocks, fmt::format("alias on line {}", line));
                    return;
                }
                if (ok && value && reader.append(*value, right))
                {
                    join(left, std::move(right));
                    return;
                }
                leave_out(logic, report.logic, text); });
            if (joins && is_cell)
                report.cells.add(design_name);
            if (is_cell && logic.count + gates.count + blocks.count > 0)
                report.models.add(design_name);

            std::vector<std::string> left_out;
            for (const std::string &line : {logic.line(AssignReport::kLogic), gates.line(AssignReport::kGates), blocks.line(AssignReport::kBlocks),
                                            kinds.line(AssignReport::kKinds)})
                if (!line.empty())
                    left_out.push_back(line);
            if (!left_out.empty())
                root.get_schematic(schematic_id)->left_out = fmt::format("{}", fmt::join(left_out, "; "));
        }

        // Whether `type` is one vector of single bits.
        bool is_plain_vector(const slang::ast::Type &type)
        {
            return type.isIntegral() && !type.isScalar() && type.getFixedRange().width() == type.getBitWidth();
        }

        // Whether a signal of type `type` has an element [indices...].
        bool has_element(const slang::ast::Type &type, const std::vector<std::string> &indices)
        {
            const slang::ast::Type *element = &type;
            for (const std::string &text : indices)
            {
                int index = 0;
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), index);
                if (error != std::errc{} || end != text.data() + text.size() || std::to_string(index) != text || !element || element->isScalar() ||
                    !element->hasFixedRange() || !element->getFixedRange().containsPoint(index))
                    return false;
                element = element->getArrayElementType(); // null for a bit of a struct or integer
            }
            return true;
        }

        // An escaped name can spell another net's bit, or a net of a generate
        // block: \w[0] and bit 0 of w are two nets to Verilog, but one name
        // here. That is an error unless they are assigned to each other.
        class NameClashes
        {
        public:
            void add(const slang::ast::ValueSymbol &symbol, const std::string &name)
            {
                const bool has_parts = !symbol.getType().isScalar() || name != symbol.name;
                const bool taken = has_parts && !parts_.try_emplace(name, &symbol).second;
                if (taken || symbol.name.find_first_of("[.") != std::string_view::npos)
                    escaped_.emplace_back(&symbol, name);
            }

            void report(const std::unordered_set<std::string> &self_joined, ConnectionErrors &errors) const
            {
                if (parts_.empty())
                    return;
                for (const auto &[symbol, name] : escaped_)
                {
                    std::string rest = name;
                    std::vector<std::string> indices;
                    for (;;)
                    {
                        if (const auto it = parts_.find(rest); it != parts_.end() && it->second != symbol && has_element(it->second->getType(), indices))
                        {
                            report(*symbol, name, *it->second, self_joined, errors);
                            break;
                        }
                        const size_t bracket = rest.empty() || rest.back() != ']' ? std::string::npos : rest.rfind('[');
                        if (bracket == std::string::npos)
                            break;
                        indices.insert(indices.begin(), rest.substr(bracket + 1, rest.size() - bracket - 2));
                        rest.resize(bracket);
                    }
                }
            }

        private:
            static void report(const slang::ast::ValueSymbol &symbol, const std::string &name, const slang::ast::ValueSymbol &other,
                               const std::unordered_set<std::string> &self_joined, ConnectionErrors &errors)
            {
                std::vector<std::string> bits;
                if (append_bit_names(name, symbol.getType(), bits) && std::ranges::all_of(bits, [&](const std::string &bit) { return self_joined.contains(bit); }))
                    return;
                errors.add(symbol.location, fmt::format("net \\{} would be one net with part of {}, declared on line {}, as both are named {} here. Rename one of them",
                                                        symbol.name, name_in_module(other), errors.source_manager().getLineNumber(other.location), name));
            }

            std::unordered_map<std::string, const slang::ast::ValueSymbol *> parts_; // nets with parts, or in a block
            std::vector<std::pair<const slang::ast::ValueSymbol *, std::string>> escaped_;
        };

        // Gives the Nets that are bits of a vector declared in the module
        // their NetBus, and reports names that clash. Ports have theirs.
        void populate_net_buses(Root &root, SchematicId schematic_id, const slang::ast::InstanceBodySymbol &body,
                                const std::unordered_set<std::string> &self_joined, ConnectionErrors &errors)
        {
            NameClashes clashes;
            for_each_member(body, [&](const slang::ast::Symbol &member)
                            {
                if (member.kind != slang::ast::SymbolKind::Net && member.kind != slang::ast::SymbolKind::Variable)
                    return;
                const auto &symbol = member.as<slang::ast::ValueSymbol>();
                const std::string name = name_in_module(symbol);
                clashes.add(symbol, name);
                const slang::ast::Type &type = symbol.getType();
                if (!is_plain_vector(type) || root.get_net_bus_by_name(schematic_id, name).valid())
                    return;
                const slang::ConstantRange range = type.getFixedRange();
                NetBusId bus; // made for its first bit that something connects to
                for (int bit = range.lower(); bit <= range.upper(); ++bit)
                {
                    if (!root.get_net_by_name(schematic_id, fmt::format("{}[{}]", name, bit)).valid())
                        continue;
                    if (!bus.valid())
                        bus = get_or_create_net_bus(root, schematic_id, name, range.left, range.right);
                    get_or_create_bus_bit_net(root, schematic_id, name, bit, bus);
                } });
            clashes.report(self_joined, errors);
        }
    }

    int SVReader::read_netlist(std::vector<std::string> filenames, Root &root, std::string library_name)
    {
        ReadRollback rollback(root);
        const int result = read_netlist_contents(std::move(filenames), root, std::move(library_name));
        if (result == 0)
            rollback.commit();
        return result;
    }

    int SVReader::read_netlist_contents(std::vector<std::string> filenames, Root &root, std::string library_name)
    {
        const SaturateChangeLogOnExit bulk_load{root}; // writes through mutable pointers too
        {
            std::string joined_filenames;
            for (const auto &filename : filenames)
            {
                if (!joined_filenames.empty())
                    joined_filenames += ", ";
                joined_filenames += filename;
            }
            spdlog::info("read_netlist: reading '{}'...", joined_filenames);
        }
        const uint64_t design_before = root.get_design_size();
        const uint64_t schematic_before = root.get_schematic_size();
        const uint64_t instance_before = root.get_instance_size();
        const uint64_t net_before = root.get_net_size();
        const uint64_t port_before = root.get_port_size();

        messages_.clear();
        root_ = &root;

        // One per read: a SourceManager never looks again at a path it has
        // opened, or failed to open. Declared before everything that points
        // into its text.
        slang::SourceManager source_manager;
        std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> trees;
        for (const auto &filename : filenames)
        {
            auto tree = slang::syntax::SyntaxTree::fromFile(filename, source_manager);
            if (!tree)
            {
                const std::string msg = fmt::format("read_netlist: failed to open '{}': {}", filename, tree.error().second);
                spdlog::error("{}", msg);
                messages_.push_back("ERROR: " + msg);
                continue;
            }
            trees.push_back(tree.value());
        }
        if (trees.empty())
            return 1;
        if (!check_no_existing_schematics(root, trees, library_name, "read_verilog", messages_))
            return 1;

        library_id_ = le::get_or_create_library(root, library_name);
        read_designs_.clear();

        const LeafInstances leaf_instances = take_leaf_instances(trees, kDiagnosticsPerKind);
        std::map<slang::DiagCode, size_t> leaf_warnings;

        // Netlists connect a net above its declaration, which other tools take.
        slang::ast::CompilationOptions compilation_options;
        compilation_options.flags |= slang::ast::CompilationFlags::AllowUseBeforeDeclare;
        slang::ast::Compilation compilation(compilation_options);
        for (const auto &tree : trees)
            compilation.addSyntaxTree(tree);

        const auto &design_root = compilation.getRoot();

        ConnectionErrors connection_errors(source_manager);
        AssignReport assign_report;
        std::unordered_set<std::string> processed_designs;

        // A module's bodies with different parameter values get their own
        // Designs (variant_name), each linked to the module's Design by
        // base_design; a body with the default values keeps the module's.
        std::unordered_map<const slang::ast::DefinitionSymbol *, std::optional<std::vector<BodyParameter>>> defaults;
        std::unordered_map<std::string, std::string> variant_designs; // module + differing values -> Design name
        std::unordered_set<std::string> taken_names = declared_module_names(trees);
        const auto design_name_for = [&](const slang::ast::InstanceSymbol &instance, std::vector<std::string> &parameters)
        {
            const slang::ast::DefinitionSymbol &definition = instance.getDefinition();
            const std::string module(definition.name);
            auto defaults_it = defaults.find(&definition);
            if (defaults_it == defaults.end())
                defaults_it = defaults.emplace(&definition, default_parameters(compilation, definition)).first;

            std::vector<BodyParameter> differing = overridable_parameters(instance.body);
            if (defaults_it->second)
                std::erase_if(differing, [&](const BodyParameter &parameter)
                              { return std::ranges::any_of(*defaults_it->second, [&](const BodyParameter &d)
                                                           { return d.name == parameter.name && d.value == parameter.value; }); });
            if (differing.empty())
                return module;
            for (const BodyParameter &parameter : differing)
                parameters.push_back(parameter_entry(parameter.name, parameter.text));

            std::string key = module;
            for (const BodyParameter &parameter : differing)
                key += fmt::format("\n{}={}", parameter.name, parameter.value);
            const auto [it, inserted] = variant_designs.try_emplace(key);
            if (inserted)
            {
                // A name that's a declared module, another variant, or a
                // Design that already has a Schematic gets a numeric suffix;
                // an existing Design without one (e.g. this variant's LEF
                // macro) takes the Schematic.
                const std::string base_name = variant_name(module, differing);
                const auto taken = [&](const std::string &name)
                {
                    const DesignId existing = root.get_design_by_name(library_id_, name);
                    return taken_names.contains(name) || (existing.valid() && root.get_design_schematic(existing).valid());
                };
                std::string name = base_name;
                for (int suffix = 1; taken(name); ++suffix)
                    name = fmt::format("{}_{}", base_name, suffix);
                taken_names.insert(name);
                it->second = name;
            }
            return it->second;
        };

        std::function<void(const slang::ast::InstanceSymbol &, const std::string &, SchematicId)> visit_instance;
        std::function<void(const slang::syntax::HierarchicalInstanceSyntax &, SchematicId)> visit_leaf;
        std::unordered_set<const slang::syntax::ModuleDeclarationSyntax *> warned_modules;

        // Fills in a Design's Schematic, once.
        const auto populate_design = [&](const std::string &design_name, SchematicId own_schematic_id, const slang::ast::InstanceBodySymbol &body)
        {
            if (!processed_designs.insert(design_name).second)
                return;
            populate_ports(root, own_schematic_id, body, connection_errors);
            set_supply_net_uses(root, own_schematic_id, body);

            std::vector<const slang::ast::InstanceSymbol *> children;
            std::vector<const slang::ast::UninstantiatedDefSymbol *> undefined_children;
            for_each_member(body, [&](const slang::ast::Symbol &member)
                            {
                if (const auto *child = member.as_if<slang::ast::InstanceSymbol>())
                    children.push_back(child);
                else if (const auto *undefined = member.as_if<slang::ast::UninstantiatedDefSymbol>())
                    undefined_children.push_back(undefined);
                const std::string_view unreadable = unreadable_array(member);
                if (!unreadable.empty())
                    connection_errors.add(member.location, fmt::format("instance array {} can't be read: {}", name_in_module(member), unreadable)); });

            // The instances taken from the module's text go back among the
            // others in the order the file has them. A macro's instances are
            // where it is used.
            auto child = children.begin();
            const auto visit_children_before = [&](std::optional<slang::SourceLocation> location)
            {
                for (; child != children.end() && (!location || source_manager.getFullyExpandedLoc((*child)->location) < *location); ++child)
                    visit_instance(**child, name_in_module(**child), own_schematic_id);
            };
            const auto *syntax = body.getDefinition().getSyntax()->as_if<slang::syntax::ModuleDeclarationSyntax>();
            if (const auto leaves = leaf_instances.find(syntax); leaves != leaf_instances.end())
            {
                for (const auto *leaf : leaves->second.instances)
                {
                    visit_children_before(source_manager.getFullyExpandedLoc(leaf->decl->name.location()));
                    visit_leaf(*leaf, own_schematic_id);
                }
                // slang reports a warning once however many bodies have it.
                if (warned_modules.insert(syntax).second)
                    for (const auto &[code, count] : leaves->second.warnings)
                        leaf_warnings[code] += count;
            }
            visit_children_before(std::nullopt);

            // Undefined leaf cells (the common case for real gate-
            // level netlists referencing standard cells never
            // defined in `filenames`): create the Instance with
            // reference_name set, reference_design left unresolved -
            // link_unresolved_instances() is solely responsible for
            // resolving it later (e.g. once the corresponding LEF is
            // read). Pins ARE populated here (see
            // populate_pins_for_uninstantiated) - this
            // is the only place any Net gets created for a real
            // synthesized netlist's internal wires, since a leaf
            // standard cell instance is the norm, not the exception,
            // in one.
            for (const auto *undefined : undefined_children)
            {
                const InstanceId instance_id = create_instance_or_error(
                    root, {.schematic = own_schematic_id, .name = name_in_module(*undefined), .reference_name = std::string(undefined->definitionName),
                           .parameters = undefined_cell_parameters(*undefined, connection_errors)},
                    undefined->location, connection_errors);
                if (!instance_id.valid())
                    continue;
                populate_pins_for_uninstantiated(root, instance_id, own_schematic_id, *undefined, connection_errors);
            }
            // After the instances, which say whether it's a cell.
            std::unordered_set<std::string> self_joined;
            populate_assigns(root, own_schematic_id, body, design_name, source_manager, assign_report, self_joined);
            // Last, when every Net exists.
            if (!root.get_schematic_nets(own_schematic_id).empty())
                populate_net_buses(root, own_schematic_id, body, self_joined, connection_errors);
        };

        std::unordered_map<std::string_view, LeafCell> leaf_cells;
        visit_leaf = [&](const slang::syntax::HierarchicalInstanceSyntax &instance, SchematicId parent_schematic_id)
        {
            const std::string_view name = instance.parent->as<slang::syntax::HierarchyInstantiationSyntax>().type.valueText();
            const auto [it, inserted] = leaf_cells.try_emplace(name);
            LeafCell &cell = it->second;
            const slang::ast::InstanceBodySymbol *body = nullptr;
            if (inserted)
            {
                // take_leaf_instances takes only instances of a module it has seen.
                const slang::ast::Symbol *definition = compilation.tryGetDefinition(name, design_root).definition;
                body = &slang::ast::InstanceSymbol::createDefault(compilation, definition->as<slang::ast::DefinitionSymbol>()).body;
                cell.design = design_for(root, std::string(name));
                for (const slang::ast::Symbol *port : body->getPortList()) // each a scalar
                {
                    cell.ports.emplace_back(port->name);
                    cell.directions.push_back(signal_direction_from_parser(port->as<slang::ast::PortSymbol>().direction));
                }
            }
            const SchematicId schematic_id = inserted ? get_or_create_schematic(root, cell.design) : SchematicId{};
            const InstanceId instance_id = create_instance_or_error(root,
                                                                    {.schematic = parent_schematic_id,
                                                                     .name = std::string(instance.decl->name.valueText()),
                                                                     .reference_name = std::string(name),
                                                                     .reference_design = cell.design},
                                                                    instance.decl->name.location(), connection_errors);
            if (instance_id.valid())
                populate_leaf_pins(root, instance_id, parent_schematic_id, cell, instance);
            if (inserted)
                populate_design(std::string(name), schematic_id, *body);
        };

        // A recursive walk over the elaborated hierarchy: an Instance
        // record is created under `parent_schematic_id` for every
        // InstanceSymbol *except* the synthetic top-level call (an
        // invalid parent_schematic_id - nothing instantiates a real
        // top-level module in our own data model, it's just a Design
        // with its own populated Schematic). A Design's ports/children
        // are populated once, from the first body with its parameter
        // values (design_name_for).
        visit_instance =
            [&](const slang::ast::InstanceSymbol &instance, const std::string &qualified_name,
                SchematicId parent_schematic_id)
        {
            const std::string definition_name(instance.getDefinition().name);
            std::vector<std::string> parameters;
            const std::string design_name = design_name_for(instance, parameters);
            const DesignId design_id = design_for(root, design_name);
            if (design_name != definition_name)
            {
                DesignData *design = root.get_design(design_id);
                if (design && !design->base_design.valid())
                    design->base_design = design_for(root, definition_name);
            }
            const SchematicId own_schematic_id = get_or_create_schematic(root, design_id);

            if (parent_schematic_id.valid())
            {
                // Can't make the hierarchy recursive: slang refuses that
                // within one read, and every module instantiated here is
                // defined by this read (check_no_existing_schematics).
                const InstanceId instance_id = create_instance_or_error(
                    root, {.schematic = parent_schematic_id, .name = qualified_name, .reference_name = design_name, .reference_design = design_id,
                           .parameters = std::move(parameters)},
                    instance.location, connection_errors);
                if (instance_id.valid())
                    populate_pins(root, instance_id, parent_schematic_id, instance, connection_errors);
            }

            populate_design(design_name, own_schematic_id, instance.body);
        };

        for (const auto *top_instance : design_root.topInstances)
            visit_instance(*top_instance, std::string(top_instance->name), SchematicId{});

        report_diagnostics(source_manager, compilation.getAllDiagnostics(), messages_, leaf_warnings);
        if (connection_errors.report(messages_))
            return 1;
        assign_report.warn(root.get_instance_size() > instance_before, messages_);

        link_unresolved_instances(root);

        spdlog::info(
            "read_netlist: completed - {} module(s), {} schematic(s), {} instance(s), {} net(s), {} port(s)",
            root.get_design_size() - design_before, root.get_schematic_size() - schematic_before,
            root.get_instance_size() - instance_before, root.get_net_size() - net_before, root.get_port_size() - port_before);

        return 0;
    }

    namespace
    {
        bool range_has_diagnostic(const slang::Diagnostics &diagnostics, slang::SourceRange range)
        {
            for (const auto &diag : diagnostics)
                if (range.contains(diag.location))
                    return true;
            return false;
        }

        std::optional<std::string> summarize_diagnostics_in_range(const slang::Diagnostics &diagnostics,
                                                                    slang::SourceRange range,
                                                                    const slang::SourceManager &source_manager)
        {
            slang::Diagnostics subset;
            for (const auto &diag : diagnostics)
                if (range.contains(diag.location))
                    subset.push_back(diag);
            if (subset.empty())
                return std::nullopt;
            return slang::DiagnosticEngine::reportAll(source_manager, subset);
        }

        SignalDirection direction_from_token_text(std::string_view text)
        {
            if (text == "output")
                return SignalDirection::OUTPUT;
            if (text == "inout")
                return SignalDirection::INOUT;
            return SignalDirection::INPUT; // "input", or an omitted/inherited direction.
        }

        struct RtlPortInfo
        {
            std::string name;
            SignalDirection direction;
            std::optional<SignalUse> use; // a supply0/supply1 port's
        };

        // Extracts an ANSI port list's ports (name + direction only - see
        // sv_reader.hpp's own read_rtl comment for why bit width isn't
        // attempted here) if `header.ports` is a clean AnsiPortListSyntax.
        // Returns false (no output) for a non-ANSI port list or one with
        // its own diagnostic - both send the whole module to the
        // logic-cloud fallback instead, a deliberate v1 scope limit.
        bool extract_ansi_ports(const slang::syntax::ModuleHeaderSyntax &header,
                                 const slang::Diagnostics &diagnostics, std::vector<RtlPortInfo> &out)
        {
            if (!header.ports || header.ports->kind != slang::syntax::SyntaxKind::AnsiPortList)
                return false;
            if (range_has_diagnostic(diagnostics, header.ports->sourceRange()))
                return false;

            const auto &ansi_list = header.ports->as<slang::syntax::AnsiPortListSyntax>();
            SignalDirection last_direction = SignalDirection::INPUT;
            for (const auto *port_member : ansi_list.ports)
            {
                // ExplicitAnsiPort (.name(expr)) - out of scope for v1.
                if (port_member->kind != slang::syntax::SyntaxKind::ImplicitAnsiPort)
                    continue;
                const auto &implicit_port = port_member->as<slang::syntax::ImplicitAnsiPortSyntax>();

                slang::parsing::Token direction_token;
                std::optional<SignalUse> use;
                if (implicit_port.header->kind == slang::syntax::SyntaxKind::VariablePortHeader)
                    direction_token = implicit_port.header->as<slang::syntax::VariablePortHeaderSyntax>().direction;
                else if (implicit_port.header->kind == slang::syntax::SyntaxKind::NetPortHeader)
                {
                    const auto &net_header = implicit_port.header->as<slang::syntax::NetPortHeaderSyntax>();
                    direction_token = net_header.direction;
                    use = supply_net_use(net_header.netType.kind);
                }
                if (direction_token)
                    last_direction = direction_from_token_text(direction_token.valueText());

                out.push_back(
                    RtlPortInfo{std::string(implicit_port.declarator->name.valueText()), last_direction, use});
            }
            return true;
        }

        bool names_a_signal(const slang::syntax::SyntaxNode &node)
        {
            bool found = false;
            auto visitor = slang::syntax::makeSyntaxVisitor([&](auto &, const slang::syntax::IdentifierNameSyntax &) { found = true; },
                                                            [&](auto &, const slang::syntax::IdentifierSelectNameSyntax &) { found = true; });
            node.visit(visitor);
            return found;
        }

        void process_instantiation(Root &root, SchematicId schematic_id,
                                    const slang::syntax::HierarchyInstantiationSyntax &instantiation_syntax,
                                    const std::unordered_map<std::string, std::vector<RtlPortInfo>> &ports_by_module,
                                    const slang::SourceManager &source_manager, ShownItems &unsplit)
        {
            const std::string reference_name(instantiation_syntax.type.valueText());
            const auto ports_it = ports_by_module.find(reference_name);

            for (const auto *hierarchical_instance : instantiation_syntax.instances)
            {
                if (!hierarchical_instance->decl)
                    continue;
                const InstanceId instance_id = root.create_instance(InstanceData{
                    .schematic = schematic_id,
                    .name = std::string(hierarchical_instance->decl->name.valueText()),
                    .reference_name = reference_name,
                });

                size_t positional_index = 0;
                for (const auto *connection : hierarchical_instance->connections)
                {
                    PinData pin_data{.instance = instance_id};
                    const slang::syntax::PropertyExprSyntax *value_node = nullptr;

                    if (connection->kind == slang::syntax::SyntaxKind::NamedPortConnection)
                    {
                        const auto &named = connection->as<slang::syntax::NamedPortConnectionSyntax>();
                        pin_data.name = std::string(named.name.valueText());
                        value_node = named.expr;
                        if (!value_node && !named.openParen) // `.A` means `.A(A)`
                            pin_data.net = get_or_create_net(root, schematic_id, pin_data.name);
                    }
                    else if (connection->kind == slang::syntax::SyntaxKind::OrderedPortConnection)
                    {
                        const auto &ordered = connection->as<slang::syntax::OrderedPortConnectionSyntax>();
                        pin_data.name = (ports_it != ports_by_module.end() && positional_index < ports_it->second.size())
                                             ? ports_it->second[positional_index].name
                                             : fmt::format("$pos{}", positional_index);
                        value_node = ordered.expr;
                        ++positional_index;
                    }
                    else
                    {
                        if (connection->kind == slang::syntax::SyntaxKind::WildcardPortConnection)
                            unsplit.add(fmt::format("{}(.*)", hierarchical_instance->decl->name.valueText()));
                        else
                            ++positional_index; // an empty position
                        continue;
                    }

                    if (value_node)
                        classify_simple_connection_text(root, schematic_id, pin_data,
                                                        source_text(source_manager, value_node->sourceRange()));
                    if (pin_data.raw_expression && names_a_signal(*value_node))
                        unsplit.add(fmt::format("{}.{}({})", hierarchical_instance->decl->name.valueText(), pin_data.name, *pin_data.raw_expression));
                    create_pin_or_warn(root, pin_data);
                }
            }
        }

        void process_module(Root &root, SchematicId schematic_id, const slang::syntax::ModuleDeclarationSyntax &module_syntax,
                             const slang::Diagnostics &diagnostics,
                             const std::unordered_map<std::string, std::vector<RtlPortInfo>> &ports_by_module,
                             const slang::SourceManager &source_manager, ShownItems &unsplit)
        {
            // Module header wasn't ANSI-style/clean (see extract_ansi_ports)
            // - the whole module body becomes one logic-cloud Instance,
            // matching the "entire module unreadable" fallback described in
            // this file's own read_rtl comment. No Ports for this Design.
            if (!ports_by_module.count(std::string(module_syntax.header->name.valueText())))
            {
                root.create_instance(InstanceData{
                    .schematic = schematic_id,
                    .name = std::string(module_syntax.header->name.valueText()) + "_body",
                    .rtl_text = source_text(source_manager, module_syntax.sourceRange()),
                    .diagnostic_summary =
                        summarize_diagnostics_in_range(diagnostics, module_syntax.sourceRange(), source_manager),
                });
                return;
            }

            int logic_cloud_index = 0;
            for (const auto *member : module_syntax.members)
            {
                // A clean supply0/supply1 declaration only says what its nets carry.
                if (member->kind == slang::syntax::SyntaxKind::NetDeclaration && !range_has_diagnostic(diagnostics, member->sourceRange()))
                {
                    const auto &declaration = member->as<slang::syntax::NetDeclarationSyntax>();
                    if (const std::optional<SignalUse> use = supply_net_use(declaration.netType.kind))
                    {
                        for (const auto *declarator : declaration.declarators)
                            set_supply_net(root, schematic_id, std::string(declarator->name.valueText()), *use);
                        continue;
                    }
                }

                if (member->kind == slang::syntax::SyntaxKind::HierarchyInstantiation)
                {
                    const auto &instantiation_syntax = member->as<slang::syntax::HierarchyInstantiationSyntax>();
                    const bool array = std::ranges::any_of(instantiation_syntax.instances, [](const auto *instance)
                                                           { return instance->decl && !instance->decl->dimensions.empty(); });
                    if (!array && !range_has_diagnostic(diagnostics, instantiation_syntax.sourceRange()))
                    {
                        process_instantiation(root, schematic_id, instantiation_syntax, ports_by_module, source_manager, unsplit);
                        continue;
                    }
                    // Falls through to the logic-cloud fallback below: an
                    // array needs elaborating, or its connection list has a
                    // diagnostic.
                }

                // Everything else at module scope (procedural blocks,
                // assigns, generate constructs genuinely needing
                // elaboration) - or an instantiation with its own
                // diagnostic - becomes one logic-cloud Instance per member.
                root.create_instance(InstanceData{
                    .schematic = schematic_id,
                    .name = fmt::format("logic_cloud_{}", ++logic_cloud_index),
                    .rtl_text = source_text(source_manager, member->sourceRange()),
                    .diagnostic_summary = summarize_diagnostics_in_range(diagnostics, member->sourceRange(), source_manager),
                });
            }
        }
    }

    int SVReader::read_rtl(std::vector<std::string> filenames, Root &root, std::string library_name)
    {
        ReadRollback rollback(root);
        const int result = read_rtl_contents(std::move(filenames), root, std::move(library_name));
        if (result == 0)
            rollback.commit();
        return result;
    }

    int SVReader::read_rtl_contents(std::vector<std::string> filenames, Root &root, std::string library_name)
    {
        const SaturateChangeLogOnExit bulk_load{root}; // writes through mutable pointers too
        {
            std::string joined_filenames;
            for (const auto &filename : filenames)
            {
                if (!joined_filenames.empty())
                    joined_filenames += ", ";
                joined_filenames += filename;
            }
            spdlog::info("read_rtl: reading '{}'...", joined_filenames);
        }
        const uint64_t design_before = root.get_design_size();
        const uint64_t schematic_before = root.get_schematic_size();
        const uint64_t instance_before = root.get_instance_size();
        const uint64_t net_before = root.get_net_size();
        const uint64_t port_before = root.get_port_size();

        messages_.clear();
        root_ = &root;

        // One per read: a SourceManager never looks again at a path it has
        // opened, or failed to open. Declared before everything that points
        // into its text.
        slang::SourceManager source_manager;
        std::vector<std::shared_ptr<slang::syntax::SyntaxTree>> trees;
        for (const auto &filename : filenames)
        {
            auto tree = slang::syntax::SyntaxTree::fromFile(filename, source_manager);
            if (!tree)
            {
                const std::string msg = fmt::format("read_rtl: failed to open '{}': {}", filename, tree.error().second);
                spdlog::error("{}", msg);
                messages_.push_back("ERROR: " + msg);
                continue;
            }
            trees.push_back(tree.value());
        }
        if (trees.empty())
            return 1;
        if (!check_no_existing_schematics(root, trees, library_name, "read_verilog", messages_))
            return 1;

        library_id_ = le::get_or_create_library(root, library_name);
        read_designs_.clear();

        // First pass: every module's own name -> ordered port list,
        // collected across all files - so a positional connection
        // instantiating a module defined in a *different* file of this
        // same read can still be resolved, and so every module (whether
        // or not its own header is clean) is known by the time
        // instantiations elsewhere are processed in the second pass.
        std::unordered_map<std::string, std::vector<RtlPortInfo>> ports_by_module;
        std::vector<std::pair<const slang::syntax::ModuleDeclarationSyntax *, slang::syntax::SyntaxTree *>>
            all_modules;
        for (const auto &tree : trees)
        {
            auto visitor = slang::syntax::makeSyntaxVisitor(
                [&](auto &self, const slang::syntax::ModuleDeclarationSyntax &node)
                {
                    all_modules.emplace_back(&node, tree.get());
                    std::vector<RtlPortInfo> ports;
                    if (extract_ansi_ports(*node.header, tree->diagnostics(), ports))
                        ports_by_module.emplace(std::string(node.header->name.valueText()), std::move(ports));
                    self.visitDefault(node);
                });
            tree->root().visit(visitor);
        }

        ShownItems unsplit; // connections kept only as text although they name a signal
        for (const auto &[module_syntax, tree] : all_modules)
        {
            const std::string module_name(module_syntax->header->name.valueText());
            const DesignId design_id = design_for(root, module_name);
            const SchematicId schematic_id = get_or_create_schematic(root, design_id);

            const auto ports_it = ports_by_module.find(module_name);
            if (ports_it != ports_by_module.end())
            {
                for (const auto &port_info : ports_it->second)
                {
                    // Net created first so Port can reference it directly -
                    // see populate_ports' own comment (read_netlist's half
                    // of this reader) for why the reference lives on Port.
                    const NetId net_id = get_or_create_net(root, schematic_id, port_info.name);
                    get_or_create_port(root, schematic_id, port_info.name, port_info.direction, net_id);
                    if (port_info.use)
                        set_supply_net(root, schematic_id, port_info.name, *port_info.use);
                }
            }

            process_module(root, schematic_id, *module_syntax, tree->diagnostics(), ports_by_module, source_manager, unsplit);
            root.get_schematic(schematic_id)->left_out = "widths, parameters and all but instances (read with -rtl)";
            ports_take_net_use(root, schematic_id);
        }

        for (const auto &tree : trees)
        {
            report_diagnostics(source_manager, tree->diagnostics(), messages_);
        }
        unsplit.warn("connection(s) left without a net by -rtl, keeping only their text (read with -netlist to connect them)", messages_);

        link_unresolved_instances(root);

        spdlog::info(
            "read_rtl: completed - {} module(s), {} schematic(s), {} instance(s), {} net(s), {} port(s)",
            root.get_design_size() - design_before, root.get_schematic_size() - schematic_before,
            root.get_instance_size() - instance_before, root.get_net_size() - net_before, root.get_port_size() - port_before);

        return 0;
    }

    DesignId SVReader::design_for(Root &root, const std::string &name)
    {
        // No cross-library warning: a netlist's stub modules attaching to
        // LEF cells in another library is the point.
        const auto [it, inserted] = read_designs_.try_emplace(name);
        if (inserted)
            it->second = le::get_or_create_design(root, library_id_, name, DesignView::Schematic, "");
        return it->second;
    }

    size_t SVReader::link_unresolved_instances(Root &root)
    {
        const SaturateChangeLogOnExit bulk_load{root}; // writes through mutable pointers too
        size_t resolved = 0;
        std::vector<InstanceId> instance_ids;
        root.for_each_instance_id([&](InstanceId id)
                                   { instance_ids.push_back(id); });
        for (const InstanceId id : instance_ids)
        {
            const InstanceData *instance = root.get_instance(id);
            if (!instance || instance->reference_design.valid() || !instance->reference_name.has_value())
                continue;
            // Preferring the instantiating Design's own library.
            const SchematicData *schematic = root.get_schematic(instance->schematic);
            const DesignData *owner = schematic ? root.get_design(schematic->design) : nullptr;
            const DesignId design_id = find_design_by_name(root, *instance->reference_name, owner ? owner->library : LibraryId{});
            if (design_id.valid() && hierarchy::instantiation_would_cycle(root, instance->schematic, design_id))
            {
                // Left unresolved: every walk down the hierarchy would recurse forever.
                spdlog::error("link: Instance '{}' of design '{}' would make the hierarchy recursive - left unresolved", instance->name,
                              owner ? owner->name : "");
                continue;
            }
            if (design_id.valid())
            {
                root.update_instance(id, SchematicId{}, std::optional<DesignId>(design_id), std::nullopt,
                                     std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt);
                ++resolved;
            }
        }
        return resolved;
    }
}
