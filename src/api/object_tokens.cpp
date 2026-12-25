#include "object_tokens.hpp"

#include "../core/saved_value_check.hpp"
#include "../database/hierarchical_resolver.hpp"
#include "../database/library_helpers.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <span>
#include <unordered_map>
#include <vector>

namespace le::tokens
{
    std::optional<std::string> strip_prefix(const char *s, std::string_view prefix)
    {
        if (!s)
            return std::nullopt;
        const std::string_view sv(s);
        if (!sv.starts_with(prefix))
            return std::nullopt;
        return std::string(sv.substr(prefix.size()));
    }

    std::optional<int64_t> parse_packed(std::string_view digits)
    {
        int64_t packed = 0;
        const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), packed);
        if (digits.empty() || result.ec != std::errc{} || result.ptr != digits.data() + digits.size())
            return std::nullopt;
        return packed;
    }

    namespace
    {
        constexpr std::string_view kDesignPrefix = "design:";

        // Each Schematic the current one reaches, with its Instance path;
        // kept until an edit, or another database or current Schematic.
        const std::unordered_map<SchematicId, std::string> &schematic_paths(const Lookup &lk)
        {
            struct Cache
            {
                uint64_t root = 0; // its serial()
                uint64_t version = 0;
                SchematicId from;
                std::unordered_map<SchematicId, std::string> paths;
            };
            static thread_local Cache cache;
            if (cache.root != lk.root.serial() || cache.version != lk.root.mutation_version() || cache.from != lk.schematic)
                cache = Cache{lk.root.serial(), lk.root.mutation_version(), lk.schematic, hierarchy::schematic_paths(lk.root, lk.schematic)};
            else
                saved_values::check("the Instance path to each Schematic", [&]
                                    { return cache.paths == hierarchy::schematic_paths(lk.root, lk.schematic) ? std::string() : std::string("the hierarchy has changed"); });
            return cache.paths;
        }
    }

    std::string schematic_token_name(const Lookup &lk, SchematicId owner, const std::string &name)
    {
        if (owner == lk.schematic)
            return hierarchy::escape_segment(name);
        if (!lk.occurrence.empty())
        {
            const std::vector<SchematicId> reached = hierarchy::occurrence_schematics(lk.root, lk.schematic, lk.occurrence);
            if (const auto at = std::ranges::find(reached, owner); at != reached.end())
            {
                std::string path;
                for (const InstanceId id : std::span(lk.occurrence.path).first(static_cast<size_t>(at - reached.begin())))
                    path += hierarchy::escape_segment(lk.root.get_instance(id)->name) + "/";
                return path + hierarchy::escape_segment(name);
            }
        }
        const auto &paths = schematic_paths(lk);
        const auto it = paths.find(owner);
        return (it == paths.end() ? std::string() : it->second) + hierarchy::escape_segment(name);
    }

    Occurrence named_occurrence(const Lookup &lk, const ObjectId &id)
    {
        SchematicId owner;
        const auto in_schematic = [&](const auto *data)
        {
            if (data)
                owner = data->schematic;
        };
        if (const auto *instance = std::get_if<InstanceId>(&id))
            in_schematic(lk.root.get_instance(*instance));
        else if (const auto *net = std::get_if<NetId>(&id))
            in_schematic(lk.root.get_net(*net));
        else if (const auto *port = std::get_if<PortId>(&id))
            in_schematic(lk.root.get_port(*port));
        else if (const auto *net_bus = std::get_if<NetBusId>(&id))
            in_schematic(lk.root.get_net_bus(*net_bus));
        else if (const auto *port_bus = std::get_if<PortBusId>(&id))
            in_schematic(lk.root.get_port_bus(*port_bus));
        else if (const auto *pin = std::get_if<PinId>(&id))
        {
            if (const PinData *data = lk.root.get_pin(*pin))
                in_schematic(lk.root.get_instance(data->instance));
        }
        else
            return {};
        Occurrence named;
        if (owner == lk.schematic)
            return named;
        if (!lk.occurrence.empty())
        {
            const std::vector<SchematicId> reached = hierarchy::occurrence_schematics(lk.root, lk.schematic, lk.occurrence);
            if (const auto at = std::ranges::find(reached, owner); at != reached.end())
            {
                named.path.assign(lk.occurrence.path.begin(), lk.occurrence.path.begin() + (at - reached.begin()));
                return named;
            }
        }
        const auto &paths = schematic_paths(lk);
        if (const auto it = paths.find(owner); it != paths.end())
        {
            // The path ends in "/", which split_path refuses.
            const std::string_view path(it->second);
            hierarchy::descend_exact(lk.root, lk.schematic, hierarchy::split_path(path.substr(0, path.size() - 1)), named);
        }
        return named;
    }

    SchematicId schematic_of_token_name(const Lookup &lk, const std::string &name, std::string &leaf, Occurrence &walked)
    {
        const std::vector<std::string> segments = hierarchy::split_path(name);
        if (segments.empty())
            return SchematicId{};
        leaf = segments.back();
        return hierarchy::descend_exact(lk.root, lk.schematic, std::span(segments).first(segments.size() - 1), walked);
    }

    std::string format_design_id(const Lookup &lk, DesignId id)
    {
        const DesignData *design = lk.root.get_design(id);
        if (!design)
            return std::string(kDesignPrefix);
        if (resolve_design_reference(lk.root, design->name) == id)
            return std::string(kDesignPrefix) + design->name;
        const LibraryData *library = lk.root.get_library(design->library);
        return std::string(kDesignPrefix) + (library ? library->name : "") + "/" + design->name;
    }

    DesignId resolve_design_id(const Lookup &lk, const char *s)
    {
        const std::optional<std::string> name = strip_prefix(s, kDesignPrefix);
        return name ? resolve_design_reference(lk.root, *name) : DesignId{};
    }

#include "generated/api/object_tokens_defs.inc"

    std::expected<ObjectId, std::string> resolve_token(const Lookup &lk, std::string_view token, std::optional<size_t> kind)
    {
        const size_t colon = token.find(':');
        const std::string_view prefix = token.substr(0, colon);
        const TokenKind *found = nullptr;
        if (colon != std::string_view::npos)
            for (const TokenKind &k : kTokenKinds)
                if (k.name == prefix)
                    found = &k;
        if (kind && (!found || found != &kTokenKinds[*kind]))
        {
            const std::string_view wanted = kTokenKinds[*kind].name;
            if (found)
                return std::unexpected(std::format("expected a {} token, got a {} token \"{}\"", wanted, found->name, token));
            return std::unexpected(std::format("expected a {} token, got \"{}\"", wanted, token));
        }
        if (!found)
            return std::unexpected(std::format("unknown object token \"{}\" - expected <kind>:<name> or <kind>:<N>", token));
        const std::optional<ObjectId> id = found->resolve(lk, std::string(token).c_str());
        if (!id)
            return std::unexpected(std::format("unknown {} \"{}\" - expected a {}:{} token", found->name, token, found->name,
                                               found->named ? "<name>" : "<N>"));
        return *id;
    }

    std::string format_token(const Lookup &lk, const ObjectId &id)
    {
        return kTokenKinds[id.index()].format(lk, id);
    }
}
