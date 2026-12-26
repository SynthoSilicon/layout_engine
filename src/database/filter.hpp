#pragma once

// Hand-written, shared filter-expression parser + evaluator. Not generated
// by codegen - it's the same code for every class, depending only on the
// per-class metadata codegen generates (get_field()/match_hop() - see
// codegen's struct_hpp_j2.py for their exact contract). Grammar (e.g.
// `.terminal.name =~ IN* && .layer_name == M4`):
//
//   expr       := or_expr
//   or_expr    := and_expr ('||' and_expr)*
//   and_expr   := unary ('&&' unary)*
//   unary      := '!' unary | '(' expr ')' | comparison
//   comparison := path (op literal)?
//   path       := '.' IDENT ('.' IDENT)*
//   op         := '==' | '!=' | '<=' | '>=' | '<' | '>' | '=~'
//   literal    := '"' ... '"' | "'" ... "'" | '{' ... '}' | BAREWORD
//
// A braced literal nests like a Tcl word (`{a{b}c}` is `a{b}c`), so `{}`
// is the empty string, as `""` and `''` are.
//
// A bare path (`.is_number`) means `path == true`; `!` negates the unary
// after it, so through a list hop `!.pins.flag` means no pin's flag is
// set. `!` starts a negation only before `.`, `(` or another `!`; anywhere
// else it's part of a bareword literal (`.name == !x`). Validation against
// a class (api.cpp) accepts a bool field compared with `==`/`!=` against
// true/false/1/0 (any case) or the empty literal (unset), and refuses a
// bare path to anything but a bool field.
//
// A literal's type isn't decided at parse time - it's kept as raw text
// and compared against whatever PropertyValue::Type the matched field
// actually has at evaluation time (STRING/INT/DOUBLE/BOOL), so `.width == 0.1`
// works without the parser having to guess that `width` is numeric. A
// length/area field (get_field() tags it PropertyValue::Unit::DBU/DBU2) is
// compared in microns/square microns, like every TCL value, using the
// dbu-per-micron scale evaluate_filter() is given. An unset optional field
// (PropertyValue::Type::NONE) equals only the empty literal (`.load == {}`),
// so `!=` anything else matches it and `<`/`>` never do.
// Explicit hops only (`.shapes.layer_name`, never an implicit/magic
// `.layer_name`): one general N-hop resolver, no per-class special-casing.

#include "generated/database/property.hpp"
#include "occurrence.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

namespace le
{
    /// @brief The scales -filter compares values in: lengths and areas in
    /// microns (`dbu_per_um`, the Technology's; 0 compares raw dbu) and
    /// physical quantities in the session's user units.
    struct FilterUnits
    {
        double dbu_per_um = 0.0;
        UserUnits user{};

        FilterUnits() = default;
        FilterUnits(double dbu, UserUnits user_units = {}) : dbu_per_um(dbu), user(user_units) {}
    };

    enum class FilterOp
    {
        Eq,
        Ne,
        Lt,
        Le,
        Gt,
        Ge,
        Glob,
    };

    /// @brief A parsed filter expression - either a leaf comparison
    /// (`path op literal`) or a boolean combination of child expressions.
    /// Self-referential via `children` (a std::vector<FilterExpr> member
    /// inside FilterExpr itself), which C++17-and-later's relaxed
    /// incomplete-type support for std::vector allows without extra
    /// indirection.
    struct FilterExpr
    {
        enum class Kind
        {
            Comparison,
            And,
            Or,
            Not,
        } kind = Kind::Comparison;

        // Valid when kind == Comparison.
        std::vector<std::string> path;
        FilterOp op = FilterOp::Eq;
        std::string literal;
        // Written as a bare path, without an operator: `path == true`.
        bool bare = false;
        // A one-segment path naming a computed property rather than a
        // field: its index in the class's computed properties, set when
        // the expression is validated against a class; -1 otherwise.
        int computed = -1;

        // Valid when kind == And/Or; Not's one child.
        std::vector<FilterExpr> children;
    };

    namespace filter_detail
    {
        struct Token
        {
            enum class Kind
            {
                Dot,
                Ident,
                Op,
                And,
                Or,
                Not,
                LParen,
                RParen,
                Literal,
                End,
            } kind;
            std::string text;
        };

        class Lexer
        {
        public:
            explicit Lexer(std::string_view text) : text_(text) {}

            std::expected<Token, std::string> next()
            {
                skip_whitespace();
                if (pos_ >= text_.size())
                    return Token{Token::Kind::End, ""};

                char c = text_[pos_];
                if (c == '.')
                {
                    ++pos_;
                    return Token{Token::Kind::Dot, "."};
                }
                if (c == '(')
                {
                    ++pos_;
                    return Token{Token::Kind::LParen, "("};
                }
                if (c == ')')
                {
                    ++pos_;
                    return Token{Token::Kind::RParen, ")"};
                }
                if (c == '"' || c == '\'')
                    return lex_quoted(c);
                if (c == '{')
                    return lex_braced();
                if (c == '&' && peek(1) == '&')
                {
                    pos_ += 2;
                    return Token{Token::Kind::And, "&&"};
                }
                if (c == '|' && peek(1) == '|')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Or, "||"};
                }
                if (c == '&' || c == '|')
                    return std::unexpected(std::string("single '") + c + "' - use '" + c + c + "'");
                if (c == '=' && peek(1) == '~')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Op, "=~"};
                }
                if (c == '=' && peek(1) == '=')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Op, "=="};
                }
                if (c == '!' && peek(1) == '=')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Op, "!="};
                }
                if (c == '!' && negates())
                {
                    ++pos_;
                    return Token{Token::Kind::Not, "!"};
                }
                if (c == '<' && peek(1) == '=')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Op, "<="};
                }
                if (c == '>' && peek(1) == '=')
                {
                    pos_ += 2;
                    return Token{Token::Kind::Op, ">="};
                }
                if (c == '<')
                {
                    ++pos_;
                    return Token{Token::Kind::Op, "<"};
                }
                if (c == '>')
                {
                    ++pos_;
                    return Token{Token::Kind::Op, ">"};
                }

                return lex_word();
            }

            /// @brief Same as next(), but expects the token to be an
            /// identifier (a path segment right after '.') - stricter
            /// character set than a bareword literal (letters/digits/
            /// underscore only, matching schema.py field names), and
            /// distinct from lex_word() so an operator character can
            /// never accidentally be swallowed into a field name.
            std::expected<Token, std::string> next_ident()
            {
                skip_whitespace();
                if (pos_ >= text_.size() || !is_ident_start(text_[pos_]))
                    return std::unexpected("expected a field name after '.'");
                size_t start = pos_;
                while (pos_ < text_.size() && is_ident_char(text_[pos_]))
                    ++pos_;
                return Token{Token::Kind::Ident, std::string(text_.substr(start, pos_ - start))};
            }

        private:
            char peek(size_t ahead) const
            {
                return pos_ + ahead < text_.size() ? text_[pos_ + ahead] : '\0';
            }

            // Whether the '!' at pos_ is followed, past any whitespace, by
            // what a unary starts with.
            bool negates() const
            {
                size_t next = pos_ + 1;
                while (next < text_.size() && std::isspace(static_cast<unsigned char>(text_[next])))
                    ++next;
                return next < text_.size() && (text_[next] == '.' || text_[next] == '(' || text_[next] == '!');
            }

            void skip_whitespace()
            {
                while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])))
                    ++pos_;
            }

            static bool is_ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
            static bool is_ident_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
            static bool is_word_stop(char c)
            {
                return std::isspace(static_cast<unsigned char>(c)) || c == '(' || c == ')' || c == '&' || c == '|';
            }

            std::expected<Token, std::string> lex_quoted(char quote)
            {
                ++pos_; // opening quote
                size_t start = pos_;
                while (pos_ < text_.size() && text_[pos_] != quote)
                    ++pos_;
                if (pos_ >= text_.size())
                    return std::unexpected("unterminated quoted literal");
                std::string value(text_.substr(start, pos_ - start));
                ++pos_; // closing quote
                return Token{Token::Kind::Literal, std::move(value)};
            }

            std::expected<Token, std::string> lex_braced()
            {
                ++pos_; // opening brace
                size_t start = pos_;
                int depth = 1;
                for (; pos_ < text_.size(); ++pos_)
                {
                    if (text_[pos_] == '{')
                        ++depth;
                    else if (text_[pos_] == '}' && --depth == 0)
                        break;
                }
                if (pos_ >= text_.size())
                    return std::unexpected("unterminated braced literal");
                std::string value(text_.substr(start, pos_ - start));
                ++pos_; // closing brace
                return Token{Token::Kind::Literal, std::move(value)};
            }

            std::expected<Token, std::string> lex_word()
            {
                size_t start = pos_;
                while (pos_ < text_.size() && !is_word_stop(text_[pos_]))
                    ++pos_;
                if (pos_ == start)
                    return std::unexpected("unexpected character '" + std::string(1, text_[pos_]) + "' in filter expression");
                return Token{Token::Kind::Literal, std::string(text_.substr(start, pos_ - start))};
            }

            std::string_view text_;
            size_t pos_ = 0;
        };

        inline std::expected<FilterOp, std::string> op_from_text(std::string_view text)
        {
            if (text == "==")
                return FilterOp::Eq;
            if (text == "!=")
                return FilterOp::Ne;
            if (text == "<")
                return FilterOp::Lt;
            if (text == "<=")
                return FilterOp::Le;
            if (text == ">")
                return FilterOp::Gt;
            if (text == ">=")
                return FilterOp::Ge;
            if (text == "=~")
                return FilterOp::Glob;
            return std::unexpected("unknown operator '" + std::string(text) + "'");
        }

        class Parser
        {
        public:
            explicit Parser(std::string_view text) : lexer_(text) { advance(); }

            std::expected<FilterExpr, std::string> parse()
            {
                auto expr = parse_or();
                // A lexer error ends the token stream early, which can look
                // like a complete expression; it is the real error.
                if (had_error_)
                    return std::unexpected(error_);
                if (!expr)
                    return expr;
                if (current_.kind != Token::Kind::End)
                    return std::unexpected("unexpected trailing text starting at '" + current_.text + "'");
                return expr;
            }

        private:
            void advance()
            {
                auto token = lexer_.next();
                // A lexer error becomes an End token with had_error_ set,
                // which parse() reports once parsing stops.
                if (!token)
                {
                    had_error_ = true;
                    error_ = token.error();
                    current_ = Token{Token::Kind::End, ""};
                    return;
                }
                current_ = *token;
            }

            std::expected<FilterExpr, std::string> parse_or()
            {
                auto lhs = parse_and();
                if (!lhs)
                    return lhs;
                if (current_.kind != Token::Kind::Or)
                    return lhs;

                FilterExpr group;
                group.kind = FilterExpr::Kind::Or;
                group.children.push_back(std::move(*lhs));
                while (current_.kind == Token::Kind::Or)
                {
                    advance();
                    auto rhs = parse_and();
                    if (!rhs)
                        return rhs;
                    group.children.push_back(std::move(*rhs));
                }
                return group;
            }

            std::expected<FilterExpr, std::string> parse_and()
            {
                auto lhs = parse_unary();
                if (!lhs)
                    return lhs;
                if (current_.kind != Token::Kind::And)
                    return lhs;

                FilterExpr group;
                group.kind = FilterExpr::Kind::And;
                group.children.push_back(std::move(*lhs));
                while (current_.kind == Token::Kind::And)
                {
                    advance();
                    auto rhs = parse_unary();
                    if (!rhs)
                        return rhs;
                    group.children.push_back(std::move(*rhs));
                }
                return group;
            }

            std::expected<FilterExpr, std::string> parse_unary()
            {
                if (current_.kind == Token::Kind::Not)
                {
                    advance();
                    auto inner = parse_unary();
                    if (!inner)
                        return inner;
                    FilterExpr negation;
                    negation.kind = FilterExpr::Kind::Not;
                    negation.children.push_back(std::move(*inner));
                    return negation;
                }
                if (current_.kind == Token::Kind::LParen)
                {
                    advance();
                    auto inner = parse_or();
                    if (!inner)
                        return inner;
                    if (current_.kind != Token::Kind::RParen)
                        return std::unexpected("expected ')'");
                    advance();
                    return inner;
                }
                return parse_comparison();
            }

            std::expected<FilterExpr, std::string> parse_comparison()
            {
                if (current_.kind != Token::Kind::Dot)
                    return std::unexpected("expected a field path starting with '.' at '" + current_.text + "'");

                std::vector<std::string> path;
                while (current_.kind == Token::Kind::Dot)
                {
                    auto ident = lexer_.next_ident();
                    if (!ident)
                        return std::unexpected(ident.error());
                    path.push_back(std::move(ident->text));
                    advance();
                }
                if (path.empty())
                    return std::unexpected("empty field path");

                if (current_.kind != Token::Kind::Op)
                {
                    // A bare path ends where a unary can: before && || ) or the end.
                    if (current_.kind != Token::Kind::And && current_.kind != Token::Kind::Or && current_.kind != Token::Kind::RParen &&
                        current_.kind != Token::Kind::End)
                        return std::unexpected("expected a comparison operator after '." + path.back() + "'");
                    FilterExpr expr;
                    expr.path = std::move(path);
                    expr.literal = "true";
                    expr.bare = true;
                    return expr;
                }
                auto op = op_from_text(current_.text);
                if (!op)
                    return std::unexpected(op.error());
                advance();

                if (current_.kind != Token::Kind::Literal)
                    return std::unexpected("expected a value after operator");
                std::string literal = current_.text;
                advance();

                FilterExpr expr;
                expr.kind = FilterExpr::Kind::Comparison;
                expr.path = std::move(path);
                expr.op = *op;
                expr.literal = std::move(literal);
                return expr;
            }

            Lexer lexer_;
            Token current_{Token::Kind::End, ""};
            bool had_error_ = false;
            std::string error_;
        };

        /// @brief Simple `*`/`?` glob match (Tcl `string match` semantics)
        /// - `*` matches any run of characters (including none), `?`
        /// matches exactly one. No escaping - a literal `*`/`?` can't be
        /// matched, matching this project's other glob-lite conventions
        /// (see e.g. layer-name matching elsewhere) rather than a full
        /// pattern language.
        inline bool glob_match(std::string_view pattern, std::string_view text)
        {
            size_t p = 0, t = 0, star_p = std::string_view::npos, star_t = 0;
            while (t < text.size())
            {
                if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t]))
                {
                    ++p;
                    ++t;
                }
                else if (p < pattern.size() && pattern[p] == '*')
                {
                    star_p = p++;
                    star_t = t;
                }
                else if (star_p != std::string_view::npos)
                {
                    p = star_p + 1;
                    t = ++star_t;
                }
                else
                {
                    return false;
                }
            }
            while (p < pattern.size() && pattern[p] == '*')
                ++p;
            return p == pattern.size();
        }

        inline bool compare_string(std::string_view actual, FilterOp op, std::string_view literal)
        {
            switch (op)
            {
            case FilterOp::Eq:
                return actual == literal;
            case FilterOp::Ne:
                return actual != literal;
            case FilterOp::Lt:
                return actual < literal;
            case FilterOp::Le:
                return actual <= literal;
            case FilterOp::Gt:
                return actual > literal;
            case FilterOp::Ge:
                return actual >= literal;
            case FilterOp::Glob:
                return glob_match(literal, actual);
            }
            return false;
        }

        template <typename T>
        bool compare_number(T actual, FilterOp op, std::string_view literal)
        {
            T lit{};
            const auto result = std::from_chars(literal.data(), literal.data() + literal.size(), lit);
            // A literal that isn't a number never matches a numeric field
            // (degrade gracefully - e.g. `.width == abc` - rather than an
            // error, matching this project's "expected-missing-data
            // returns empty/false, doesn't throw" convention).
            if (result.ec != std::errc{} || result.ptr != literal.data() + literal.size())
                return false;
            switch (op)
            {
            case FilterOp::Eq:
                return actual == lit;
            case FilterOp::Ne:
                return actual != lit;
            case FilterOp::Lt:
                return actual < lit;
            case FilterOp::Le:
                return actual <= lit;
            case FilterOp::Gt:
                return actual > lit;
            case FilterOp::Ge:
                return actual >= lit;
            case FilterOp::Glob:
                return false; // glob is a string-only operator
            }
            return false;
        }

        /// @brief The bool `literal` names: true, false, 1 or 0, in any case.
        inline std::optional<bool> parse_bool(std::string_view literal)
        {
            const auto is = [&](std::string_view word)
            {
                return std::ranges::equal(literal, word, [](char a, char b)
                                          { return std::tolower(static_cast<unsigned char>(a)) == b; });
            };
            if (literal == "1" || is("true"))
                return true;
            if (literal == "0" || is("false"))
                return false;
            return std::nullopt;
        }

        // A bool has no order, and like a number never matches a literal
        // that isn't one.
        inline bool compare_bool(bool actual, FilterOp op, std::string_view literal)
        {
            const std::optional<bool> wanted = parse_bool(literal);
            if (!wanted)
                return false;
            return op == FilterOp::Eq ? actual == *wanted : op == FilterOp::Ne && actual != *wanted;
        }

        inline bool compare_property_value(const PropertyValue &actual, FilterOp op, const std::string &literal, const FilterUnits &units)
        {
            // An unset optional field is empty: equal only to an empty
            // literal, and never ordered against a value.
            if (!actual.has_value())
                return (op == FilterOp::Eq || op == FilterOp::Ne || op == FilterOp::Glob) && compare_string({}, op, literal);
            if (is_physical_unit(actual.unit))
                return compare_number<double>(to_user_units(actual.double_value, actual.unit, units.user), op, literal);
            if (actual.unit != PropertyValue::Unit::NONE && units.dbu_per_um > 0.0)
                return compare_number<double>(property_value_in_um(actual, units.dbu_per_um), op, literal);
            switch (actual.type)
            {
            case PropertyValue::Type::STRING:
                return compare_string(actual.string_value, op, literal);
            case PropertyValue::Type::INT:
                return compare_number<int64_t>(actual.int_value, op, literal);
            case PropertyValue::Type::DOUBLE:
                return compare_number<double>(actual.double_value, op, literal);
            case PropertyValue::Type::BOOL:
                return compare_bool(actual.int_value != 0, op, literal);
            case PropertyValue::Type::NONE:
                return false;
            }
            return false;
        }

        // evaluate_filter's default: no computed properties.
        struct NoComputed
        {
            template <typename IdT>
            std::optional<PropertyValue> operator()(int, IdT) const
            {
                return std::nullopt;
            }

            template <typename IdT>
            std::optional<PropertyValue> operator()(int, IdT, const Occurrence *) const
            {
                return std::nullopt;
            }
        };

        // The overloads for a target reached through an occurrence
        // reference, declared ahead so the recursive calls below find them.
        template <typename RootT, typename IdT, typename DataT>
        bool walk(const RootT &root, IdT id, const DataT &data, const Occurrence &, const std::vector<std::string> &path, size_t index, FilterOp op,
                  const std::string &literal, const FilterUnits &units);
        template <typename RootT, typename IdT, typename DataT>
        std::optional<PropertyValue> resolve_path(const RootT &root, IdT id, const DataT &data, const Occurrence &, const std::vector<std::string> &path,
                                                  size_t index);

        // Leaf evaluation - shared by both walk() overloads below.
        template <typename DataT>
        bool walk_leaf(const DataT &data, const std::vector<std::string> &path, size_t index, FilterOp op, const std::string &literal, const FilterUnits &units)
        {
            auto value = get_field(data, path[index]);
            return value.has_value() && compare_property_value(*value, op, literal, units);
        }

        // Path resolution once a hop has landed on data with no known id
        // (a non-pooled target - see struct_hpp_j2.py's match_hop() -
        // there's no id concept to propagate further, and none is needed:
        // a non-pooled class's own match_hop() overload never asks for one).
        template <typename RootT, typename DataT>
        bool walk(const RootT &root, const DataT &data, const std::vector<std::string> &path, size_t index, FilterOp op, const std::string &literal, const FilterUnits &units)
        {
            if (index + 1 == path.size())
                return walk_leaf(data, path, index, op, literal, units);
            return match_hop(data, path[index], [&](auto &&...target) -> bool
                              { return walk(root, target..., path, index + 1, op, literal, units); });
        }

        // Path resolution when the current object is pooled - its own id
        // is required so a *further* hop landing on another pooled class
        // can keep going (match_hop()'s pooled overload always needs one).
        template <typename RootT, typename IdT, typename DataT>
        bool walk(const RootT &root, IdT id, const DataT &data, const std::vector<std::string> &path, size_t index, FilterOp op, const std::string &literal, const FilterUnits &units)
        {
            if (index + 1 == path.size())
                return walk_leaf(data, path, index, op, literal, units);
            return match_hop(root, id, data, path[index], [&](auto &&...target) -> bool
                              { return walk(root, target..., path, index + 1, op, literal, units); });
        }

        // A pooled object reached through an occurrence reference: a stored
        // field reads the same in every occurrence.
        template <typename RootT, typename IdT, typename DataT>
        bool walk(const RootT &root, IdT id, const DataT &data, const Occurrence &, const std::vector<std::string> &path, size_t index, FilterOp op,
                  const std::string &literal, const FilterUnits &units)
        {
            return walk(root, id, data, path, index, op, literal, units);
        }

        // Walks the hops of `path` from `index` (every segment but the
        // last) and calls `leaf(id, occurrence)` on each pooled object they
        // reach, until it returns true. `occurrence` is the one the last
        // occurrence reference passed stores, in which that object is
        // named; null if the path passed none.
        template <typename RootT, typename IdT, typename DataT, typename LeafFn>
        bool walk_to_objects(const RootT &root, IdT id, const DataT &data, const std::vector<std::string> &path, size_t index,
                             const Occurrence *occurrence, LeafFn &&leaf)
        {
            if (index + 1 == path.size())
                return leaf(id, occurrence);
            return match_hop(root, id, data, path[index], [&](const auto &...target) -> bool
                             {
                                 if constexpr (sizeof...(target) == 2)
                                 {
                                     const auto &[target_id, target_data] = std::tie(target...);
                                     return walk_to_objects(root, target_id, target_data, path, index + 1, occurrence, leaf);
                                 }
                                 else if constexpr (sizeof...(target) == 3)
                                 {
                                     const auto &[target_id, target_data, target_occurrence] = std::tie(target...);
                                     return walk_to_objects(root, target_id, target_data, path, index + 1, &target_occurrence, leaf);
                                 }
                                 else
                                     return false; // a value, not an object
                             });
        }

        // Chained get_properties paths (e.g. `.terminal.name`) - same
        // two-overload hop-dispatch shape as
        // walk()/walk_leaf() above, but *resolving* a value instead of
        // *comparing* one, so the leaf step is get_field() directly and
        // there's no op/literal to carry through the recursion. A list
        // hop mid-path (match_hop()'s existential "call matcher per
        // element until one returns true" contract) naturally yields
        // "the first element whose remaining path resolves" - the same
        // interpretation `-filter`'s own `.shapes.layer_name == M1`
        // already has for list hops, not a new special case.
        template <typename RootT, typename DataT>
        std::optional<PropertyValue> resolve_path(const RootT &root, const DataT &data, const std::vector<std::string> &path, size_t index)
        {
            if (index + 1 == path.size())
                return get_field(data, path[index]);
            std::optional<PropertyValue> result;
            match_hop(data, path[index], [&](auto &&...target) -> bool
                      { result = resolve_path(root, target..., path, index + 1); return result.has_value(); });
            return result;
        }

        template <typename RootT, typename IdT, typename DataT>
        std::optional<PropertyValue> resolve_path(const RootT &root, IdT id, const DataT &data, const std::vector<std::string> &path, size_t index)
        {
            if (index + 1 == path.size())
                return get_field(data, path[index]);
            std::optional<PropertyValue> result;
            match_hop(root, id, data, path[index], [&](auto &&...target) -> bool
                      { result = resolve_path(root, target..., path, index + 1); return result.has_value(); });
            return result;
        }

        // Through an occurrence reference: a stored field reads the same in
        // every occurrence.
        template <typename RootT, typename IdT, typename DataT>
        std::optional<PropertyValue> resolve_path(const RootT &root, IdT id, const DataT &data, const Occurrence &, const std::vector<std::string> &path,
                                                  size_t index)
        {
            return resolve_path(root, id, data, path, index);
        }
    }

    /// @brief Parse a filter-expression string (see this header's own
    /// grammar comment) into a FilterExpr, or an error message describing
    /// why it couldn't be parsed - a malformed TCL `-filter {...}` string
    /// is expected-user-input-shaped, not a programming bug, so this
    /// reports rather than throws (matching this project's "no exceptions
    /// for expected-missing-data paths" convention).
    inline std::expected<FilterExpr, std::string> parse_filter_expression(std::string_view text)
    {
        return filter_detail::Parser(text).parse();
    }

    /// @brief Parse a property-path string (for
    /// `get_properties`/`report_properties` - `.name`, or chained like
    /// `.terminal.name`) into a plain segment list, or an error message.
    /// A strict subset of the filter-expression grammar's own `path`
    /// production (`'.' IDENT ('.' IDENT)*`, no op/literal) - reuses this
    /// header's own Lexer directly rather than a hand-rolled string split,
    /// so identifier rules never drift from what `-filter` itself accepts.
    inline std::expected<std::vector<std::string>, std::string> parse_property_path(std::string_view text)
    {
        filter_detail::Lexer lexer(text);
        std::vector<std::string> path;

        auto token = lexer.next();
        if (!token)
            return std::unexpected(token.error());
        if (token->kind != filter_detail::Token::Kind::Dot)
            return std::unexpected("expected a property path starting with '.' at '" + token->text + "'");

        while (token->kind == filter_detail::Token::Kind::Dot)
        {
            auto ident = lexer.next_ident();
            if (!ident)
                return std::unexpected(ident.error());
            path.push_back(std::move(ident->text));

            token = lexer.next();
            if (!token)
                return std::unexpected(token.error());
        }

        if (token->kind != filter_detail::Token::Kind::End)
            return std::unexpected("unexpected trailing text starting at '" + token->text + "'");
        if (path.empty())
            return std::unexpected("empty property path");
        return path;
    }

    /// @brief Evaluate a parsed filter expression against one object -
    /// `id`/`data` as `Root::search_x`'s generated `predicate(root, id,
    /// data)` callback already supplies them. Walks `expr.path` through
    /// `match_hop()` for every segment but the last (see struct_hpp_j2.py's
    /// own comment for the two-call-shape contract this relies on),
    /// then compares the leaf field via `get_field()`. `units.dbu_per_um` is the
    /// Technology's scale, for comparing a length/area field in microns;
    /// 0 (no Technology) compares its raw value.
    ///
    /// `computed(index, id)` gives a computed property's value (an
    /// std::optional<PropertyValue>) for a comparison whose `computed` is
    /// set; the default has none. After hops (only `full_name`), it's
    /// `computed(index, id, occurrence)` for each object reached, with the
    /// occurrence the last occurrence reference on the way stores, or null.
    template <typename RootT, typename IdT, typename DataT, typename ComputedFn = filter_detail::NoComputed>
    bool evaluate_filter(const FilterExpr &expr, const RootT &root, IdT id, const DataT &data, const FilterUnits &units = {},
                         const ComputedFn &computed = {})
    {
        switch (expr.kind)
        {
        case FilterExpr::Kind::And:
            for (const auto &child : expr.children)
                if (!evaluate_filter(child, root, id, data, units, computed))
                    return false;
            return true;
        case FilterExpr::Kind::Or:
            for (const auto &child : expr.children)
                if (evaluate_filter(child, root, id, data, units, computed))
                    return true;
            return false;
        case FilterExpr::Kind::Not:
            return !expr.children.empty() && !evaluate_filter(expr.children.front(), root, id, data, units, computed);
        case FilterExpr::Kind::Comparison:
            if (expr.computed >= 0 && expr.path.size() > 1)
                return filter_detail::walk_to_objects(root, id, data, expr.path, 0, nullptr, [&](auto target_id, const Occurrence *occurrence)
                                                      {
                                                          const std::optional<PropertyValue> value = computed(expr.computed, target_id, occurrence);
                                                          return value && filter_detail::compare_property_value(*value, expr.op, expr.literal, units); });
            if (expr.computed >= 0)
            {
                const std::optional<PropertyValue> value = computed(expr.computed, id);
                return value && filter_detail::compare_property_value(*value, expr.op, expr.literal, units);
            }
            if (expr.path.empty())
                return false;
            return filter_detail::walk(root, id, data, expr.path, 0, expr.op, expr.literal, units);
        }
        return false;
    }

    /// @brief Resolve a parsed property path (parse_property_path) to a
    /// single value, starting from `id`/`data` - for
    /// `get_properties`/`report_properties`. Walks every segment but the
    /// last through `match_hop()` exactly like `evaluate_filter` does
    /// (same generated per-class metadata, same list-hop-is-existential
    /// semantics - see filter_detail::resolve_path's own comment), then
    /// resolves the leaf via `get_field()` instead of comparing it.
    /// Returns nullopt if `path` is empty, a hop along the way has no
    /// target (e.g. a list hop with zero elements), or the leaf field
    /// isn't recognized - the caller is expected to have already
    /// validated `path`'s field/hop names are legitimate for this class
    /// (see api.cpp's validate_filter_path) if it wants to distinguish
    /// "structurally invalid path" from "valid path, no data" - this
    /// function itself doesn't distinguish the two, same as get_field()/
    /// match_hop() individually don't.
    template <typename RootT, typename IdT, typename DataT>
    std::optional<PropertyValue> resolve_property_path(const RootT &root, IdT id, const DataT &data, const std::vector<std::string> &path)
    {
        if (path.empty())
            return std::nullopt;
        return filter_detail::resolve_path(root, id, data, path, 0);
    }
}
