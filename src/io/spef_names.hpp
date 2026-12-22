#pragma once

// SPEF names as SpefReader gives them and SpefWriter writes them, whatever
// characters the file itself declares: `/` between hierarchy levels, `:`
// before a pin or node, `[` `]` around a bus bit, and every other character
// that isn't a letter, digit or `_` behind a backslash (an escaped `\/` is
// part of a name, not a divider).

#include "../database/database.hpp"
#include "../database/occurrence.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace le::spef
{
    /// @brief Whether `c` stands for itself in a name, without a backslash.
    inline bool plain(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '[' || c == ']';
    }

    inline void append_escaped(std::string &out, char c)
    {
        if (!plain(c))
            out += '\\';
        out += c;
    }

    /// @brief A database name as one level of a SPEF name.
    inline std::string escape(std::string_view name)
    {
        std::string out;
        out.reserve(name.size());
        for (const char c : name)
            append_escaped(out, c);
        return out;
    }

    /// @brief `name` with its backslashes undone.
    inline std::string unescape(std::string_view name)
    {
        std::string out;
        out.reserve(name.size());
        for (size_t i = 0; i < name.size(); ++i)
        {
            if (name[i] == '\\' && i + 1 < name.size())
                ++i;
            out += name[i];
        }
        return out;
    }

    /// @brief `inst:pin` or `net:node` at its last unescaped `:`.
    inline std::optional<std::pair<std::string_view, std::string_view>> split_node(std::string_view name)
    {
        std::optional<size_t> at;
        for (size_t i = 0; i < name.size(); ++i)
        {
            if (name[i] == '\\')
                ++i;
            else if (name[i] == ':')
                at = i;
        }
        if (!at)
            return std::nullopt;
        return std::pair{name.substr(0, *at), name.substr(*at + 1)};
    }

    /// @brief The SPEF name of `occurrence`'s last Instance, `u1/u2`; empty
    /// for the top.
    inline std::string path_name(const Root &root, const Occurrence &occurrence)
    {
        std::string out;
        for (const InstanceId id : occurrence.path)
        {
            if (!out.empty())
                out += '/';
            if (const InstanceData *instance = root.get_instance(id))
                out += escape(instance->name);
        }
        return out;
    }

    /// @brief `name` below `path` (a path_name).
    inline std::string below(const std::string &path, std::string_view name)
    {
        return path.empty() ? escape(name) : path + "/" + escape(name);
    }
}
