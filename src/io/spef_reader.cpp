#include "spef_reader.hpp"

#include "spef_names.hpp"

#include <fmt/format.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace le
{
    namespace
    {
        bool is_space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
        bool is_digit(char c) { return c >= '0' && c <= '9'; }

        std::optional<double> number(std::string_view text)
        {
            if (text.starts_with('+'))
                text.remove_prefix(1);
            double value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc() || end != text.data() + text.size() || !std::isfinite(value))
                return std::nullopt;
            return value;
        }

        // A number, or the typical value of a min:typ:max triplet.
        std::optional<double> par_value(std::string_view text)
        {
            const size_t first = text.find(':');
            if (first == std::string_view::npos)
                return number(text);
            const size_t second = text.find(':', first + 1);
            if (second == std::string_view::npos || !number(text.substr(0, first)) || !number(text.substr(second + 1)))
                return std::nullopt;
            return number(text.substr(first + 1, second - first - 1));
        }

        struct Token
        {
            std::string_view text;
            size_t line = 0;
            bool quoted = false;

            /// `*CONN`, not a name-map index (`*12`).
            bool keyword() const { return !quoted && text.size() > 1 && text[0] == '*' && std::isalpha(static_cast<unsigned char>(text[1])); }
            bool index() const { return !quoted && text.size() > 1 && text[0] == '*' && is_digit(text[1]); }
            bool is(std::string_view word) const { return !quoted && text == word; }
        };

        // Whitespace-separated tokens, with `//` and `/* */` comments and
        // "strings". The first error sticks: every later token is empty and
        // peek() is nullptr, so callers check error() once, at the end.
        class Scanner
        {
        public:
            Scanner(std::string_view text, size_t line, std::string_view source) : text_(text), line_(line), source_(source) { advance(); }

            const Token *peek() const { return token_ ? &*token_ : nullptr; }

            Token take(std::string_view what)
            {
                if (!token_)
                {
                    fail(line_, fmt::format("expected {} before the next section or the end of the file", what));
                    return {};
                }
                const Token token = *token_;
                advance();
                return token;
            }
            bool take_if(std::string_view word)
            {
                if (!token_ || !token_->is(word))
                    return false;
                advance();
                return true;
            }
            double take_value(std::string_view what) { return take_parsed(what, par_value); }
            double take_number(std::string_view what) { return take_parsed(what, number); }

            void fail(size_t line, std::string_view what)
            {
                if (!error_)
                    error_ = fmt::format("{}:{}: {}", source_, line, what);
                token_.reset();
            }
            const std::optional<std::string> &error() const { return error_; }

        private:
            template <typename Parse>
            double take_parsed(std::string_view what, Parse &&parse)
            {
                const Token token = take(what);
                if (error_)
                    return 0;
                const std::optional<double> value = parse(token.text);
                if (!value)
                    fail(token.line, fmt::format("expected {}, found '{}'", what, token.text));
                return value.value_or(0);
            }

            void advance()
            {
                token_.reset();
                if (error_)
                    return;
                const size_t n = text_.size();
                while (at_ < n)
                {
                    const char c = text_[at_];
                    if (c == '\n')
                    {
                        ++line_;
                        ++at_;
                    }
                    else if (is_space(c))
                        ++at_;
                    else if (c == '/' && at_ + 1 < n && text_[at_ + 1] == '/')
                        at_ = std::min(text_.find('\n', at_), n);
                    else if (c == '/' && at_ + 1 < n && text_[at_ + 1] == '*')
                    {
                        const size_t end = text_.find("*/", at_ + 2);
                        if (end == std::string_view::npos)
                            return fail(line_, "a comment isn't closed");
                        line_ += static_cast<size_t>(std::ranges::count(text_.substr(at_, end - at_), '\n'));
                        at_ = end + 2;
                    }
                    else if (c == '"')
                    {
                        const size_t end = text_.find_first_of("\"\n", at_ + 1);
                        if (end == std::string_view::npos || text_[end] != '"')
                            return fail(line_, "a string isn't closed");
                        token_ = Token{text_.substr(at_ + 1, end - at_ - 1), line_, true};
                        at_ = end + 1;
                        return;
                    }
                    else
                    {
                        const size_t start = at_;
                        while (at_ < n && !is_space(text_[at_]))
                            at_ += text_[at_] == '\\' && at_ + 1 < n && text_[at_ + 1] != '\n' ? 2 : 1;
                        token_ = Token{text_.substr(start, at_ - start), line_, false};
                        return;
                    }
                }
            }

            std::string_view text_;
            size_t at_ = 0;
            size_t line_;
            std::string_view source_;
            std::optional<Token> token_;
            std::optional<std::string> error_;
        };

        // The header: what the nets' names and values mean.
        struct Header
        {
            char divider = '/';
            char delimiter = ':';
            char bus_open = '[';
            // Unset when the file gives a prefix only (`d:3`).
            std::optional<char> bus_close = ']';
            double farads = 1e-12;
            double ohms = 1;
            std::unordered_map<uint64_t, std::string> names;
            size_t ignored_sections = 0;

            // A name as the file writes it, in spef_names.hpp's form.
            std::string canonical(std::string_view raw) const
            {
                std::string out;
                out.reserve(raw.size());
                for (size_t i = 0; i < raw.size(); ++i)
                {
                    const char c = raw[i];
                    if (c == '\\' && i + 1 < raw.size())
                        spef::append_escaped(out, raw[++i]);
                    else if (c == divider)
                        out += '/';
                    else if (c == delimiter)
                        out += ':';
                    else if (c == bus_open && bus_close)
                        out += '[';
                    else if (bus_close && c == *bus_close)
                        out += ']';
                    else if (c == bus_open)
                    {
                        size_t end = i + 1;
                        while (end < raw.size() && is_digit(raw[end]))
                            ++end;
                        const bool bit = end > i + 1 && (end == raw.size() || raw[end] == divider || raw[end] == delimiter);
                        if (!bit)
                        {
                            spef::append_escaped(out, c);
                            continue;
                        }
                        out += '[';
                        out += raw.substr(i + 1, end - i - 1);
                        out += ']';
                        i = end - 1;
                    }
                    else
                        spef::append_escaped(out, c);
                }
                return out;
            }

            // A pin's or node's name. In a file whose divider and delimiter
            // are one character, the last one is the delimiter; a port has
            // none.
            std::string node_name(Scanner &scan, const Token &token) const
            {
                std::string out = name(scan, token);
                if (divider != delimiter)
                    return out;
                size_t last = std::string::npos;
                for (size_t i = 0; i < out.size(); ++i)
                    if (out[i] == '\\')
                        ++i;
                    else if (out[i] == '/')
                        last = i;
                if (last != std::string::npos)
                    out[last] = ':';
                return out;
            }

            // A name token with its name-map index, if any, looked up:
            // `*12`, `*12:3`, `*12/u1`.
            std::string name(Scanner &scan, const Token &token) const
            {
                if (!token.index())
                    return canonical(token.text);
                uint64_t index = 0;
                const char *const end = token.text.data() + token.text.size();
                const auto [rest, error] = std::from_chars(token.text.data() + 1, end, index);
                const auto mapped = error == std::errc() ? names.find(index) : names.end();
                if (mapped == names.end())
                {
                    scan.fail(token.line, fmt::format("'{}' isn't in the *NAME_MAP", token.text));
                    return {};
                }
                return mapped->second + canonical(std::string_view(rest, static_cast<size_t>(end - rest)));
            }
        };

        double take_unit(Scanner &scan, std::string_view keyword, std::initializer_list<std::pair<std::string_view, double>> units)
        {
            const double scale = scan.take_number(fmt::format("a {} multiplier", keyword));
            const Token unit = scan.take(fmt::format("a {} unit", keyword));
            if (scan.error())
                return 0;
            std::string upper(unit.text);
            for (char &c : upper)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            for (const auto &[name, si] : units)
                if (upper == name)
                {
                    if (!(scale > 0))
                        scan.fail(unit.line, fmt::format("a {} multiplier must be positive", keyword));
                    return scale * si;
                }
            scan.fail(unit.line, fmt::format("'{}' isn't a {} unit", unit.text, keyword));
            return 0;
        }

        // Up to the next keyword that isn't one of the section's own.
        void skip_section(Scanner &scan, std::initializer_list<std::string_view> own = {})
        {
            while (const Token *token = scan.peek())
            {
                if (token->keyword() && std::ranges::find(own, token->text) == own.end())
                    return;
                scan.take("");
            }
        }

        std::expected<Header, std::string> parse_header(std::string_view text, std::string_view source)
        {
            Header header;
            Scanner scan(text, 1, source);
            if (const Token *first = scan.peek(); !scan.error() && !(first && first->is("*SPEF")))
                scan.fail(first ? first->line : 1, "a SPEF file starts with *SPEF");
            // Converted once the whole header is read: *DIVIDER and the
            // like may follow the map.
            std::vector<std::pair<uint64_t, std::string_view>> map;
            const auto one_character = [&](const Token &keyword) -> char
            {
                const Token value = scan.take("a character");
                if (!scan.error() && value.text.size() != 1)
                    scan.fail(value.line, fmt::format("{} must be one character, not '{}'", keyword.text, value.text));
                return scan.error() ? '\0' : value.text[0];
            };
            while (scan.peek())
            {
                const Token keyword = scan.take("a header keyword");
                if (!keyword.keyword())
                    scan.fail(keyword.line, fmt::format("expected a header keyword, found '{}'", keyword.text));
                else if (keyword.is("*SPEF") || keyword.is("*DESIGN") || keyword.is("*DATE") || keyword.is("*VENDOR") || keyword.is("*PROGRAM") ||
                         keyword.is("*VERSION"))
                    scan.take("a string");
                else if (keyword.is("*DESIGN_FLOW") || keyword.is("*POWER_NETS") || keyword.is("*GROUND_NETS"))
                    skip_section(scan);
                else if (keyword.is("*DIVIDER"))
                    header.divider = one_character(keyword);
                else if (keyword.is("*DELIMITER"))
                    header.delimiter = one_character(keyword);
                else if (keyword.is("*BUS_DELIMITER"))
                {
                    const Token open = scan.take("a bus delimiter");
                    std::string characters(open.text);
                    if (const Token *close = scan.peek(); close && !close->keyword() && characters.size() == 1)
                        characters += scan.take("").text;
                    if (!scan.error() && (characters.empty() || characters.size() > 2))
                        scan.fail(open.line, "*BUS_DELIMITER takes one or two characters");
                    if (scan.error())
                        break;
                    header.bus_open = characters[0];
                    header.bus_close = characters.size() == 2 ? std::optional(characters[1]) : std::nullopt;
                }
                else if (keyword.is("*T_UNIT"))
                    take_unit(scan, keyword.text, {{"S", 1.0}, {"MS", 1e-3}, {"US", 1e-6}, {"NS", 1e-9}, {"PS", 1e-12}, {"FS", 1e-15}});
                else if (keyword.is("*C_UNIT"))
                    header.farads = take_unit(scan, keyword.text, {{"F", 1.0}, {"MF", 1e-3}, {"UF", 1e-6}, {"NF", 1e-9}, {"PF", 1e-12}, {"FF", 1e-15}});
                else if (keyword.is("*R_UNIT"))
                    header.ohms = take_unit(scan, keyword.text, {{"OHM", 1.0}, {"KOHM", 1e3}, {"MOHM", 1e6}});
                else if (keyword.is("*L_UNIT"))
                    take_unit(scan, keyword.text, {{"HENRY", 1.0}, {"MH", 1e-3}, {"UH", 1e-6}, {"NH", 1e-9}});
                else if (keyword.is("*NAME_MAP"))
                {
                    while (const Token *next = scan.peek())
                    {
                        if (!next->index())
                            break;
                        const Token index = scan.take("");
                        uint64_t value = 0;
                        const char *const end = index.text.data() + index.text.size();
                        if (const auto [rest, error] = std::from_chars(index.text.data() + 1, end, value); error != std::errc() || rest != end)
                            scan.fail(index.line, fmt::format("'{}' isn't a name-map index", index.text));
                        map.emplace_back(value, scan.take("a mapped name").text);
                    }
                }
                else if (keyword.is("*PORTS") || keyword.is("*PHYSICAL_PORTS"))
                    skip_section(scan, {"*C", "*L", "*S", "*D"});
                else if (keyword.is("*DEFINE") || keyword.is("*PDEFINE"))
                {
                    ++header.ignored_sections;
                    skip_section(scan);
                }
                else
                    scan.fail(keyword.line, fmt::format("'{}' isn't a SPEF header keyword", keyword.text));
            }
            if (scan.error())
                return std::unexpected(*scan.error());
            header.names.reserve(map.size());
            for (const auto &[index, name] : map)
                header.names[index] = header.canonical(name);
            return header;
        }

        // One net's section, numbering nodes as names first appear;
        // finish() renumbers them as SpefNet documents.
        class NetParser
        {
        public:
            NetParser(std::string_view text, size_t line, std::string_view source, const Header &header) : scan_(text, line, source), header_(header) {}

            std::expected<SpefNet, std::string> parse()
            {
                const Token head = scan_.take("*D_NET or *R_NET");
                const bool reduced = head.is("*R_NET");
                net_.line = head.line;
                net_.name = take_name("a net name");
                scan_.take_value("the net's total capacitance");
                if (scan_.take_if("*V"))
                    scan_.take_value("a routing confidence");
                while (const Token *next = scan_.peek())
                {
                    if (next->is("*END"))
                        break;
                    const Token keyword = scan_.take("");
                    if (keyword.is("*CONN"))
                        conn_section();
                    else if (reduced ? !reduced_section(keyword) : !network_section(keyword))
                        scan_.fail(keyword.line, fmt::format("'{}' isn't allowed in {}", keyword.text, head.text));
                }
                if (const Token end = scan_.take("*END"); !scan_.error() && scan_.peek())
                    scan_.fail(scan_.peek()->line, fmt::format("'{}' after the net's *END", scan_.peek()->text));
                if (reduced && net_.conns.empty() && !driver_.empty() && !driver_.starts_with(net_.name + ":"))
                    add_conn(driver_, !spef::split_node(driver_));
                resolve_couplings();
                if (scan_.error())
                    return std::unexpected(*scan_.error());
                finish();
                return std::move(net_);
            }

        private:
            std::string take_name(std::string_view what)
            {
                const Token token = scan_.take(what);
                return scan_.error() ? std::string() : header_.name(scan_, token);
            }

            std::string take_node(std::string_view what)
            {
                const Token token = scan_.take(what);
                return scan_.error() ? std::string() : header_.node_name(scan_, token);
            }

            uint32_t node(std::string name)
            {
                const auto [at, added] = nodes_.try_emplace(std::move(name), static_cast<uint32_t>(net_.nodes.size()));
                if (added)
                {
                    net_.nodes.push_back(at->first);
                    locations_.emplace_back();
                }
                return at->second;
            }

            uint32_t add_conn(std::string name, bool port)
            {
                const uint32_t id = node(std::move(name));
                if (connected_.insert(id).second)
                    net_.conns.push_back({id, port});
                return id;
            }

            SpefNet::Location take_location()
            {
                // Far past any layout, and still an int64_t in dbu.
                constexpr double kLimit = 1e12;
                const size_t line = scan_.peek() ? scan_.peek()->line : 0;
                const double x = scan_.take_number("an x coordinate"), y = scan_.take_number("a y coordinate");
                if (std::abs(x) > kLimit || std::abs(y) > kLimit)
                    scan_.fail(line, "a coordinate is out of range");
                return {x, y};
            }

            void conn_section()
            {
                while (scan_.peek())
                {
                    const bool port = scan_.peek()->is("*P");
                    if (port || scan_.peek()->is("*I"))
                    {
                        scan_.take("");
                        const uint32_t id = add_conn(port ? take_name("a connection name") : take_node("a connection name"), port);
                        const Token direction = scan_.take("a direction (I, O or B)");
                        if (!scan_.error() && direction.text != "I" && direction.text != "O" && direction.text != "B")
                            scan_.fail(direction.line, fmt::format("'{}' isn't a direction (I, O or B)", direction.text));
                        conn_attributes(id);
                    }
                    else if (scan_.take_if("*N"))
                    {
                        const uint32_t id = node(take_node("an internal node name"));
                        if (const Token c = scan_.take("*C"); !scan_.error() && !c.is("*C"))
                            scan_.fail(c.line, fmt::format("expected *C after *N, found '{}'", c.text));
                        locations_[id] = take_location();
                    }
                    else
                        return;
                }
            }

            void conn_attributes(uint32_t id)
            {
                while (scan_.peek())
                {
                    if (scan_.take_if("*C"))
                        locations_[id] = take_location();
                    else if (scan_.take_if("*L"))
                        scan_.take_value("a load");
                    else if (scan_.take_if("*S"))
                    {
                        scan_.take_value("a slew");
                        scan_.take_value("a slew");
                        // Optional slew thresholds.
                        while (scan_.peek() && par_value(scan_.peek()->text))
                            scan_.take("");
                    }
                    else if (scan_.take_if("*D"))
                        scan_.take("a cell");
                    else
                        return;
                }
            }

            bool network_section(const Token &keyword)
            {
                if (keyword.is("*CAP"))
                    elements([&](std::string a, std::string b, double value, size_t line) {
                        if (b.empty())
                            net_.capacitors.push_back({node(std::move(a)), value * header_.farads});
                        else
                            couplings_.push_back({std::move(a), std::move(b), value * header_.farads, line});
                    }, /*ground=*/true);
                else if (keyword.is("*RES"))
                    elements([&](std::string a, std::string b, double value, size_t) {
                        const uint32_t from = node(std::move(a));
                        net_.resistors.push_back({from, node(std::move(b)), value * header_.ohms});
                    });
                else if (keyword.is("*INDUC"))
                    elements([&](std::string, std::string, double, size_t) { ++net_.inductors; });
                else
                    return false;
                return true;
            }

            // `id node node value` entries; with `ground`, also `id node value`.
            template <typename Add>
            void elements(Add &&add, bool ground = false)
            {
                while (scan_.peek() && !scan_.peek()->keyword())
                {
                    const Token id = scan_.take("");
                    if (!number(id.text))
                        return scan_.fail(id.line, fmt::format("expected an element number, found '{}'", id.text));
                    std::string a = take_node("a node name"), b;
                    double value = 0;
                    if (const Token *next = scan_.peek(); ground && next && par_value(next->text))
                        value = scan_.take_value("a value");
                    else
                    {
                        b = take_node("a node name");
                        value = scan_.take_value("a value");
                    }
                    if (value < 0)
                        scan_.fail(id.line, fmt::format("negative value {}", value));
                    if (scan_.error())
                        return;
                    add(std::move(a), std::move(b), value, id.line);
                }
            }

            bool reduced_section(const Token &keyword)
            {
                // Each driver has its own pi model; the first is kept.
                if (keyword.is("*DRIVER"))
                {
                    std::string name = take_node("a driver pin");
                    if (driver_.empty())
                        driver_ = std::move(name);
                }
                else if (keyword.is("*CELL"))
                    scan_.take("a cell");
                else if (keyword.is("*C2_R1_C1"))
                {
                    const double c2 = scan_.take_value("a *C2_R1_C1 value");
                    const double r = scan_.take_value("a *C2_R1_C1 value");
                    const double c1 = scan_.take_value("a *C2_R1_C1 value");
                    if (c1 < 0 || r < 0 || c2 < 0)
                        scan_.fail(keyword.line, "negative *C2_R1_C1 value");
                    if (!net_.reduced)
                        net_.reduced = SpefNet::Reduced{.near = c2 * header_.farads, .r = r * header_.ohms, .far = c1 * header_.farads};
                }
                else if (keyword.is("*LOADS"))
                    skip_section(scan_, {"*RC", "*Q", "*K"});
                else
                    return false;
                return true;
            }

            // Which end of each coupling is this net's: a node named
            // elsewhere in it, or one named after it (`net:3`).
            void resolve_couplings()
            {
                const std::string own = net_.name + ":";
                for (const NamedCoupling &c : couplings_)
                    for (const std::string *end : {&c.a, &c.b})
                        if (end->starts_with(own))
                            node(*end);
                std::map<std::pair<uint32_t, std::string_view>, size_t> seen;
                for (const NamedCoupling &c : couplings_)
                {
                    const bool first = nodes_.contains(c.a);
                    if (!first && !nodes_.contains(c.b))
                        return scan_.fail(c.line, fmt::format("a coupling capacitance between {} and {}, neither on net {}", c.a, c.b, net_.name));
                    const uint32_t mine = nodes_.at(first ? c.a : c.b);
                    const std::string &other = first ? c.b : c.a;
                    const auto [at, added] = seen.try_emplace({mine, other}, net_.couplings.size());
                    if (added)
                        net_.couplings.push_back({mine, other, c.farads});
                    else
                        net_.couplings[at->second].farads += c.farads;
                }
            }

            void finish()
            {
                std::vector<uint32_t> order;
                order.reserve(net_.nodes.size());
                std::vector<bool> placed(net_.nodes.size(), false);
                for (const SpefNet::Conn &conn : net_.conns)
                {
                    order.push_back(conn.node);
                    placed[conn.node] = true;
                }
                const auto internal = static_cast<std::ptrdiff_t>(order.size());
                for (uint32_t i = 0; i < placed.size(); ++i)
                    if (!placed[i])
                        order.push_back(i);
                std::sort(order.begin() + internal, order.end(), [&](uint32_t a, uint32_t b) { return net_.nodes[a] < net_.nodes[b]; });

                std::vector<uint32_t> renumbered(order.size());
                std::vector<std::string> names(order.size());
                const bool located = std::ranges::all_of(locations_, [](const auto &location) { return location.has_value(); });
                for (uint32_t i = 0; i < order.size(); ++i)
                {
                    renumbered[order[i]] = i;
                    names[i] = std::move(net_.nodes[order[i]]);
                    if (located)
                        net_.locations.push_back(*locations_[order[i]]);
                }
                net_.nodes = std::move(names);
                for (SpefNet::Conn &conn : net_.conns)
                    conn.node = renumbered[conn.node];
                for (SpefNet::Resistor &r : net_.resistors)
                    r = {renumbered[r.a], renumbered[r.b], r.ohms};
                for (SpefNet::Capacitor &c : net_.capacitors)
                    c.node = renumbered[c.node];
                for (SpefNet::Coupling &c : net_.couplings)
                    c.node = renumbered[c.node];
            }

            struct NamedCoupling
            {
                std::string a;
                std::string b;
                double farads = 0;
                size_t line = 0;
            };

            Scanner scan_;
            const Header &header_;
            SpefNet net_;
            std::unordered_map<std::string, uint32_t> nodes_;
            std::vector<std::optional<SpefNet::Location>> locations_;
            std::unordered_set<uint32_t> connected_; // net_.conns' nodes
            std::vector<NamedCoupling> couplings_;
            std::string driver_;
        };

        // Where a net's section starts.
        struct Section
        {
            size_t offset = 0;
            size_t line = 0;
            bool ignored = false; // *D_PNET, *R_PNET
        };

        std::optional<Section> section_at(std::string_view token, size_t offset, size_t line)
        {
            if (token == "*D_NET" || token == "*R_NET")
                return Section{offset, line, false};
            if (token == "*D_PNET" || token == "*R_PNET")
                return Section{offset, line, true};
            return std::nullopt;
        }

        // Every net section, found by the first word of each line, or the
        // one after an *END.
        std::vector<Section> sections_by_line(std::string_view text)
        {
            std::vector<Section> sections;
            size_t line = 1;
            for (size_t at = 0; at < text.size(); ++line)
            {
                const size_t end = std::min(text.find('\n', at), text.size());
                for (bool more = true; more;)
                {
                    more = false;
                    while (at < end && is_space(text[at]))
                        ++at;
                    if (at == end || text[at] != '*')
                        break;
                    size_t stop = at;
                    while (stop < end && !is_space(text[stop]))
                        ++stop;
                    const std::string_view word = text.substr(at, stop - at);
                    if (const auto section = section_at(word, at, line))
                        sections.push_back(*section);
                    more = word == "*END";
                    at = stop;
                }
                at = end + 1;
            }
            return sections;
        }

        // The same with a full scan, for a file with a block comment, which
        // may hold lines that look like sections.
        std::vector<Section> sections_by_token(std::string_view text)
        {
            std::vector<Section> sections;
            Scanner scan(text, 1, "");
            while (scan.peek())
            {
                const Token token = scan.take("");
                if (token.keyword())
                    if (const auto section = section_at(token.text, static_cast<size_t>(token.text.data() - text.data()), token.line))
                        sections.push_back(*section);
            }
            return sections;
        }
    }

    std::expected<SpefFile, std::string> parse_spef(std::string_view text, std::string_view source)
    {
        const std::vector<Section> sections = text.contains("/*") ? sections_by_token(text) : sections_by_line(text);
        const std::expected<Header, std::string> header = parse_header(text.substr(0, sections.empty() ? text.size() : sections.front().offset), source);
        if (!header)
            return std::unexpected(header.error());

        std::vector<std::expected<SpefNet, std::string>> nets(sections.size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, sections.size(), 16), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t i = range.begin(); i != range.end(); ++i)
            {
                if (sections[i].ignored)
                    continue;
                const size_t end = i + 1 < sections.size() ? sections[i + 1].offset : text.size();
                nets[i] = NetParser(text.substr(sections[i].offset, end - sections[i].offset), sections[i].line, source, *header).parse();
            }
        });

        SpefFile file{.nets = {}, .inductors = 0, .ignored_sections = header->ignored_sections};
        file.nets.reserve(nets.size());
        for (size_t i = 0; i < nets.size(); ++i)
        {
            if (!nets[i])
                return std::unexpected(std::move(nets[i].error()));
            if (sections[i].ignored)
            {
                ++file.ignored_sections;
                continue;
            }
            file.inductors += nets[i]->inductors;
            file.nets.push_back(std::move(*nets[i]));
        }
        return file;
    }
}
