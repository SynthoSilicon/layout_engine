TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd once in le_tcl_shim.cpp after its
// anonymous namespace, whose helpers (read_view/write_view,
// fail/fail_text/status, properties_of and the search results) it uses,
// and after api/object_tokens.hpp's token resolve/format pairs. Each command opens one
// view and reports a failure's reason through last_error_cmd.

// --- Property tables ---
{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
// 1 if `id` is a well-formed token naming an object that exists. A
// numeric token resolves by its form alone, so a deleted object's id is
// looked up too. Lets get_properties fail on a token that names no object
// and a create_/update_<type> proc reject a reference flag that doesn't
// resolve instead of leaving it unset.
int {{snake}}_token_resolves(const char *id)
{
    const le::ReadView view = read_view();
    return view.root().get_{{snake}}(resolve_{{snake}}_id(lookup(view), id)) ? 1 : 0;
}

int {{snake}}_property_count(const char *id)
{
    const le::ReadView view = read_view();
    return static_cast<int>(properties_of_token(view, id, resolve_{{snake}}_id, /*start=*/true).size());
}

const char *{{snake}}_property_name(const char *id, int index)
{
    const le::ReadView view = read_view();
    return property_name_at(properties_of_token(view, id, resolve_{{snake}}_id), index);
}

const char *{{snake}}_property_value(const char *id, int index)
{
    const le::ReadView view = read_view();
    return property_value_at(properties_of_token(view, id, resolve_{{snake}}_id), index);
}

const char *{{snake}}_property_path(const char *id, const char *path)
{
    const le::ReadView view = read_view();
    return property_at_path(view, id, resolve_{{snake}}_id, path);
}
{% endfor %}

// --- is_child list fields: space-separated friendly-id lists. ---
{% for klass in classes %}
{%- for child_field in klass.tcl_child_list_fields() %}
const char *{{klass.to_snake_case()}}_{{child_field.name}}(const char *id)
{
    const le::ReadView view = read_view();
    const Lookup lk = lookup(view);
    return return_string(join_ids(lk.root.get_{{klass.to_snake_case()}}_{{child_field.name}}(resolve_{{klass.to_snake_case()}}_id(lk, id)),
                                  [&](le::{{child_field._type_klass.name}}Id child) { return format_{{child_field._type_klass.to_snake_case()}}_id(lk, child); }));
}
{% endfor -%}
{% endfor %}

// --- current_<type>_cmd()/set_current_<type>_cmd(), behind the one
// current_<type> ?id? proc. ---
{% for klass in current_access_classes %}
{%- set snake = klass.to_snake_case() %}
const char *current_{{snake}}_cmd()
{
    const le::ReadView view = read_view();
    const le::{{klass.name}}Id id = view.current_{{snake}}();
    return return_string(id.valid() ? format_{{snake}}_id(lookup(view), id) : std::string());
}

int set_current_{{snake}}_cmd(const char *id)
{
    le::WriteView view = write_view();
    return status(view.set_current_{{snake}}(resolve_{{snake}}_id(lookup(view), id)));
}
{% endfor %}

// --- get_<type>: the count found (-1 for a bad -filter or an -of token
// naming no object, the reason in last_error_cmd), each read back by
// get_<type>_at. ---
{% for klass in classes %}
{%- set scope = search_scopes[klass.name] %}
{%- set id_field = klass.tcl_friendly_id_field() %}
{%- set snake = klass.to_snake_case() %}
{%- set plural = klass.tcl_plural_snake_case() %}
int get_{{plural}}_cmd({% for op in scope.of_params %}const char *of_{{op.parent_field.name}}, {% endfor %}{% if id_field %}const char *name_expression, {% endif %}const char *filter_expression)
{
    const le::ReadView view = read_view();
    const Lookup lk = lookup(view);
    le::{{klass.name}}Query query;
    {%- for op in scope.of_params %}
    query.of_{{op.parent_field.name}} = resolve_{{op.parent_klass.to_snake_case()}}_id(lk, of_{{op.parent_field.name}});
    if (unknown_of_token("get_{{plural}}", of_{{op.parent_field.name}}, view.root().get_{{op.parent_klass.to_snake_case()}}(query.of_{{op.parent_field.name}})))
        return -1;
    {%- endfor %}
    {%- if id_field %}
    query.name = name_expression ? name_expression : "";
    {%- endif %}
    query.filter = filter_expression ? filter_expression : "";
    query.occurrence = lk.occurrence;
    const std::expected<std::vector<le::{{klass.name}}Id>, std::string> found = view.get_{{plural}}(query);
    if (!found)
        return fail("get_{{plural}}: invalid -filter expression: " + found.error(), -1);
    return keep_search_results(*found, [&](le::{{klass.name}}Id id) { return format_{{snake}}_id(lk, id); });
}

const char *get_{{plural}}_at(int index)
{
    return search_result_at(index);
}
{% endfor %}

// --- create_<type>: each parent token resolved, the arguments converted
// (create_<type>_native), the new object's token back, or "" with the
// reason in last_error_cmd. ---
{% for klass in classes if klass.get_owner_fields() %}
// A {{klass.name}} owner from its option's name (the Tcl flag, e.g. "route")
// and that owner's token; unset if either is unknown.
le::{{klass.owner_type_name()}} resolve_{{klass.to_snake_case()}}_owner(const Lookup &lk, const char *kind, const char *id)
{
    const std::string name = kind ? kind : "";
{%- for f in klass.get_owner_fields() %}
    if (name == "{{f.name}}")
        return le::{{klass.owner_type_name()}}::{{f.name}}(resolve_{{f._parent_klass.to_snake_case()}}_id(lk, id));
{%- endfor %}
    return le::{{klass.owner_type_name()}}{};
}
{% endfor %}
{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
std::expected<le::{{klass.name}}Id, std::string> create_{{snake}}_native(le::WriteView &view{% if klass.create_native_params() %}, {{klass.create_native_params()}}{% endif %})
{
{{emit.tcl_shim.create_native_body(klass)}}
}

const char *create_{{snake}}_cmd({{klass.create_shim_params()}})
{
    le::WriteView view = write_view();
    [[maybe_unused]] const Lookup lk = lookup(view);
    const std::expected<le::{{klass.name}}Id, std::string> created = create_{{snake}}_native(view{% if klass.create_shim_forward_args() %}, {{klass.create_shim_forward_args()}}{% endif %});
    if (!created)
        return fail_text("create_{{snake}}: " + created.error());
    return return_string(format_{{snake}}_id(lookup(view), *created));
}
{% endfor %}

// --- update_<type>: formats the id resolved before the update, so a
// rename (Terminal's name-based token) still returns the object's token. ---
{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
std::expected<void, std::string> update_{{snake}}_native(le::WriteView &view, {{klass.update_native_params()}})
{
{{emit.tcl_shim.update_native_body(klass)}}
}

const char *update_{{snake}}_cmd({{klass.update_shim_params()}})
{
    le::WriteView view = write_view();
    const Lookup lk = lookup(view);
    const le::{{klass.name}}Id typed_id = resolve_{{snake}}_id(lk, id);
    const std::expected<void, std::string> updated = update_{{snake}}_native(view, typed_id{% if klass.update_shim_forward_args() %}, {{klass.update_shim_forward_args()}}{% endif %});
    if (!updated)
        return fail_text("update_{{snake}}: " + updated.error());
    return return_string(format_{{snake}}_id(lookup(view), typed_id));
}
{% endfor %}

// --- delete_<type>: `ids` is the tokens, deleted together: all or
// nothing, one undo step. ---
{% for klass in classes %}
{%- set snake = klass.to_snake_case() %}
int delete_{{snake}}_cmd(const std::vector<std::string> &ids)
{
    le::WriteView view = write_view();
    const Lookup lk = lookup(view);
    std::vector<le::{{klass.name}}Id> resolved;
    resolved.reserve(ids.size());
    for (const std::string &token : ids)
        resolved.push_back(resolve_{{snake}}_id(lk, token.c_str()));
    if (resolved.empty())
        return fail("delete_{{snake}}: no ids given");
    const std::expected<void, std::string> deleted = view.delete_{{snake}}_batch(resolved);
    return deleted ? 0 : fail("delete_{{snake}}: " + deleted.error());
}
{% endfor %}
"""
