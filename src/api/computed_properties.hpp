#pragma once

// Properties an extension computes when they're read instead of storing
// them (le::ext::Registry::add_property). Kept per ObjectId alternative;
// get_properties, report_properties, -filter and the Properties panel show
// them after the class's stored properties.

#include "database/occurrence.hpp"
#include "generated/api/edit_types.hpp"
#include "generated/database/property.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

struct LeHandle;

namespace le::ext
{
    class ExtensionContext;
}

namespace le
{
    class ReadView;

    /// @brief A computed property's value: none (the object has no value
    /// for it, like an unset field), an integer, a number, text or a bool.
    using ComputedValue = std::variant<std::monostate, int64_t, double, std::string, bool>;

    /// @brief One computed property of a class.
    struct ComputedProperty
    {
        /// @brief The extension that added it.
        std::string extension;
        /// @brief Its property name, without the leading dot.
        std::string name;
        /// @brief DBU or DBU2 for an integer length or area in database
        /// units, shown and compared in microns or square microns.
        PropertyValue::Unit unit = PropertyValue::Unit::NONE;
        std::string description;
        /// @brief Computes it for one object of the class, under the
        /// caller's lock. `ctx` is `extension`'s, on the view's session;
        /// `occurrence` is where the object is read (empty unless
        /// `uses_occurrence`).
        std::function<ComputedValue(ext::ExtensionContext &ctx, const ReadView &view, const ObjectId &id, const Occurrence &occurrence)> get;
        /// @brief Whether `get` reads `occurrence`, which is only worked
        /// out for one that does.
        bool uses_occurrence = false;
    };

    /// @brief The computed properties of ObjectId alternative `kind`, in
    /// registration order.
    const std::vector<ComputedProperty> &computed_properties(size_t kind);

    /// @brief Adds `property` to ObjectId alternative `kind`, refusing a
    /// name that isn't a property name, that the class already has, or
    /// (on a class `property.extension` doesn't own) that doesn't start
    /// with `snake_prefix` and an underscore. Registration happens at
    /// startup, before any session exists.
    std::expected<void, std::string> add_computed_property(size_t kind, ComputedProperty property, std::string_view snake_prefix);

    /// @brief Evaluates `property` for `id` as a PropertyValue named after
    /// it, raw (a DBU value in database units); nullopt for no value. `id`
    /// is read in the occurrence tokens::named_occurrence gives for
    /// `occurrence`. The caller holds `handle`'s lock.
    std::optional<PropertyValue> computed_value(const LeHandle &handle, const ComputedProperty &property, const ObjectId &id,
                                                const Occurrence &occurrence);
}
