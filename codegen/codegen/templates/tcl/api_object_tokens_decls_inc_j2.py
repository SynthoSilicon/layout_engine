TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl). #include'd inside namespace le::tokens in
// object_tokens.hpp: each readable class's token resolve/format pair. A
// resolve gives an invalid id for a malformed token, one of another class,
// or a name that names nothing; a numeric token only has its form checked.
{% for klass in classes %}
{% if not klass.tcl_id_hand_written %}
{% set snake = klass.to_snake_case() %}
{{klass.name}}Id resolve_{{snake}}_id(const Lookup &lk, const char *s);
std::string format_{{snake}}_id(const Lookup &lk, {{klass.name}}Id id);
{% endif %}
{% endfor %}
"""
