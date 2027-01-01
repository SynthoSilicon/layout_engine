# Schema syntax

Layout Engine's database is described in Python, and the build generates the
C++ classes, the editing functions, the Tcl commands and the `.led` file
format from it. Two files use the same syntax:

- [`src/database/schema.py`](https://github.com/SynthoSilicon/layout_engine/blob/main/src/database/schema.py) holds Layout
  Engine's own classes.
- `schema_ext.py` holds an extension's classes. This page is the reference
  for what you can write in it. [Database classes](EXTENSION_SDK.md#database-classes)
  in the extension guide covers the rest: versions, migrations, drawing,
  checks and saved files.

[What the classes are for](https://github.com/SynthoSilicon/layout_engine/blob/main/src/database/SCHEMA.md) describes the core
classes themselves.

## A class

```python
from codegen.schema import Field, Klass

VERSION = "0.1.0"

def extend(schema):
    schema.classes.append(Klass(
        name="MyExtNote",
        description="A note on a library",
        fields=[
            Field(name="library", description="Its library", type="Library", parent="my_ext_notes"),
            Field(name="text", description="The text", type="str", example="hi"),
            Field(name="priority", description="How urgent it is", type="int", example=3, default=1),
        ],
    ))
```

`name`, `description` and, on a `Field`, `type` are required. Class names are
`PascalCase` and field names `snake_case`. Descriptions are shown to users in
the Tcl help. Order in `fields` is the order of the Tcl flags and properties.

Most mistakes stop the build with an error naming the class and field.

### What is generated

For `MyExtNote`:

| Generated | What it is |
| --- | --- |
| `le::MyExtNoteData` | A struct with one member per stored field. A child list isn't stored, so it isn't a member. |
| `le::MyExtNoteId` | A handle to one object. It becomes invalid when the object is deleted. |
| `le::MyExtNoteChanges` | What an update can change: every member is optional, and only those you set are applied. |
| `create_my_ext_note`, `update_my_ext_note`, `delete_my_ext_note`, `create_my_ext_note_batch` | C++ functions on `le::WriteView`, with undo. |
| `get_my_ext_note(id)`, `get_library_my_ext_notes(library)` | C++ lookups on `le::ReadView` and `le::WriteView`. |
| `create_my_ext_note`, `get_my_ext_notes`, `update_my_ext_note`, `delete_my_ext_note` | Tcl commands with `-help`. `get_` also takes `-of` and `-filter`. |
| Tests | Create, update, delete, undo and redo, using each field's `example`. |

Objects are also saved in `.led` files unless the class has
`persistent=False`.

## Field types

### Plain values

| `type` | Holds | C++ type | In Tcl |
| --- | --- | --- | --- |
| `str` | Text | `std::string` | a string |
| `bool` | True or false | `bool` | `true` or `false`; also takes `1`, `0` and Tcl's other forms |
| `int` | A whole number | `int` | a number |
| `double` | A real number | `double` | a number |
| `unsigned char` | 0 to 255, in one byte | `unsigned char` | a number |
| `unsigned short` | 0 to 65535, in two bytes | `unsigned short` | a number |
| `dbu` | A length or coordinate in database units | `int64_t` | microns |
| `dbu32` | The same, in 32 bits; a longer one is refused | `int32_t` | microns |
| `dbu2` | An area in database units squared | `int64_t` | square microns |
| `float` | A smaller real number, **in lists only** | `float` | a number |
| `unsigned int` | 0 to 4294967295, **in lists only** | `unsigned int` | a number |

For a single real number use `double` rather than `float`, and for a single
count use `int` rather than `unsigned int`. Other C++ integer types, such as
`long`, aren't supported for a field users can set.

### Physical quantities

`time`, `capacitance`, `resistance`, `voltage`, `current`, `power` and
`frequency` are stored as a `double` in SI units (seconds, farads, ohms,
volts, amperes, watts, hertz). Tcl reads and sets them in the session's units
(`report_units`). Write an `example` or `default` in SI: `example=1.5e-9` is
1.5 ns. They can't be used in an [embedded struct](#embedded-structs).

### Other classes

| `type` | What the field is |
| --- | --- |
| An [enum](#enums) | One of its values |
| An [embedded struct](#embedded-structs), such as `Point` or `Rect` | A copy of the struct, stored in the object |
| Any other class, such as `Net` | A [reference](#parents-children-and-references) to an object, or its parent or children |

### Lists and optional fields

- `is_list=True` stores a list of any type above. Tcl takes a Tcl list.
- `is_optional=True` lets a single value be unset. A field that is neither
  optional nor has a `default` needs its flag in `create_<type>`, except a
  `bool` (false when left out), an embedded struct and a list.

## Enums

An enum is a class with `is_enum=True` and `has_pool=False`. Its `fields` are
its values, each with its own number from 0 to 255 as `value=`:

```python
Klass(
    name="MyExtSeverity",
    description="How serious a finding is",
    is_enum=True,
    has_pool=False,
    fields=[
        Field(name="INFO", description="For information", type="int", value=0),
        Field(name="WARNING", description="Worth checking", type="int", value=1),
        Field(name="ERROR", description="Must be fixed", type="int", value=2),
    ],
)
```

Use it by name, and name its values in `example` and `default`:

```python
Field(name="severity", description="How serious it is", type="MyExtSeverity", example="ERROR", default="INFO")
```

C++ sees `le::MyExtSeverity::ERROR`, `le::to_string(value)` and
`le::my_ext_severity_from_string("ERROR")`. Tcl takes and returns the name:
`-severity ERROR`.

## Embedded structs

A class with `has_pool=False` is a plain struct stored inside the objects that
use it. It has no id, no Tcl commands and no parent.

```python
Klass(
    name="MyExtWindow",
    description="A size to check",
    has_pool=False,
    fields=[
        Field(name="width", description="Its width, in database units", type="dbu", example=1000),
        Field(name="height", description="Its height, in database units", type="dbu", example=2000),
    ],
)
```

A field using it gives its `example` as a dict. A member you leave out takes
its own `example`:

```python
Field(name="window", description="The window", type="MyExtWindow", example={"width": 5000})
```

Tcl takes the members as a list in order, `-window {5 2}`, with an inner list
for each struct inside the struct, as `Rect` has: `-bbox {{0 0} {10 20}}`.
For a struct of `bool`s it takes the names of the members that are true:
`-symmetry {X R90}`.

What the struct holds decides whether Tcl and `update_<type>` can set it:

| The field | Can be set with a flag when the struct holds |
| --- | --- |
| A single struct | only `int`, `double`, `dbu` and `dbu2`, or only `bool`, including in structs inside it |
| A list of structs | only `int`, `double`, `dbu`, `dbu2` and `bool`, including in structs inside it; or a list of points, as `Polygon` does, with or without plain members of those types beside it, as `Path` has |

- A single struct holding other plain types, such as `str`, or mixing `bool`
  with numbers, is an error. Make them separate fields, or set
  `create_excluded=True`.
- Any other struct, such as one with an enum, a list or an optional member,
  has no flag. C++ sets it in `<Type>Data` when it creates the object.

## Parents, children and references

### A parent

`parent=` makes a field the object's parent. Its value is the name of the list
on the parent class that holds these objects. Deleting the parent deletes
them.

```python
Field(name="library", description="Its library", type="Library", parent="my_ext_notes")
```

- **The parent is a class you don't own**, such as `Library`: that's all you
  write. The list, `Library.my_ext_notes`, is added for you.
- **The parent is another class in the same file:** declare the list on it
  too, with `is_child=True`:

  ```python
  Klass(name="MyExtRun", description="A run", fields=[
      Field(name="name", description="Its name", type="str", example="run1", index=True),
      Field(name="results", description="Its results", type="MyExtResult", is_list=True, is_child=True),
  ])
  Klass(name="MyExtResult", description="A result", fields=[
      Field(name="run", description="Its run", type="MyExtRun", parent="results"),
      Field(name="slack", description="Its slack", type="time", example=1e-10),
  ])
  ```

  Leave out `is_list` and the parent holds at most one.

With several parent fields, each object has exactly one of the parents set. A
class with no parent field stands on its own, like `Library`.

### A reference

A field whose type is another class, with neither `parent` nor `is_child`,
refers to an object without owning it:

```python
Field(name="net", description="The net it checks", type="Net", is_optional=True)
```

| Option | Effect |
| --- | --- |
| `is_list=True` | A list of references. |
| `inverse="my_ext_checks"` | Adds a list to the referenced class of every object that refers to it. For a single reference without `occurrence`. |
| `occurrence=True` | Also remembers which placement of a hierarchical block the object was named in. For `Instance`, `Net`, `Port`, `Pin`, `NetBus` and `PortBus`. |
| `unset_elements=True` | Lets an element of a list of references be empty, for a list that runs beside others. |

## Field options

| Option | Default | Effect |
| --- | --- | --- |
| `name`, `description`, `type` | required | See above. |
| `example` | none | A value for the generated tests. Every field that `create_<type>` takes a value for needs one, different from what the field holds when left out. For a list, give one element. References and parents don't need one. |
| `default` | none | The value when left out. For a single `str`, `bool`, number, physical quantity (in SI) or enum. A `dbu` field can't have one. |
| `is_list` | `False` | Stores a list. |
| `is_optional` | `False` | Lets the value be unset. |
| `index` | `False` | On a single `str` field that isn't optional: makes it unique, adds a lookup by its value, and makes it the object's name in Tcl (`my_ext_run:run1`). |
| `unique_per_parent` | `False` | With `index=True` on a class with one parent: unique within the parent instead of everywhere. |
| `parent`, `is_child` | none, `False` | See [A parent](#a-parent). |
| `inverse`, `occurrence`, `unset_elements` | none, `False`, `False` | See [A reference](#a-reference). |
| `read_only` | `False` | Leaves out the `update_<type>` flag in Tcl. C++ can still change it. |
| `create_excluded` | `False` | Leaves the field out of `create_<type>` and `update_<type>`. C++ sets it in `<Type>Data` when it creates the object. Any C++ number type is then allowed. |
| `shared_array` | `False` | Stores a list of numbers once, however many objects share it. See [the guide](EXTENSION_SDK.md#database-classes). |
| `owner` | `False` | On a child list of `Shape`: lets the class own shapes. See [the guide](EXTENSION_SDK.md#database-classes). |
| `value` | none | An enum value's number. |
| `tcl_create_aliases` | none | Values of this flag that `create_<type>` turns into other flags: `{"debug": {"purpose": "DEBUG"}}` makes `-layer debug` mean `-purpose DEBUG`. |

## Class options

| Option | Default | Effect |
| --- | --- | --- |
| `name`, `description` | required | See above. An extension's class names start with its prefix. |
| `fields` | empty | The fields, or an enum's values. |
| `is_enum` | `False` | Makes it an [enum](#enums). |
| `has_pool` | `True` | `False` makes it an [embedded struct](#embedded-structs). Set it on enums too. |
| `persistent` | `True` | `False` keeps its objects out of `.led` files, so changing it needs no version or migration. |
| `undoable` | `True` | `False` keeps its edits out of undo. Its parents and children must have the same setting. |
| `has_current_access` | `False` | Adds `current_<type>`, which `get_` commands for its children search by default. |
| `render` | none | Draws its shapes in the Layout view. For extensions. See [the guide](EXTENSION_SDK.md#database-classes). |
| `compact_lists` | `False` | Stores each list in 8 bytes when empty instead of 24, for a class with many objects and mostly empty lists. See [Compact lists](#compact-lists). |
| `tcl_create`, `tcl_update`, `tcl_delete` | `True` | `False` leaves out that Tcl command. The C++ function stays. |
| `tcl_readable` | same as `has_pool` | `False` leaves out all its Tcl commands and its C++ editing functions. Only for a class that no class with Tcl commands lists or refers to, so not for one whose parent is `Library`. |
| `tcl_plural` | from the name | The plural in `get_<plural>`, when adding `s` (or `ies` for a final `y`) is wrong: `tcl_plural="my_ext_indices"`. |
| `tcl_id_field` | the first `index` field | The field that names its objects in Tcl. |
| `tcl_category` | none | The section of the Tcl command reference its commands are listed in: `Technology`, `Abstract`, `Layout`, `Schematic`, `Liberty`, `GUI`, `Settings` or `General`. |
| `create_check`, `update_check`, `delete_check`, `tcl_id_hand_written` | none | For Layout Engine's own classes only, as they name code inside it. An extension [registers its checks](EXTENSION_SDK.md#database-classes) in C++. |

### Compact lists

`compact_lists=True` changes the C++ type of every list field of the class,
child lists included, except a `shared_array`:

| | `<Type>Data` member | Empty | Holding values |
| --- | --- | --- | --- |
| Without | `std::vector<int64_t> offsets;` | 24 bytes | 24 bytes and the values |
| With | `CompactVector<int64_t> offsets;` | 8 bytes | 16 bytes and the values |

Use it for a class with hundreds of thousands of objects or more and several
lists, most of them empty on most objects. Layout Engine uses it for `Shape`,
`Net`, `Route` and `Wire`. For a class with few objects the saving is too small
to matter.

- **The same with or without it:** Tcl, undo, and `.led` files, so adding or
  removing it needs no new version or migration. As with a `std::vector`,
  growing a list makes its iterators and references invalid.
- **Slower:** asking a list that holds values for its size, which is stored
  with the values, not in the object, and adding values one at a time.
- **Your C++ changes:** `CompactVector` has most of `std::vector`'s functions,
  but isn't one. A `const std::vector<T> &` can't refer to it: take a
  `std::span<const T>`, or copy it with `to_vector()`. A `std::vector` converts
  to it.
- **Limit:** 2^32 - 1 values in a list.

## Changing the schema

A saved class that changes needs a new version and a migration, so that
existing `.led` files still open. For an extension, see **History** and
**Migrations** in [the guide](EXTENSION_SDK.md#database-classes). Classes with
`persistent=False` don't.
