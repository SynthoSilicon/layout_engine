TEMPLATE = """// GENERATED - do not edit by hand. The build regenerates it
// (codegen --target tcl --split N). One of N edit_ops_<n>.cpp files, each
// with a share of the classes' le::edit create/update/delete ops.
// Bodies: codegen/emitters/edit_ops.py.
#include "edit_ops_internal.hpp"
#include "generated/api/snapshot_appliers.hpp"

namespace le::edit
{
using detail::create_batch;
{% for klass in classes %}
{% set snake = klass.to_snake_case() %}
namespace
{
    // create_{{snake}}'s checks and create; `record` false leaves the undo
    // record to create_{{snake}}_batch.
    std::expected<{{klass.name}}Id, std::string> create_{{snake}}_checked(LeHandle &handle, {{klass.name}}Data data, [[maybe_unused]] bool record)
    {
{{emit.edit_ops.create_op_body(klass)}}
    }
}

std::expected<{{klass.name}}Id, std::string> create_{{snake}}(LeHandle &handle, {{klass.name}}Data data)
{
    return create_{{snake}}_checked(handle, std::move(data), true);
}

std::expected<std::vector<{{klass.name}}Id>, std::string> create_{{snake}}_batch(LeHandle &handle, std::vector<{{klass.name}}Data> items)
{
    return create_batch<{{klass.name}}Id>(handle, ChangeKlass::{{klass.name}}, items.size(), {{'true' if klass.undoable else 'false'}},
                                          [&](size_t i) { return create_{{snake}}_checked(handle, std::move(items[i]), false); });
}

std::expected<void, std::string> update_{{snake}}(LeHandle &handle, {{klass.name}}Id id, {{klass.name}}Changes changes)
{
{{emit.edit_ops.update_op_body(klass)}}
}

std::expected<void, std::string> delete_{{snake}}(LeHandle &handle, {{klass.name}}Id id)
{
{{emit.edit_ops.delete_op_body(klass)}}
}

std::expected<void, std::string> delete_{{snake}}_batch(LeHandle &handle, std::span<const {{klass.name}}Id> ids)
{
{{emit.edit_ops.delete_batch_op_body(klass)}}
}

{% endfor %}
}
"""
