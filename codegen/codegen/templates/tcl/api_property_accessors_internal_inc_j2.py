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
    // to_properties() has no Root to resolve {{rf.name}} against, so it
    // shows a debug string; replace it with the {{rf.type}}'s token, as
    // get_{{rf._type_klass.to_snake_case()}}s returns it, or empty when unset.
    for (le::PropertyValue &property : properties)
    {
        if (property.name != "{{rf.name}}")
            continue;
        property = le::PropertyValue::make_string(
            "{{rf.name}}", root.get_{{rf._type_klass.to_snake_case()}}(data->{{rf.name}}) ? le::tokens::format_{{rf._type_klass.to_snake_case()}}_id(lk, data->{{rf.name}}) : std::string());
        break;
    }
    {%- endfor %}
    return properties;
}
{% endfor %}
"""
