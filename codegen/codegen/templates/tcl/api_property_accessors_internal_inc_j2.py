TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd once in api.cpp's anonymous
// namespace: each readable class's property table, as get_properties and
// the Property Viewer show it, with references as the tokens `lk` names
// them by.

// --- Property tables ---
{% for klass in classes %}
std::vector<le::PropertyValue> build_{{klass.to_snake_case()}}_properties(const le::tokens::Lookup &lk, le::{{klass.name}}Id id)
{
    const le::Root &root = lk.root;
    const le::{{klass.name}}Data *data = root.get_{{klass.to_snake_case()}}(id);
    if (!data)
        return {};
    std::vector<le::PropertyValue> properties = le::to_properties(*data, display_dbu_per_um(root));
    {%- for child_field in klass.tcl_child_list_fields() %}
    properties.push_back(le::PropertyValue::make_int("{{child_field.name}}_count", static_cast<int64_t>(root.get_{{klass.to_snake_case()}}_{{child_field.name}}(id).size())));
    {%- endfor %}
    {%- for rf in klass.get_reference_create_fields() %}
    {%- set target = rf._type_klass.to_snake_case() %}
    // to_properties() has no Root to resolve {{rf.name}} against, so it
    // shows a debug string; replace it with the {{rf.type}}'s token{{ "s (a Tcl list)" if rf.is_list else "" }}, as
    // get_{{target}}s returns it{{ ", in the occurrence it was set in" if rf.occurrence else "" }}, or empty when unset or gone.{{ " An element of a list that is reads as {}." if rf.unset_elements else "" }}
    for (le::PropertyValue &property : properties)
    {
        if (property.name != "{{rf.name}}")
            continue;
        property = le::PropertyValue::make_string(
            "{{rf.name}}", reference_tokens(lk, data->{{rf.name}}, [&](le::{{rf.type}}Id ref) { return root.get_{{target}}(ref) != nullptr; },
                                          [](const le::tokens::Lookup &at, le::{{rf.type}}Id ref) { return le::tokens::format_{{target}}_id(at, ref); }{{ ", true" if rf.unset_elements else "" }}));
        break;
    }
    {%- endfor %}
    return properties;
}
{% endfor %}
"""
