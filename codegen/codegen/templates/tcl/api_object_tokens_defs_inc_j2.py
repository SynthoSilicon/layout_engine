TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd once inside namespace le::tokens in
// object_tokens.cpp, after the helpers it uses: each readable class's
// token resolve/format pair, then the table resolve_token/format_token
// dispatch through.

{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
{%- set id_field = klass.tcl_indexed_id_field() %}
{%- set scope_field = klass.tcl_id_scope_field() %}
{%- set parent_field = klass.tcl_id_parent_field() %}
{%- if klass.tcl_id_hand_written %}
// {{klass.name}}'s resolve/format pair is hand-written (object_tokens.cpp).
{% else -%}
constexpr std::string_view k{{klass.name}}Prefix = "{{snake}}:";
{% if id_field -%}
std::string format_{{snake}}_id(const Lookup &lk, le::{{klass.name}}Id id)
{
    const le::{{klass.name}}Data *data = lk.root.get_{{snake}}(id);
    return std::string(k{{klass.name}}Prefix) + (data ? data->{{id_field.name}} : "");
}

le::{{klass.name}}Id resolve_{{snake}}_id(const Lookup &lk, const char *s)
{
    const std::optional<std::string> value = strip_prefix(s, k{{klass.name}}Prefix);
    return value ? lk.root.get_{{snake}}_by_{{id_field.name}}(*value) : le::{{klass.name}}Id{};
}
{% elif scope_field and scope_field.type == "Schematic" -%}
{%- set name_field = klass.tcl_friendly_id_field() %}
std::string format_{{snake}}_id(const Lookup &lk, le::{{klass.name}}Id id)
{
    const le::{{klass.name}}Data *data = lk.root.get_{{snake}}(id);
    return std::string(k{{klass.name}}Prefix) + (data ? schematic_token_name(lk, data->{{scope_field.accessor}}, data->{{name_field.name}}) : "");
}

le::{{klass.name}}Id resolve_{{snake}}_id(const Lookup &lk, const char *s)
{
    const std::optional<std::string> value = strip_prefix(s, k{{klass.name}}Prefix);
    if (!value)
        return le::{{klass.name}}Id{};
    return schematic_object_by_token_name<le::{{klass.name}}Id>(lk, *value, [](const le::Root &root, le::SchematicId schematic, const std::string &name)
                                                               { return root.get_{{snake}}_by_{{name_field.name}}(schematic, name); });
}
{% elif scope_field -%}
{%- set name_field = klass.tcl_friendly_id_field() %}
std::string format_{{snake}}_id(const Lookup &lk, le::{{klass.name}}Id id)
{
    const le::{{klass.name}}Data *data = lk.root.get_{{snake}}(id);
    return std::string(k{{klass.name}}Prefix) + (data ? data->{{name_field.name}} : "");
}

le::{{klass.name}}Id resolve_{{snake}}_id(const Lookup &lk, const char *s)
{
    const std::optional<std::string> value = strip_prefix(s, k{{klass.name}}Prefix);
    return value ? lk.root.get_{{snake}}_by_{{name_field.name}}(lk.{{scope_field._type_klass.to_snake_case()}}, *value) : le::{{klass.name}}Id{};
}
{% elif parent_field -%}
{%- set name_field = klass.tcl_friendly_id_field() %}
{%- set parent_klass = parent_field._type_klass %}
{%- set parent_snake = parent_klass.to_snake_case() %}
{%- set parent_scope = parent_klass.tcl_id_scope_field() %}
{%- set in_path = parent_scope and parent_scope.type == "Schematic" %}
// {{klass.name}}: `{{snake}}:PARENT/NAME`, PARENT being its {{parent_klass.name}}'s
// own token text{% if parent_klass.has_current_access %}; `{{snake}}:NAME` within the current {{parent_klass.name}}{% endif %}.
// A numeric token still resolves.
std::string format_{{snake}}_id(const Lookup &lk, le::{{klass.name}}Id id)
{
    const le::{{klass.name}}Data *data = lk.root.get_{{snake}}(id);
    if (!data)
        return std::string(k{{klass.name}}Prefix);
    constexpr std::string_view parent_prefix = "{{parent_snake}}:";
    const std::string parent = format_{{parent_snake}}_id(lk, data->{{parent_field.name}});
    return std::string(k{{klass.name}}Prefix) + parent.substr(parent_prefix.size()) + "/" + {% if in_path %}hierarchy::escape_segment(data->{{name_field.name}}){% else %}data->{{name_field.name}}{% endif %};
}

le::{{klass.name}}Id resolve_{{snake}}_id(const Lookup &lk, const char *s)
{
    const std::optional<std::string> value = strip_prefix(s, k{{klass.name}}Prefix);
    if (!value)
        return le::{{klass.name}}Id{};
{% if parent_klass.has_current_access %}
    if (const le::{{klass.name}}Id id = lk.root.get_{{snake}}_by_{{name_field.name}}(lk.{{parent_snake}}, *value); id.valid())
        return id;
{% endif %}
    // PARENT/NAME, splitting at each '/' from the right: a parent's own
    // token text may hold '/' (its parent's name, or a Design's library).
    for (size_t slash = value->rfind('/'); slash != std::string::npos && slash > 0; slash = value->rfind('/', slash - 1))
    {
{% if in_path %}
        const std::string leaf = hierarchy::unescape_segment(std::string_view(*value).substr(slash + 1));
{% else %}
        const std::string leaf = value->substr(slash + 1);
{% endif %}
        const le::{{parent_klass.name}}Id parent = resolve_{{parent_snake}}_id(lk, ("{{parent_snake}}:" + value->substr(0, slash)).c_str());
        if (!parent.valid())
            continue;
        if (const le::{{klass.name}}Id id = lk.root.get_{{snake}}_by_{{name_field.name}}(parent, leaf); id.valid())
            return id;
    }
    return resolve_numeric_token<le::{{klass.name}}Id>(s, k{{klass.name}}Prefix);
}
{% else -%}
le::{{klass.name}}Id resolve_{{snake}}_id(const Lookup &, const char *s) { return resolve_numeric_token<le::{{klass.name}}Id>(s, k{{klass.name}}Prefix); }
std::string format_{{snake}}_id(const Lookup &, le::{{klass.name}}Id id) { return format_numeric_token(id, k{{klass.name}}Prefix); }
{% endif %}
{% endif %}
{% endfor %}


// Per ObjectId alternative, in order: its token prefix, whether the token
// is a name, a resolve that also checks the object exists, and a format.
struct TokenKind
{
    std::string_view name;
    bool named;
    std::optional<ObjectId> (*resolve)(const Lookup &, const char *);
    std::string (*format)(const Lookup &, const ObjectId &);
};
constexpr TokenKind kTokenKinds[] = {
{% for klass in classes %}
{% set snake = klass.to_snake_case() %}
    {"{{snake}}", {{'true' if klass.tcl_id_is_name() else 'false'}},
     [](const Lookup &lk, const char *s) -> std::optional<ObjectId>
     {
         const {{klass.name}}Id id = resolve_{{snake}}_id(lk, s);
         return lk.root.get_{{snake}}(id) ? std::optional<ObjectId>(id) : std::nullopt;
     },
     [](const Lookup &lk, const ObjectId &id) { return format_{{snake}}_id(lk, std::get<{{klass.name}}Id>(id)); }},
{% endfor %}
};
static_assert(std::size(kTokenKinds) == std::variant_size_v<ObjectId>);
"""
