TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd inside struct le::tokens::Lookup
// (api/object_tokens.hpp): the current object of every has_current_access
// class beyond the Abstract/Layout/Schematic it names itself, which a
// child's `type:NAME` token resolves within.
{% for klass in current_access_classes %}
{% set snake = klass.to_snake_case() %}
{% if snake not in ("abstract", "layout", "schematic") %}
le::{{klass.name}}Id {{snake}}{};
{% endif %}
{% endfor %}

/// @brief Sets the members above from a view's (or ExtensionContext's)
/// current_<type>() accessors.
template <typename View>
void set_current_from_view([[maybe_unused]] const View &view)
{
{% for klass in current_access_classes %}
{% set snake = klass.to_snake_case() %}
{% if snake not in ("abstract", "layout", "schematic") %}
    {{snake}} = view.current_{{snake}}();
{% endif %}
{% endfor %}
}

/// @brief Sets the members above from a LeHandle's current_<type>_id fields.
template <typename Handle>
void set_current_from_handle([[maybe_unused]] const Handle &handle)
{
{% for klass in current_access_classes %}
{% set snake = klass.to_snake_case() %}
{% if snake not in ("abstract", "layout", "schematic") %}
    {{snake}} = handle.current_{{snake}}_id;
{% endif %}
{% endfor %}
}
"""
