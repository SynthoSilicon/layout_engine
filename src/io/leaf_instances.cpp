#include "leaf_instances.hpp"

#include <algorithm>
#include <array>
#include <fmt/format.h>
#include <optional>
#include <string_view>
#include <unordered_set>

#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/parsing/ParserMetadata.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxVisitor.h"

namespace le
{
    namespace
    {
        using namespace slang::syntax;
        using slang::parsing::Token;
        using slang::parsing::TokenKind;

        struct Range
        {
            int left;
            int right;
            bool operator==(const Range &) const = default;
            bool contains(int index) const { return index >= std::min(left, right) && index <= std::max(left, right); }
        };

        // A plain decimal number such as `7`.
        std::optional<int> literal(const ExpressionSyntax &expression)
        {
            if (expression.kind != SyntaxKind::IntegerLiteralExpression)
                return std::nullopt;
            return expression.as<LiteralExpressionSyntax>().literal.intValue().as<int>();
        }

        // The expression a named connection is to: null if it's empty or
        // isn't a plain expression.
        const ExpressionSyntax *expression_of(const NamedPortConnectionSyntax &connection)
        {
            if (!connection.expr || connection.expr->kind != SyntaxKind::SimplePropertyExpr)
                return nullptr;
            const SequenceExprSyntax &sequence = *connection.expr->as<SimplePropertyExprSyntax>().expr;
            if (sequence.kind != SyntaxKind::SimpleSequenceExpr)
                return nullptr;
            const auto &simple = sequence.as<SimpleSequenceExprSyntax>();
            return simple.repetition ? nullptr : &*simple.expr;
        }

        // '0' or '1' for `1'b0` or `1'b1`, else 0.
        char one_bit_constant(const ExpressionSyntax &expression)
        {
            if (expression.kind != SyntaxKind::IntegerVectorExpression)
                return 0;
            const auto &vector = expression.as<IntegerVectorExpressionSyntax>();
            const std::string_view value = vector.value.rawText();
            if (vector.size.rawText() != "1" || (vector.base.rawText() != "'b" && vector.base.rawText() != "'B") || (value != "0" && value != "1"))
                return 0;
            return value[0];
        }

        // The index of `name[index]`, if the select is that simple.
        std::optional<int> select_index(const IdentifierSelectNameSyntax &name)
        {
            if (name.selectors.size() != 1 || !name.selectors[0]->selector || name.selectors[0]->selector->kind != SyntaxKind::BitSelect)
                return std::nullopt;
            return literal(*name.selectors[0]->selector->as<BitSelectSyntax>().expr);
        }

        // The nets of a module that a connection can name.
        class ModuleNets
        {
        public:
            explicit ModuleNets(const ModuleDeclarationSyntax &module)
            {
                if (module.header->ports && module.header->ports->kind == SyntaxKind::AnsiPortList)
                    add_ansi_ports(module.header->ports->as<AnsiPortListSyntax>());
                for (const MemberSyntax *member : module.members)
                {
                    if (const auto *port = member->as_if<PortDeclarationSyntax>())
                    {
                        const Shape shape = port_shape(*port->header);
                        for (const DeclaratorSyntax *declarator : port->declarators)
                            add(*declarator, shape);
                    }
                    else if (const auto *net = member->as_if<NetDeclarationSyntax>())
                    {
                        Shape shape = type_shape(*net->type);
                        shape.usable = shape.usable && net->netType.kind == TokenKind::WireKeyword && !net->expansionHint;
                        for (const DeclaratorSyntax *declarator : net->declarators)
                            add(*declarator, shape);
                    }
                }
            }

            // Whether `expression` is one bit of a wire. An input can't be
            // connected to an output or inout port without a warning. A name
            // that nothing here declares goes to `undeclared`: it is a scalar
            // wire if it is nothing else anywhere.
            bool is_bit(const ExpressionSyntax &expression, bool may_be_input, std::vector<std::string_view> &undeclared) const
            {
                std::string_view name;
                std::optional<int> index;
                if (const auto *identifier = expression.as_if<IdentifierNameSyntax>())
                {
                    name = identifier->identifier.valueText();
                }
                else if (const auto *select = expression.as_if<IdentifierSelectNameSyntax>())
                {
                    name = select->identifier.valueText();
                    index = select_index(*select);
                    if (!index)
                        return false;
                }
                else
                {
                    return false;
                }
                const auto it = nets_.find(name);
                if (it == nets_.end())
                {
                    // `\w[0] ` may clash with bit 0 of `w`, which is looked for in what slang reads.
                    if (index || name.empty() || name.contains('['))
                        return false;
                    undeclared.push_back(name);
                    return true;
                }
                if (!it->second.usable || (it->second.input && !may_be_input))
                    return false;
                const std::optional<Range> &range = it->second.range;
                return index ? range && range->contains(*index) : !range;
            }

        private:
            // What a declaration says of its names. Not usable: a type or
            // range that needs elaboration, or a kind of net that connecting
            // to a wire has rules for.
            struct Shape
            {
                bool usable = false;
                bool input = false;
                std::optional<Range> range; // unset: a scalar
            };

            static Shape type_shape(const DataTypeSyntax &type)
            {
                const auto *implicit = type.as_if<ImplicitTypeSyntax>();
                if (!implicit || implicit->signing || implicit->dimensions.size() > 1)
                    return {};
                if (implicit->dimensions.empty())
                    return {.usable = true};
                const DimensionSpecifierSyntax *specifier = implicit->dimensions[0]->specifier;
                if (!specifier || specifier->kind != SyntaxKind::RangeDimensionSpecifier)
                    return {};
                const SelectorSyntax &selector = *specifier->as<RangeDimensionSpecifierSyntax>().selector;
                if (selector.kind != SyntaxKind::SimpleRangeSelect)
                    return {};
                const auto &range = selector.as<RangeSelectSyntax>();
                const std::optional<int> left = literal(*range.left), right = literal(*range.right);
                if (!left || !right)
                    return {};
                return {.usable = true, .range = Range{*left, *right}};
            }

            static Shape port_shape(const PortHeaderSyntax &header)
            {
                Token direction;
                Shape shape;
                if (const auto *variable = header.as_if<VariablePortHeaderSyntax>())
                {
                    direction = variable->direction;
                    shape = type_shape(*variable->dataType);
                    shape.usable = shape.usable && !variable->constKeyword && !variable->varKeyword;
                }
                else if (const auto *net = header.as_if<NetPortHeaderSyntax>())
                {
                    direction = net->direction;
                    shape = type_shape(*net->dataType);
                    shape.usable = shape.usable && net->netType.kind == TokenKind::WireKeyword;
                }
                shape.input = direction.kind == TokenKind::InputKeyword;
                shape.usable = shape.usable && (shape.input || direction.kind == TokenKind::OutputKeyword || direction.kind == TokenKind::InOutKeyword);
                return shape;
            }

            void add_ansi_ports(const AnsiPortListSyntax &list)
            {
                Shape last;
                for (const MemberSyntax *member : list.ports)
                {
                    const auto *port = member->as_if<ImplicitAnsiPortSyntax>();
                    if (!port)
                    {
                        last = {};
                        continue;
                    }
                    // `b` in `input [3:0] a, b` is as `a` is.
                    const auto *variable = port->header->as_if<VariablePortHeaderSyntax>();
                    const auto *type = variable ? variable->dataType->as_if<ImplicitTypeSyntax>() : nullptr;
                    const bool inherits = type && !variable->constKeyword && !variable->direction && !variable->varKeyword && !type->signing &&
                                          type->dimensions.empty();
                    if (!inherits)
                        last = port_shape(*port->header);
                    add(*port->declarator, last);
                }
            }

            void add(const DeclaratorSyntax &declarator, Shape shape)
            {
                shape.usable = shape.usable && declarator.dimensions.empty();
                const auto [it, inserted] = nets_.try_emplace(declarator.name.valueText(), shape);
                if (inserted)
                    return;
                // `output y; wire y;` declares one net.
                it->second.usable = it->second.usable && shape.usable && it->second.range == shape.range;
                it->second.input = it->second.input || shape.input;
            }

            std::unordered_map<std::string_view, Shape> nets_;
        };

        struct LeafPort
        {
            std::string_view name;
            TokenKind direction;
        };

        // The ports of a module that is only a list of scalar ports, each
        // declared once. Unset for any other.
        std::optional<std::vector<LeafPort>> leaf_ports(const ModuleDeclarationSyntax &module)
        {
            const ModuleHeaderSyntax &header = *module.header;
            if (module.kind != SyntaxKind::ModuleDeclaration || !module.attributes.empty() || !header.imports.empty() || header.parameters ||
                !header.ports || header.ports->kind != SyntaxKind::NonAnsiPortList)
                return std::nullopt;
            std::vector<LeafPort> ports;
            for (const NonAnsiPortSyntax *port : header.ports->as<NonAnsiPortListSyntax>().ports)
            {
                const auto *implicit = port->as_if<ImplicitNonAnsiPortSyntax>();
                const auto *reference = implicit ? implicit->expr->as_if<PortReferenceSyntax>() : nullptr;
                if (!reference || reference->select)
                    return std::nullopt;
                ports.push_back({reference->name.valueText(), TokenKind::Unknown});
            }
            size_t declared = 0;
            for (const MemberSyntax *member : module.members)
            {
                const auto *declaration = member->as_if<PortDeclarationSyntax>();
                const auto *variable = declaration ? declaration->header->as_if<VariablePortHeaderSyntax>() : nullptr;
                const auto *type = variable ? variable->dataType->as_if<ImplicitTypeSyntax>() : nullptr;
                if (!type || type->signing || !type->dimensions.empty() || variable->constKeyword || variable->varKeyword)
                    return std::nullopt;
                const TokenKind direction = variable->direction.kind;
                if (direction != TokenKind::InputKeyword && direction != TokenKind::OutputKeyword && direction != TokenKind::InOutKeyword)
                    return std::nullopt;
                for (const DeclaratorSyntax *declarator : declaration->declarators)
                {
                    const auto port = std::ranges::find(ports, declarator->name.valueText(), &LeafPort::name);
                    if (port == ports.end() || port->direction != TokenKind::Unknown || !declarator->dimensions.empty() || declarator->initializer)
                        return std::nullopt;
                    port->direction = direction;
                    ++declared;
                }
            }
            // A port listed twice is declared only the first time.
            if (declared != ports.size())
                return std::nullopt;
            return ports;
        }

        using LeafCells = std::unordered_map<std::string_view, std::vector<LeafPort>>;

        // Whether the directives in force where each module was read leave
        // undeclared nets and open inputs as Verilog has them.
        std::unordered_set<const ModuleDeclarationSyntax *> plain_modules(std::span<const std::shared_ptr<SyntaxTree>> trees)
        {
            std::unordered_set<const ModuleDeclarationSyntax *> plain;
            for (const auto &tree : trees)
                for (const auto &[module, metadata] : tree->getMetadata().nodeMeta)
                    if (metadata.defaultNetType == TokenKind::WireKeyword && metadata.unconnectedDrive == TokenKind::Unknown)
                        plain.insert(module);
            return plain;
        }

        constexpr size_t kWarningKinds = 6;
        using WarningCounts = std::array<size_t, kWarningKinds>;
        const std::array<slang::DiagCode, kWarningKinds> kWarningCodes{
            slang::diag::UnconnectedInputPort, slang::diag::UnconnectedOutputPort, slang::diag::UnconnectedInOutPort,
            slang::diag::EmptyInputPortConn, slang::diag::EmptyOutputPortConn, slang::diag::EmptyInOutPortConn};

        size_t direction_index(TokenKind direction)
        {
            return direction == TokenKind::InputKeyword ? 0 : direction == TokenKind::OutputKeyword ? 1 : 2;
        }

        // Whether `instance` of a cell with `ports` can be taken, with the
        // warnings slang gives for it and the nets it names that nothing declares.
        bool is_simple(const HierarchicalInstanceSyntax &instance, const std::vector<LeafPort> &ports, const ModuleNets &nets, WarningCounts &warnings,
                       std::vector<std::string_view> &undeclared)
        {
            if (!instance.decl || !instance.decl->dimensions.empty() || instance.decl->name.valueText().empty())
                return false;
            size_t found = 0;
            for (const LeafPort &port : ports)
            {
                const NamedPortConnectionSyntax *connection = find_connection(instance, port.name);
                if (!connection)
                {
                    ++warnings[direction_index(port.direction)];
                    continue;
                }
                ++found;
                if (!connection->openParen || !connection->attributes.empty())
                    return false;
                if (!connection->expr)
                {
                    ++warnings[3 + direction_index(port.direction)];
                    continue;
                }
                const ExpressionSyntax *expression = expression_of(*connection);
                const bool input = port.direction == TokenKind::InputKeyword;
                if (!expression || !(nets.is_bit(*expression, input, undeclared) || (input && one_bit_constant(*expression))))
                    return false;
            }
            // Any left over is a second connection to a port, one to a port
            // the cell doesn't have, or not by name.
            return found == instance.connections.size();
        }

        // Finds which of `names` the tokens it visits spell.
        struct MentionVisitor : SyntaxVisitor<MentionVisitor>
        {
            const std::unordered_set<std::string_view> &names;
            const std::unordered_set<const SyntaxNode *> &skipped;
            std::unordered_set<std::string_view> mentioned;

            MentionVisitor(const std::unordered_set<std::string_view> &names, const std::unordered_set<const SyntaxNode *> &skipped)
                : names(names), skipped(skipped) {}

            void handle(const HierarchyInstantiationSyntax &node)
            {
                if (!skipped.contains(&node))
                    visitDefault(node);
            }

            void visitToken(Token token)
            {
                if (token.kind == TokenKind::Identifier)
                    if (const auto it = names.find(token.valueText()); it != names.end())
                        mentioned.insert(*it);
            }
        };

        // Whether a connection of `instance` is to one of `names`.
        bool connects_to(const HierarchicalInstanceSyntax &instance, const std::unordered_set<std::string_view> &names)
        {
            return std::ranges::any_of(instance.connections, [&](const PortConnectionSyntax *connection) {
                const auto *named = connection->as_if<NamedPortConnectionSyntax>();
                const ExpressionSyntax *expression = named ? expression_of(*named) : nullptr;
                const auto *identifier = expression ? expression->as_if<IdentifierNameSyntax>() : nullptr;
                return identifier && names.contains(identifier->identifier.valueText());
            });
        }

        struct Candidate
        {
            HierarchyInstantiationSyntax *syntax;
            WarningCounts warnings;
        };
    }

    const NamedPortConnectionSyntax *find_connection(const HierarchicalInstanceSyntax &instance, std::string_view port)
    {
        for (const PortConnectionSyntax *connection : instance.connections)
            if (const auto *named = connection->as_if<NamedPortConnectionSyntax>(); named && named->name.valueText() == port)
                return named;
        return nullptr;
    }

    LeafConnection read_leaf_connection(const NamedPortConnectionSyntax &connection)
    {
        const ExpressionSyntax *expression = expression_of(connection);
        if (!expression)
            return {};
        if (const auto *identifier = expression->as_if<IdentifierNameSyntax>())
            return {.net = std::string(identifier->identifier.valueText())};
        if (const auto *select = expression->as_if<IdentifierSelectNameSyntax>())
            if (const std::optional<int> index = select_index(*select))
                return {.net = fmt::format("{}[{}]", select->identifier.valueText(), *index)};
        return {.constant = one_bit_constant(*expression)};
    }

    LeafInstances take_leaf_instances(std::span<const std::shared_ptr<SyntaxTree>> trees, size_t shown_per_kind)
    {
        // Every module at the top of a file, and how many modules and UDPs
        // have each name: with two, elaboration says which is meant.
        std::vector<std::pair<ModuleDeclarationSyntax *, SyntaxTree *>> modules;
        std::unordered_map<std::string_view, size_t> declared;
        for (const auto &tree : trees)
        {
            // These change instances from elsewhere in the files.
            if (tree->getMetadata().hasBindDirectives || tree->getMetadata().hasDefparams || tree->root().kind != SyntaxKind::CompilationUnit)
                return {};
            for (const auto &[module, metadata] : tree->getMetadata().nodeMeta)
                ++declared[module->header->name.valueText()];
            for (MemberSyntax *member : tree->root().as<CompilationUnitSyntax>().members)
            {
                if (member->kind == SyntaxKind::ConfigDeclaration)
                    return {};
                if (member->kind == SyntaxKind::ModuleDeclaration)
                    modules.emplace_back(&member->as<ModuleDeclarationSyntax>(), tree.get());
                else if (const auto *primitive = member->as_if<UdpDeclarationSyntax>())
                    ++declared[primitive->name.valueText()];
            }
        }

        const std::unordered_set<const ModuleDeclarationSyntax *> plain = plain_modules(trees);
        LeafCells cells;
        for (const auto &[module, tree] : modules)
            if (plain.contains(module) && declared[module->header->name.valueText()] == 1)
                if (std::optional<std::vector<LeafPort>> ports = leaf_ports(*module))
                    cells.emplace(module->header->name.valueText(), std::move(*ports));
        if (cells.empty())
            return {};

        std::vector<std::vector<Candidate>> candidates(modules.size());
        std::unordered_set<std::string_view> names; // of the candidates
        std::vector<std::unordered_set<std::string_view>> undeclared(modules.size()); // nets, by the module using them
        std::vector<std::string_view> own_undeclared; // one instance's
        std::unordered_set<const SyntaxNode *> skipped;
        std::unordered_set<std::string_view> repeated;
        for (size_t i = 0; i < modules.size(); ++i)
        {
            const ModuleDeclarationSyntax &module = *modules[i].first;
            if (!plain.contains(&module))
                continue;
            std::optional<ModuleNets> nets; // only for a module with instances
            std::unordered_set<std::string_view> own_names;
            for (MemberSyntax *member : module.members)
            {
                auto *instantiation = member->as_if<HierarchyInstantiationSyntax>();
                if (!instantiation || instantiation->parameters || !instantiation->attributes.empty() || instantiation->instances.size() != 1)
                    continue;
                const auto cell = cells.find(instantiation->type.valueText());
                if (cell == cells.end())
                    continue;
                if (!nets)
                    nets.emplace(module);
                WarningCounts warnings{};
                const HierarchicalInstanceSyntax &instance = *instantiation->instances[0];
                own_undeclared.clear();
                if (!is_simple(instance, cell->second, *nets, warnings, own_undeclared))
                    continue;
                undeclared[i].insert(own_undeclared.begin(), own_undeclared.end());
                const std::string_view name = instance.decl->name.valueText();
                if (!own_names.insert(name).second)
                    repeated.insert(name);
                names.insert(name);
                skipped.insert(instantiation);
                candidates[i].push_back({instantiation, warnings});
            }
        }
        if (skipped.empty())
            return {};

        std::unordered_set<std::string_view> watched = names;
        for (const auto &nets : undeclared)
            watched.insert(nets.begin(), nets.end());
        MentionVisitor visitor(watched, skipped);
        for (const auto &tree : trees)
            tree->root().visit(visitor);
        // An undeclared net named like an instance is that instance.
        for (const auto &nets : undeclared)
            for (const std::string_view net : nets)
                if (names.contains(net))
                    visitor.mentioned.insert(net);

        LeafInstances result;
        for (size_t i = 0; i < modules.size(); ++i)
        {
            if (candidates[i].empty())
                continue;
            const auto &[module, tree] = modules[i];
            ModuleLeafInstances taken;
            WarningCounts left{}, counts{};
            std::unordered_set<std::string_view> named_elsewhere;
            for (const std::string_view net : undeclared[i])
                if (visitor.mentioned.contains(net))
                    named_elsewhere.insert(net);
            for (const Candidate &candidate : candidates[i])
            {
                const HierarchicalInstanceSyntax &instance = *candidate.syntax->instances[0];
                const std::string_view name = instance.decl->name.valueText();
                bool keep = visitor.mentioned.contains(name) || repeated.contains(name) ||
                            (!named_elsewhere.empty() && connects_to(instance, named_elsewhere));
                for (size_t kind = 0; kind < kWarningKinds; ++kind)
                    keep = keep || (candidate.warnings[kind] > 0 && left[kind] < shown_per_kind);
                for (size_t kind = 0; kind < kWarningKinds; ++kind)
                    (keep ? left : counts)[kind] += candidate.warnings[kind];
                if (keep)
                    skipped.erase(candidate.syntax);
                else
                    taken.instances.push_back(&instance);
            }
            if (taken.instances.empty())
                continue;
            for (size_t kind = 0; kind < kWarningKinds; ++kind)
                if (counts[kind] > 0)
                    taken.warnings.emplace(kWarningCodes[kind], counts[kind]);

            std::vector<MemberSyntax *> members;
            members.reserve(module->members.size() - taken.instances.size());
            for (MemberSyntax *member : module->members)
                if (!skipped.contains(member))
                    members.push_back(member);
            module->members = SyntaxList<MemberSyntax>(tree->allocator(), members);
            result.emplace(module, std::move(taken));
        }
        return result;
    }
}
