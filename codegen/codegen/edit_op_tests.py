"""
The generated le::edit tests (edit_ops_generated_test_<n>.cpp), built from each
field's `example`: per class, one test creating, deleting, undoing and
redoing an object, and one per field update_<type> changes, setting it,
undoing and redoing. A class's make_<type>() builds the object and
everything it needs: its first parent or owner, its required references
and its required fields.

Every create field needs an example (example_errors): a scalar's value, an
enum value's name, a dict of an embedded struct's fields (a field left out
takes that field's own example), or one element of a list. A required
field is created with its example, so its update test sets a derived
second value (_other).
"""

import json
from typing import Any, Dict, List, Optional

from codegen.schema import UNIT_TYPES, Field, Klass
from codegen.split import split_to_size

# About how much generated test code goes in one file, in characters, each
# class's with the make_<type>()s it needs.
FILE_SIZE = 240_000

_ZERO = {"str": "", "bool": False}


def _enum_names(klass: Klass) -> List[str]:
    return [f.name for f in klass.fields]


def _value_errors(where: str, type_name: str, type_klass, value: Any) -> List[str]:
    """Why `value` can't be an example of this type, if it can't."""
    if type_klass is None:
        return []
    if type_klass.is_enum:
        if value not in _enum_names(type_klass):
            return [f"{where}: example {value!r} is not a {type_klass.name} value ({', '.join(_enum_names(type_klass))})"]
        return []
    if not isinstance(value, dict):
        return [f"{where}: a {type_name} example is a dict of its fields, got {value!r}"]
    errors = []
    names = {f.name for f in type_klass.fields}
    for key in value:
        if key not in names:
            errors.append(f"{where}: {type_name} has no field {key!r}")
    for sub in type_klass.fields:
        if sub.name in value:
            items = value[sub.name] if sub.is_list and isinstance(value[sub.name], list) else [value[sub.name]]
            for item in items:
                errors += _value_errors(f"{where}.{sub.name}", sub.type, sub._type_klass, item)
        elif sub.example is None and _derived(sub) is None:
            errors.append(f"{where}: {type_name}.{sub.name} has no example, so the example must give it")
    return errors


def _derived(field: Field) -> Any:
    """The example an embedded field without one of its own falls back to."""
    if field.example is not None:
        return field.example
    tk = field._type_klass
    if tk is None or tk.is_enum or tk.has_pool:
        return None
    parts = {}
    for sub in tk.fields:
        value = _derived(sub)
        if value is None:
            return None
        parts[sub.name] = value
    return parts


def _unset_value(field: Field) -> Any:
    """What a non-optional field without a default holds when left out: its value-initialized C++ value."""
    tk = field._type_klass
    if tk is None:
        return _ZERO.get(field.type, 0)
    if tk.is_enum:
        return next((f.name for f in tk.fields if f.value == 0), None)
    return None


def changeable_fields(klass: Klass) -> List[Field]:
    """The fields with literal values update_<type> changes, each needing an example."""
    return klass.get_create_fields()


def example_errors(classes: List[Klass]) -> List[str]:
    """
    Every create field without a usable example: none, one that isn't a
    value of its type, or one equal to the value the field has when it's
    left out (an update to it would change nothing). A list's example is
    one element, so it never equals the empty list it has when left out.
    """
    errors = []
    for klass in classes:
        for field in changeable_fields(klass):
            where = f"{klass.name}.{field.name}"
            if field.example is None:
                errors.append(f"{where} has no example")
                continue
            errors += _value_errors(where, field.type, field._type_klass, field.example)
            if field.default is not None and field.example == field.default:
                errors.append(f"{where}: example {field.example!r} is its default")
            elif not field.is_list and not field.is_optional and field.default is None and field.example == _unset_value(field):
                errors.append(f"{where}: example {field.example!r} is the value it has when left out")
    return errors


def _scalar_cpp(type_name: str, value: Any) -> str:
    if type_name == "str":
        return f"std::string({json.dumps(value)})"
    if isinstance(value, bool):
        return "true" if value else "false"
    if type_name == "double" or type_name in UNIT_TYPES:
        return repr(float(value))
    return str(value)


def _cpp(type_name: str, type_klass, value: Any) -> str:
    """A C++ expression for one value of this type."""
    if type_klass is None:
        return _scalar_cpp(type_name, value)
    if type_klass.is_enum:
        return f"le::{type_klass.name}::{value}"
    parts = []
    for sub in type_klass.fields:
        sub_value = value.get(sub.name, _derived(sub))
        if sub.is_list:
            items = sub_value if isinstance(sub_value, list) else [sub_value]
            parts.append(f".{sub.name} = {{{', '.join(_cpp(sub.type, sub._type_klass, i) for i in items)}}}")
        else:
            parts.append(f".{sub.name} = {_cpp(sub.type, sub._type_klass, sub_value)}")
    return f"le::{type_klass.name}{{{', '.join(parts)}}}"


def _other(type_name: str, type_klass, value: Any) -> Any:
    """A value of this type different from `value`."""
    if type_klass is None:
        if type_name == "str":
            return value + "_2"
        if isinstance(value, bool):
            return not value
        if isinstance(value, float):
            return value + 1.5
        return value + 1
    if type_klass.is_enum:
        names = _enum_names(type_klass)
        return names[(names.index(value) + 1) % len(names)]
    result = {}
    for sub in type_klass.fields:
        sub_value = value.get(sub.name, _derived(sub))
        if sub.is_list:
            items = sub_value if isinstance(sub_value, list) else [sub_value]
            result[sub.name] = [_other(sub.type, sub._type_klass, i) for i in items]
        else:
            result[sub.name] = _other(sub.type, sub._type_klass, sub_value)
    return result


def _field_cpp(field: Field, value: Any) -> str:
    """A C++ expression of the field's update value type holding `value`."""
    cpp_type = field.root_value_cpp_type(qualified=True)
    if field.is_list:
        return f"{cpp_type}{{{_cpp(field.type, field._type_klass, value)}}}"
    if field._type_klass is None and field.type != "str":
        return f"static_cast<{cpp_type}>({_scalar_cpp(field.type, value)})"
    return _cpp(field.type, field._type_klass, value)


def _snake(klass: Klass) -> str:
    return klass.to_snake_case()


def _reference_cpp(rf: Field, made: str) -> str:
    """A value of reference field `rf` naming the object `made` creates:
    in no occurrence (its own Schematic) for occurrence=True, the one
    element of a list."""
    value = f"le::OccurrenceOf<le::{rf.type}Id>{{{made}, {{}}}}" if rf.occurrence else made
    return f"{rf.ref_value_type()}{{{value}}}" if rf.is_list else value


def _sibling_cpp(klass: Klass) -> str:
    """Another object of `klass` under the same parent as the tested one,
    `before`, for a reference to its own class: an update_check may take only
    a sibling."""
    snake = _snake(klass)
    parents = klass.non_owner_parent_fields()
    if not parents:
        return f"make_{snake}(handle)"
    changes = [f"data.{parents[0].name} = before.{parents[0].name};"]
    for f in changeable_fields(klass):
        if f.create_required() and f.unique_per_parent:
            changes.append(f"data.{f.name} = {_field_cpp(f, _other(f.type, f._type_klass, f.example))};")
    return (f"[&] {{ le::{klass.name}Data data = data_{snake}(handle); {' '.join(changes)} "
            f'return created(le::edit::create_{snake}(handle, data), "create_{snake}"); }}()')


def _maker(klass: Klass) -> List[str]:
    snake = _snake(klass)
    lines = [f"le::{klass.name}Data data_{snake}(LeHandle &handle)", "{", f"    le::{klass.name}Data data{{}};"]
    parents = klass.non_owner_parent_fields()
    owners = klass.get_owner_fields()
    if parents:
        pf = parents[0]
        lines.append(f"    data.{pf.name} = make_{_snake(pf._parent_klass)}(handle);")
    elif owners:
        of = owners[0]
        lines.append(f"    data.owner = le::{klass.owner_type_name()}::{of.name}(make_{_snake(of._parent_klass)}(handle));")
    for rf in klass.get_reference_create_fields():
        if rf.create_required():
            lines.append(f"    data.{rf.name} = {_reference_cpp(rf, f'make_{_snake(rf._type_klass)}(handle)')};")
    global_unique = {f.name for f in klass.get_global_unique_fields()}
    for f in changeable_fields(klass):
        if not f.create_required():
            continue
        value = _field_cpp(f, f.example)
        if f.name in global_unique:
            value = f"{value} + std::to_string(next_serial())"
        lines.append(f"    data.{f.name} = {value};")
    lines += ["    return data;", "}", ""]
    lines += [
        f"le::{klass.name}Id make_{snake}(LeHandle &handle)",
        "{",
        f'    return created(le::edit::create_{snake}(handle, data_{snake}(handle)), "create_{snake}");',
        "}",
        "",
    ]
    return lines


def _lifecycle_test(klass: Klass) -> List[str]:
    snake = _snake(klass)
    if not klass.undoable:
        # Never recorded: undo and redo leave it as it is.
        return [
            f"TEST(GeneratedEditOps, {klass.name}_CreateDeleteNotUndoable)",
            "{",
            "    LeHandle handle;",
            "    le::Root &root = handle.root;",
            '    handle.command_history.begin("create");',
            f"    const le::{klass.name}Id id = make_{snake}(handle);",
            "    handle.command_history.end(true);",
            f"    ASSERT_NE(root.get_{snake}(id), nullptr);",
            "    handle.command_history.undo();",
            f"    EXPECT_NE(root.get_{snake}(id), nullptr);",
            "",
            '    handle.command_history.begin("delete");',
            f"    const auto deleted = le::edit::delete_{snake}(handle, id);",
            "    handle.command_history.end(deleted.has_value());",
            '    ASSERT_TRUE(deleted.has_value()) << deleted.error();',
            f"    EXPECT_EQ(root.get_{snake}(id), nullptr);",
            "    handle.command_history.undo();",
            f"    EXPECT_EQ(root.get_{snake}(id), nullptr);",
            "}",
            "",
        ]
    return [
        f"TEST(GeneratedEditOps, {klass.name}_CreateDeleteUndoRedo)",
        "{",
        "    LeHandle handle;",
        "    le::Root &root = handle.root;",
        '    handle.command_history.begin("create");',
        f"    const le::{klass.name}Id id = make_{snake}(handle);",
        "    handle.command_history.end(true);",
        f"    ASSERT_NE(root.get_{snake}(id), nullptr);",
        "    handle.command_history.undo();",
        f"    EXPECT_EQ(root.get_{snake}(id), nullptr);",
        "    handle.command_history.redo();",
        f"    ASSERT_NE(root.get_{snake}(id), nullptr);",
        "",
        '    handle.command_history.begin("delete");',
        f"    const auto deleted = le::edit::delete_{snake}(handle, id);",
        "    handle.command_history.end(deleted.has_value());",
        '    ASSERT_TRUE(deleted.has_value()) << deleted.error();',
        f"    EXPECT_EQ(root.get_{snake}(id), nullptr);",
        "    handle.command_history.undo();",
        f"    EXPECT_NE(root.get_{snake}(id), nullptr);",
        "    handle.command_history.redo();",
        f"    EXPECT_EQ(root.get_{snake}(id), nullptr);",
        "}",
        "",
    ]


def _batch_test(klass: Klass) -> List[str]:
    """create_<type>_batch makes every item as one edit, logged as one
    ChangeOp::BULK entry; undo takes them all back (if undoable)."""
    snake = _snake(klass)
    after_undo = "EXPECT_EQ" if klass.undoable else "EXPECT_NE"
    return [
        f"TEST(GeneratedEditOps, {klass.name}_BatchCreate)",
        "{",
        "    LeHandle handle;",
        "    le::Root &root = handle.root;",
        f"    std::vector<le::{klass.name}Data> items;",
        f"    items.push_back(data_{snake}(handle));",
        f"    items.push_back(data_{snake}(handle));",
        "    const uint64_t log_before = root.change_log().end_sequence();",
        '    handle.command_history.begin("batch");',
        f"    const auto ids = le::edit::create_{snake}_batch(handle, std::move(items));",
        "    handle.command_history.end(ids.has_value());",
        '    ASSERT_TRUE(ids.has_value()) << ids.error();',
        "    ASSERT_EQ(ids->size(), 2u);",
        f"    EXPECT_NE(root.get_{snake}((*ids)[0]), nullptr);",
        f"    EXPECT_NE(root.get_{snake}((*ids)[1]), nullptr);",
        "    ASSERT_EQ(root.change_log().end_sequence(), log_before + 1);",
        "    root.change_log().for_each_since(log_before, [](const le::ChangeLogEntry &entry)",
        f"                                     {{ EXPECT_EQ(entry.klass, le::ChangeKlass::{klass.name}); EXPECT_EQ(entry.op, le::ChangeOp::BULK); }});",
        "    handle.command_history.undo();",
        f"    {after_undo}(root.get_{snake}((*ids)[0]), nullptr);",
        f"    {after_undo}(root.get_{snake}((*ids)[1]), nullptr);",
        "}",
        "",
    ]


def _update_test(klass: Klass, name: str, value_cpp: str) -> List[str]:
    snake = _snake(klass)
    undone = "value" if not klass.undoable else f"before.{name}"
    return [
        f"TEST(GeneratedEditOps, {klass.name}_Update_{name})",
        "{",
        "    LeHandle handle;",
        "    le::Root &root = handle.root;",
        f"    const le::{klass.name}Id id = make_{snake}(handle);",
        f"    ASSERT_NE(root.get_{snake}(id), nullptr);",
        f"    const le::{klass.name}Data before = *root.get_{snake}(id);",
        f"    const auto value = {value_cpp};",
        "",
        '    handle.command_history.begin("update");',
        f"    const auto updated = le::edit::update_{snake}(handle, id, le::{klass.name}Changes{{.{name} = value}});",
        "    handle.command_history.end(updated.has_value());",
        '    ASSERT_TRUE(updated.has_value()) << updated.error();',
        f"    EXPECT_EQ(root.get_{snake}(id)->{name}, value);",
        "    handle.command_history.undo();",
        f"    EXPECT_EQ(root.get_{snake}(id)->{name}, {undone});",
        "    handle.command_history.redo();",
        f"    EXPECT_EQ(root.get_{snake}(id)->{name}, value);",
        "}",
        "",
    ]


def _clear_test(klass: Klass, field: Field) -> List[str]:
    """Unsetting an update_clearable() field (set to its example first):
    recorded for undo like any update, and refused alongside a value."""
    snake = _snake(klass)
    name = field.name
    undone = "EXPECT_FALSE" if not klass.undoable else "EXPECT_TRUE"
    return [
        f"TEST(GeneratedEditOps, {klass.name}_Clear_{name})",
        "{",
        "    LeHandle handle;",
        "    le::Root &root = handle.root;",
        f"    const le::{klass.name}Id id = make_{snake}(handle);",
        f"    const auto value = {_field_cpp(field, field.example)};",
        f"    ASSERT_TRUE(le::edit::update_{snake}(handle, id, le::{klass.name}Changes{{.{name} = value}}).has_value());",
        f"    ASSERT_TRUE(root.get_{snake}(id)->{name}.has_value());",
        "",
        '    handle.command_history.begin("clear");',
        f"    const auto cleared = le::edit::update_{snake}(handle, id, le::{klass.name}Changes{{.clear_{name} = true}});",
        "    handle.command_history.end(cleared.has_value());",
        "    ASSERT_TRUE(cleared.has_value()) << cleared.error();",
        f"    EXPECT_FALSE(root.get_{snake}(id)->{name}.has_value());",
        "    handle.command_history.undo();",
        f"    {undone}(root.get_{snake}(id)->{name}.has_value());",
        "    handle.command_history.redo();",
        f"    EXPECT_FALSE(root.get_{snake}(id)->{name}.has_value());",
        "",
        f"    EXPECT_FALSE(le::edit::update_{snake}(handle, id, le::{klass.name}Changes{{.{name} = value, .clear_{name} = true}}).has_value());",
        "}",
        "",
    ]


def _read_test(klass: Klass, scope) -> List[str]:
    """Search, properties and parent of the object make_<type>() creates:
    a search through every `-of` parent finds it (by name too, if it has
    one), and its parent is the one it was made under."""
    snake = _snake(klass)
    plural = klass.tcl_plural_snake_case()
    lines = [
        f"TEST(GeneratedReadSide, {klass.name}_SearchPropertiesParent)",
        "{",
        "    LeHandle handle;",
        f"    const le::{klass.name}Id id = make_{snake}(handle);",
        f"    ASSERT_NE(handle.root.get_{snake}(id), nullptr);",
        f"    const le::{klass.name}Data data = *handle.root.get_{snake}(id);",
        f"    le::{klass.name}Query query;",
    ]
    parent_ops = [op for op in scope.of_params if not op.reference]
    for op in parent_ops:
        lines.append(f"    query.of_{op.parent_field.name} = data.{op.parent_field.accessor};")
    id_field = klass.tcl_friendly_id_field()
    if id_field:
        lines.append(f"    query.name = data.{id_field.name};")
    lines += [
        f"    const auto found = le::edit::get_{plural}(handle, query);",
        "    ASSERT_TRUE(found.has_value()) << found.error();",
    ]
    if parent_ops or type(scope.default_case).__name__ == "RootScope":
        lines.append("    EXPECT_NE(std::find(found->begin(), found->end(), id), found->end());")
    lines += [
        "    EXPECT_FALSE(le::edit::object_properties(handle, le::ObjectId(id)).empty());",
        f"    EXPECT_TRUE(le::edit::object_properties(handle, le::ObjectId(le::{klass.name}Id{{}})).empty());",
    ]
    parents = klass.non_owner_parent_fields()
    owners = klass.get_owner_fields()
    made_under = parents[0] if parents else (owners[0] if owners else None)
    if made_under is not None and made_under._parent_klass.is_tcl_readable():
        lines.append(f"    EXPECT_EQ(le::edit::object_parent(handle, le::ObjectId(id)), std::optional<le::ObjectId>(data.{made_under.accessor}));")
    elif not klass.get_parent_fields():
        lines.append("    EXPECT_EQ(le::edit::object_parent(handle, le::ObjectId(id)), std::nullopt);")
    lines += ["}", ""]
    return lines


def _needs(klass: Klass) -> List[Klass]:
    """The classes make_<type>() for `klass` and its update tests create."""
    needed = [f._parent_klass for f in klass.get_parent_fields()]
    needed += [f._type_klass for f in klass.get_reference_create_fields()]
    return needed


def _closure(classes: List[Klass]) -> List[Klass]:
    """`classes` plus everything their tests create, in schema order."""
    seen = {k.name: k for k in classes}
    pending = list(classes)
    while pending:
        for k in _needs(pending.pop()):
            if k.name not in seen:
                seen[k.name] = k
                pending.append(k)
    return list(seen.values())


def file_stem(extension: Optional[str]) -> str:
    """A generated test file's name without its `_<n>.cpp`: core's, which
    backend_tests builds, or an extension's, which its
    <name>_generated_tests does."""
    return "edit_ops_generated_test" if extension is None else f"edit_ops_generated_{extension}_test"


def _test_source(classes: List[Klass], tested: List[Klass], search_scopes: dict = None) -> str:
    """`tested`'s tests, with the make_<type>()s they need of all `classes`."""
    order = {k.name: i for i, k in enumerate(classes)}
    made = sorted(_closure(tested), key=lambda k: order[k.name])
    return generate_test_source(tested, made, search_scopes)


def test_groups(classes: List[Klass], search_scopes: dict = None) -> Dict[Optional[str], List[List[Klass]]]:
    """Extension name (None: core) -> the classes each of its test files
    tests, as many files as keep each at about FILE_SIZE."""
    by_extension: dict = {}
    for klass in classes:
        by_extension.setdefault(klass.extension, []).append(klass)
    return {
        extension: split_to_size(tested, [len(_test_source(classes, [klass], search_scopes)) for klass in tested], FILE_SIZE)
        for extension, tested in by_extension.items()
    }


def test_files(classes: List[Klass], search_scopes: dict = None) -> dict:
    """File name -> source, for each group of test_groups. With
    `search_scopes` (Klass.name -> SearchScope), each class also gets a
    read-side test."""
    return {
        f"{file_stem(extension)}_{n}.cpp": _test_source(classes, tested, search_scopes)
        for extension, groups in test_groups(classes, search_scopes).items()
        for n, tested in enumerate(groups)
    }


def generate_test_source(classes: List[Klass], made: List[Klass] = None, search_scopes: dict = None) -> str:
    """One test file: `classes`' tests, with a make_<type>() for each of `made`
    (default: `classes`), which must include everything they create."""
    made = classes if made is None else made
    lines = [
        "// GENERATED - do not edit by hand. The build regenerates it",
        "// (codegen --target tcl, from each field's example in schema.py).",
        '#include "api/edit_ops.hpp"',
        '#include "api/le_handle.hpp"',
        "#include <gtest/gtest.h>",
        "",
        "#include <algorithm>",
        "#include <expected>",
        "#include <optional>",
        "#include <string>",
        "#include <vector>",
        "",
        "namespace",
        "{",
        "    int next_serial()",
        "    {",
        "        static int serial = 0;",
        "        return ++serial;",
        "    }",
        "",
        "    template <typename Id>",
        "    Id created(std::expected<Id, std::string> result, const char *op)",
        "    {",
        "        if (!result)",
        '            ADD_FAILURE() << op << ": " << result.error();',
        "        return result.value_or(Id{});",
        "    }",
        "",
    ]
    for klass in made:
        lines.append(f"    le::{klass.name}Data data_{_snake(klass)}(LeHandle &handle);")
        lines.append(f"    le::{klass.name}Id make_{_snake(klass)}(LeHandle &handle);")
    lines.append("")
    for klass in made:
        lines += ["    " + line if line else "" for line in _maker(klass)]
    lines += ["}", ""]

    for klass in classes:
        snake = _snake(klass)
        lines += _lifecycle_test(klass)
        lines += _batch_test(klass)
        if search_scopes is not None:
            lines += _read_test(klass, search_scopes[klass.name])
        parents = klass.get_parent_fields()
        if len(parents) == 1:
            pf = parents[0]
            lines += _update_test(klass, pf.name, f"make_{_snake(pf._parent_klass)}(handle)")
        for rf in klass.get_reference_create_fields():
            made_value = _sibling_cpp(klass) if rf._type_klass is klass else f"make_{_snake(rf._type_klass)}(handle)"
            lines += _update_test(klass, rf.name, _reference_cpp(rf, made_value))
        for f in changeable_fields(klass):
            value = _other(f.type, f._type_klass, f.example) if f.create_required() else f.example
            lines += _update_test(klass, f.name, _field_cpp(f, value))
            if f.update_clearable():
                lines += _clear_test(klass, f)
    return "\n".join(lines) + "\n"
