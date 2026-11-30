TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd once inside namespace le::tokens in
// object_tokens.cpp, after the helpers it uses: each readable class's
// token resolve/format pair, then the table resolve_token/format_token
// dispatch through.

{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
{%- set id_field = klass.tcl_indexed_id_field() %}
{%- set scope_field = klass.tcl_id_scope_field() %}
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
