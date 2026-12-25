#pragma once
// Object tokens: the text form of an object id that Tcl commands take and
// return (`layer:M1`, `net:u1/n3`, `design:lib/top`, `shape:4294967296`).
// One implementation for the Tcl shim and ReadView/WriteView::resolve_token.
// A named class's token is its name, looked up globally or within the
// current Abstract/Layout/Schematic (a Schematic's objects also by Instance
// path from the current one), or as PARENT/NAME under any other named
// parent (also NAME alone within a current parent); every other class's
// is its packed index and generation.

#include "../database/database.hpp"
#include "../database/occurrence.hpp"
#include "generated/api/edit_types.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace le::tokens
{
    /// @brief What a token resolves against: the database and the current
    /// objects that scope per-parent names.
    struct Lookup
    {
        const Root &root;
        AbstractId abstract;
        LayoutId layout;
        SchematicId schematic;
        /// The occurrence a Schematic's objects are named in: resolving a
        /// token below the current Schematic sets it to the Instances the
        /// token walked (one in the current Schematic clears it), and
        /// formatting names an object of any Schematic on that walk by
        /// the walk's path. Other objects take their shortest path. So a
        /// command that resolves `pin:u2/u1/A` names its net
        /// `net:u2/...`, in the same occurrence.
        mutable Occurrence occurrence;
#include "generated/api/token_lookup_fields.inc"
    };

    /// @brief The Lookup of a ReadView or WriteView.
    template <typename View>
    Lookup lookup(const View &view)
    {
        Lookup lk{view.root(), view.current_abstract(), view.current_layout(), view.current_schematic()};
        lk.set_current_from_view(view);
        return lk;
    }

    /// @brief An id packed into one integer: generation high, index low.
    template <typename IdT>
    int64_t pack(IdT id)
    {
        return (static_cast<int64_t>(id.generation) << 32) | static_cast<int64_t>(id.index);
    }

    template <typename IdT>
    IdT unpack(int64_t packed)
    {
        IdT id{};
        id.index = static_cast<uint32_t>(static_cast<uint64_t>(packed) & 0xFFFFFFFFu);
        id.generation = static_cast<uint32_t>((static_cast<uint64_t>(packed) >> 32) & 0xFFFFFFFFu);
        return id;
    }

    /// @brief The text after `prefix` if `s` starts with it; nullopt for a
    /// null `s` or another prefix. A fixed-prefix compare, so a name
    /// containing ':' still parses.
    std::optional<std::string> strip_prefix(const char *s, std::string_view prefix);

    /// @brief The whole of `digits` as a packed id; nullopt if it isn't one.
    std::optional<int64_t> parse_packed(std::string_view digits);

    /// @brief A numeric token's id; invalid when malformed or of another prefix.
    template <typename IdT>
    IdT resolve_numeric_token(const char *s, std::string_view prefix)
    {
        const std::optional<std::string> digits = strip_prefix(s, prefix);
        if (!digits)
            return IdT{};
        const std::optional<int64_t> packed = parse_packed(*digits);
        return packed ? unpack<IdT>(*packed) : IdT{};
    }

    template <typename IdT>
    std::string format_numeric_token(IdT id, std::string_view prefix)
    {
        return std::string(prefix) + std::to_string(pack(id));
    }

    /// @brief `name` as named from the current Schematic, a '/' or '\' in it
    /// escaped so that it can't be read as a path: `u\/slash` for the
    /// current Schematic's `u/slash`. When `owner` isn't current, below its
    /// escaped Instance path from there - the path of `lk.occurrence` when
    /// that walk reaches `owner`, else the shortest.
    std::string schematic_token_name(const Lookup &lk, SchematicId owner, const std::string &name);

    /// @brief The occurrence `id`'s token names it in: the Instances from
    /// the current Schematic to its own, along `lk.occurrence` when that
    /// walk reaches it, else the shortest way. Empty for an object of the
    /// current Schematic, of one it doesn't reach, or of a class that isn't
    /// a Schematic's (Instance, Net, Port, Pin, NetBus, PortBus).
    Occurrence named_occurrence(const Lookup &lk, const ObjectId &id);

    /// @brief The Schematic an Instance-path token name (`u1/u2/n3`) reaches
    /// from the current one, with `leaf` set to its last segment and
    /// `walked` to the Instances on the way (none for a single segment,
    /// which is in the current one); invalid for a path that leads nowhere.
    SchematicId schematic_of_token_name(const Lookup &lk, const std::string &name, std::string &leaf, Occurrence &walked);

    /// @brief The object an Instance path from the current Schematic names,
    /// its segments escaped as schematic_token_name writes them; else the
    /// current Schematic's object of exactly that name, so a name holding
    /// "/" can be typed unescaped when no path reads the same. Sets
    /// `lk.occurrence` to the path walked to a found object.
    template <typename IdT, typename ByNameFn>
    IdT schematic_object_by_token_name(const Lookup &lk, const std::string &name, ByNameFn &&by_name)
    {
        if (name.find_first_of("/\\") != std::string::npos)
        {
            std::string leaf;
            Occurrence walked;
            const SchematicId owner = schematic_of_token_name(lk, name, leaf, walked);
            if (const IdT id = owner.valid() ? by_name(lk.root, owner, leaf) : IdT{}; id.valid())
            {
                lk.occurrence = std::move(walked);
                return id;
            }
        }
        const IdT id = by_name(lk.root, lk.schematic, name);
        if (id.valid())
            lk.occurrence = {};
        return id;
    }

    /// @brief design:NAME, or design:LIB/NAME when several Libraries have a
    /// Design of that name.
    std::string format_design_id(const Lookup &lk, DesignId id);
    DesignId resolve_design_id(const Lookup &lk, const char *s);

#include "generated/api/object_tokens_decls.inc"

    /// @brief The object `token` names. With `kind` (an ObjectId
    /// alternative's index), a token of another kind fails. The error
    /// names what wasn't found, as the Tcl commands word it.
    std::expected<ObjectId, std::string> resolve_token(const Lookup &lk, std::string_view token,
                                                       std::optional<size_t> kind = std::nullopt);

    /// @brief `id`'s token; just the prefix if it doesn't exist.
    std::string format_token(const Lookup &lk, const ObjectId &id);
}
