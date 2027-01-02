"""A schema used to define the structure of the data in a model."""

from dataclasses import dataclass, field
import json
import os
from typing import Callable, Any, Dict, List, Optional, Tuple

"""
Define the type map for C++ types: https://en.cppreference.com/w/cpp/language/types
The key is the type in the schema, the value is a tuple with the C++ type and the Python type
"""
TYPEMAP = {
    "str": ("std::string", str),
    "signed char": ("signed char", int),
    "unsigned char": ("unsigned char", int),
    "char": ("char", int),
    "short": ("short", int),
    "short int": ("short int", int),
    "signed short": ("signed short", int),
    "signed short int": ("signed short int", int),
    "unsigned short": ("unsigned short", int),
    "unsigned short int": ("unsigned short int", int),
    "int": ("int", int),
    "signed": ("signed", int),
    "signed int": ("signed int", int),
    "unsigned": ("unsigned", int),
    "unsigned int": ("unsigned int", int),
    "long": ("long", int),
    "long int": ("long int", int),
    "signed long": ("signed long", int),
    "signed long int": ("signed long int", int),
    "unsigned long": ("unsigned long", int),
    "unsigned long int": ("unsigned long int", int),
    "long long": ("long long", int),
    "long long int": ("long long int", int),
    "signed long long": ("signed long long", int),
    "signed long long int": ("signed long long int", int),
    "unsigned long long": ("unsigned long long", int),
    "unsigned long long int": ("unsigned long long int", int),
    "float": ("float", float),
    "double": ("double", float),
    "long double": ("long double", float),
    "bool": ("bool", bool),
    # A raw value in database units (this project's LEF/DEF integer
    # coordinate/length convention) - a plain int64_t in the generated
    # struct, but a distinct schema-level type so property-formatting code
    # can tell "this needs micron conversion for display" from a plain
    # count/int without guessing from the C++ type name.
    "dbu": ("int64_t", int),
    # An area in database units squared (LEF AREA, MINENCLOSEDAREA) - stored
    # like "dbu", but converted with the *square* of the dbu-per-micron scale.
    "dbu2": ("int64_t", int),
    # A length in database units stored in 32 bits, for compact embedded
    # elements whose coordinates come from DEF's 32-bit integers; displayed
    # and filtered like "dbu".
    "dbu32": ("int32_t", int),
    # Physical quantities, stored as a double in SI units (seconds, farads,
    # ohms, volts, amperes, watts, hertz) and crossing the Tcl/API layer in
    # the session's user units (UserUnits: ns, pF, ... by default).
    "time": ("double", float),
    "capacitance": ("double", float),
    "resistance": ("double", float),
    "voltage": ("double", float),
    "current": ("double", float),
    "power": ("double", float),
    "frequency": ("double", float),
}

# Each physical quantity type's PropertyValue::Unit.
UNIT_TYPES = {
    "time": "TIME",
    "capacitance": "CAPACITANCE",
    "resistance": "RESISTANCE",
    "voltage": "VOLTAGE",
    "current": "CURRENT",
    "power": "POWER",
    "frequency": "FREQUENCY",
}

# The schema types stored as raw database units - every one crosses the
# TCL/API layer in microns (dbu) or square microns (dbu2), converted by
# to_dbu/to_um or to_dbu2/to_um2.
DBU_TYPES = ("dbu", "dbu2", "dbu32")

# The SI unit each physical quantity type is stored in.
SI_UNIT_SYMBOLS = {
    "time": "s",
    "capacitance": "F",
    "resistance": "ohm",
    "voltage": "V",
    "current": "A",
    "power": "W",
    "frequency": "Hz",
}

# The element types a shared_array list field may have (besides the dbu types).
SHARED_ARRAY_TYPES = ("float", "unsigned int")

# Unsigned integer types narrower than int a create/update field may use:
# each crosses the Tcl shim as an int32_t, range-checked against its maximum.
SMALL_UINT_MAX = {"unsigned char": 255, "unsigned short": 65535}


# The scalar types a single create/update field may have, and those a list
# of plain values may have (Field.scalar_list_kind): each has a conversion
# to and from Tcl, in the C++ edit ops' and Tcl shim's own types.
SINGLE_FIELD_TYPES = ("str", "bool", "int", "double") + tuple(SMALL_UINT_MAX) + DBU_TYPES + tuple(UNIT_TYPES)
LIST_FIELD_TYPES = SINGLE_FIELD_TYPES + SHARED_ARRAY_TYPES

# The leaf types an embedded struct may have when it's a single create/update
# field (Klass.compound_leaf_kind): all of these, or all bool.
NUMERIC_LEAF_TYPES = ("int", "double", "dbu", "dbu2")


def _to_dbu_fn(type_name: str) -> str:
    return {"dbu2": "to_dbu2", "dbu32": "to_dbu32"}.get(type_name, "to_dbu")


def _to_um_fn(type_name: str) -> str:
    return "to_um2" if type_name == "dbu2" else "to_um"


def tcl_help_description(field: "Field") -> str:
    """
    `field`'s description as the TCL help shows it. The schema describes
    storage ("in database units"), but every dbu/dbu2 value crosses the TCL
    layer in microns/square microns, so
    for a field that converts (cmd_uses_dbu()) the units are restated.
    """
    text = field.description
    notes = []
    if field.type in UNIT_TYPES:
        notes.append(f"in the session's {field.type} unit: report_units")
    if field.has_default():
        notes.append(f"created as {field.default_tcl()} when left out")
    if notes:
        text = f"{text} ({'; '.join(notes)})"
    if field.type in UNIT_TYPES:
        return text
    if not field.cmd_uses_dbu():
        return text
    for old, new in (
        ("in database units squared", "in square microns"),
        ("In database units squared", "In square microns"),
        ("in database units", "in microns"),
        ("In database units", "In microns"),
    ):
        text = text.replace(old, new)
    return text


def _leaf_c_type(leaf: "Field") -> str:
    """
    The TCL/API-layer C type of one flattened scalar leaf of a compound
    (embedded-struct) create field - see Klass.embedded_scalar_leaves().
    Leaves are always dbu/int/double/bool (embedded_scalar_leaves()
    already rejects str/enum/reference leaves), so this is a narrow
    subset of Field.create_c_type()'s own mapping, not a duplicate of it.
    """
    if leaf.type in DBU_TYPES:
        return "double"
    if leaf.type in ("int", "bool"):
        return "int32_t"
    if leaf.type == "double":
        return "double"
    raise ValueError(f"_leaf_c_type: unsupported compound-leaf type {leaf.type!r} on field {leaf.name!r}")


def _leaf_param_name(field_name: str, flat: str, leaf: "Field") -> str:
    """
    The C-level parameter name for one flattened scalar leaf of a compound
    create field, e.g. Abstract.bbox's ur_y leaf -> "bbox_ur_y_um" (dbu
    leaves get the same _um suffix Field.create_c_param_name() already
    uses for a plain dbu field - matches the same microns-at-the-C-
    boundary convention every dbu-crossing parameter in this generated
    surface follows, e.g. create_shape_native's own rects_flat_um).
    """
    return f"{field_name}_{flat}_um" if leaf.type in DBU_TYPES else f"{field_name}_{flat}"


def _not_an_int(param: str) -> str:
    """The condition that a double isn't a whole number that a C++ int holds."""
    return f"{param} != std::floor({param}) || {param} < -2147483648.0 || {param} > 2147483647.0"


def _leaf_value_expr(leaf: "Field", param: str) -> str:
    """
    The Tcl-shim-layer expression converting one flattened scalar leaf's
    raw Tcl-shim parameter into its final typed C++ value - to_dbu(...) for
    a dbu leaf (assumes a local `dbu_per_um` already exists, same
    assumption Field.create_struct_init_expr()'s own dbu branch makes),
    a != 0 bool coercion, or identity.
    """
    if leaf.type in DBU_TYPES:
        return f"{_to_dbu_fn(leaf.type)}({param}, *dbu_per_um)"
    if leaf.type == "bool":
        return f"{param} != 0"
    return param


def _array_leaf_value_expr(leaf: "Field", param: str) -> str:
    """_leaf_value_expr() of an element of a flat array, which is a double whatever the leaf is."""
    return f"static_cast<int>({param})" if leaf.type == "int" else _leaf_value_expr(leaf, param)


def to_snake_case(name: str) -> str:
    """
    Convert a camelCase or PascalCase string to snake_case.

    Args:
        name (str): The name to convert.

    Returns:
        str: The name in snake_case.
    """
    name = "".join(["_" + c.lower() if c.isupper() else c for c in name]).lstrip("_")
    return name


def tcl_brace_escape(text: str) -> str:
    """
    Escapes free text for safe embedding inside a generated Tcl
    {...}-quoted literal (used by the help-system registration calls in
    le_tcl_procs_generated_tcl_j2.py - usage/description/option text
    pulled from schema.py's own Klass.description/Field.description).
    Backslash-escapes a literal backslash/`{`/`}` so an unbalanced brace
    in free-text description text can never break the generated file's
    own brace nesting. Tcl's {...} quoting leaves the escaping backslash
    itself in the resulting string value for `\\{`/`\\}` (unlike "..."
    quoting, which would strip it) - a minor cosmetic wart for the rare
    description that actually contains a literal brace, not a parse
    hazard, which is the property that actually matters here. No schema.py
    description contains a literal brace today (checked directly), so
    this is defensive, not a fix for a live problem.
    """
    return text.replace("\\", "\\\\").replace("{", "\\{").replace("}", "\\}")


def tcl_dquote_escape(text: str) -> str:
    """
    Escapes free text for safe embedding inside a generated Tcl
    "..."-quoted string - get_<type>'s own `-help` return line and every
    family's `register_command_help` usage/description argument
    (le_tcl_procs_generated_tcl_j2.py). Unlike {...} quoting (see
    tcl_brace_escape), Tcl's "..." quoting actively performs backslash/
    variable/command substitution, so a literal backslash, `"`, `$`, or
    `[`/`]` in free text has to be escaped up front or Tcl parses part of
    the description as code - not hypothetical: EnclosureEntry's own
    description contains "WIDTH[+EXCEPTEXTRACUT]", which without this
    was read as a command substitution (invoking a nonexistent
    "+EXCEPTEXTRACUT" command) the moment le_tcl_procs.tcl was sourced,
    found via a real ctest failure.
    """
    return (
        text.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("$", "\\$")
        .replace("[", "\\[")
        .replace("]", "\\]")
    )


def to_camel_case(name: str | None, upper_first=False) -> str | None:
    """
    Convert a snake_case string to camelCase.

    Args:
        name (str): The name to convert.
        upper_first (bool): Whether to capitalize the first letter.

    Returns:
        str: The name in camelCase.
    """

    if name is None:
        return None
    name = name.replace("_", " ").title().replace(" ", "")
    if upper_first:
        return name
    return name[0].lower() + name[1:]


@dataclass
class Schema:
    """
    A schema used to define the structure of the data in a model.

    Attributes:
        name (str): The name of the schema.

        description (str): The description of the schema.

        namespace (str): The namespace of the schema.

        classes (List[Klass]): The classes in the schema.

        purposes (List[Purpose]): The view-layer purposes the renderer draws
            shapes on ('render' target). Not stored data, so not part of the
            descriptor or fingerprint.
    """

    name: str
    description: str
    namespace: str
    version: str
    classes: List["Klass"] = field(default_factory=list)
    purposes: List["Purpose"] = field(default_factory=list)
    _output_dir: str = field(default=".", repr=False, init=False)

    def set_output_dir(self, output_dir: str) -> None:
        """
        Set the output directory for the schema.

        Args:
            output_dir (str): The output directory.
        """
        self._output_dir = os.path.abspath(output_dir)

    def link(self) -> None:
        """
        Link the schema to its classes and fields, first adding the list
        each `inverse=` reference names to the class it references.
        """
        self._synthesize_inverses()
        for klass in self.classes:
            klass._schema = self
            klass.link()

    def _synthesize_inverses(self) -> None:
        by_name = {klass.name: klass for klass in self.classes}
        for klass in self.classes:
            for source in list(klass.fields):
                if not source.inverse or source.type not in by_name:
                    continue
                target = by_name[source.type]
                if any(f._inverse_of is source for f in target.fields):
                    continue
                inverse = Field(
                    name=source.inverse,
                    description=f"Every {klass.name} whose {source.name} is this {target.name}",
                    type=klass.name,
                    is_list=True,
                    is_child=True,
                )
                inverse._inverse_of = source
                target.fields.append(inverse)

    def get_klass(self, name: str) -> "Klass":
        """
        Get a klass by name.

        Args:
            name (str): The name of the klass.

        Returns:
            Klass: The klass.

        Raises:
            ValueError: If the klass is not found.
        """
        for klass in self.classes:
            if klass.name == name:
                return klass
        raise ValueError(f"Klass not found: {name}")

    def get_field(self, klass_name: str, field_name: str) -> "Field":
        """
        Get a field by klass and field name.

        Args:
            klass_name (str): The name of the klass.
            field_name (str): The name of the field.

        Returns:
            Field: The field.

        Raises:
            ValueError: If the field is not found.
        """
        klass = self.get_klass(klass_name)
        for field in klass.fields:
            if field.name == field_name:
                return field
        raise ValueError(f"Field not found: {field_name} in klass: {klass_name}")

    def get_cmakelists_src(self) -> str:
        """
        Get the source files for the CMakeLists.txt file.

        Returns:
            str: The source files.
        """
        return " ".join([f'"{klass.to_snake_case()}.cpp"' for klass in self.classes])

    def get_lcov_src(self) -> str:
        """
        Get the source files for the lcov command.

        Returns:
            str: The source files.
        """
        sources = [
            "/".join(
                [
                    self._output_dir.replace(os.path.sep, "/").replace("c:", "", 1),
                    f"{klass.to_snake_case()}.cpp",
                ]
            )
            for klass in self.classes
        ]

        sources.extend(
            [
                "/".join(
                    [
                        self._output_dir.replace(os.path.sep, "/").replace("c:", "", 1),
                        f"{klass}.cpp",
                    ]
                )
                for klass in self.get_supplementary_klasses()
            ]
        )
        return " ".join(sources)

    def get_test_includes(self) -> List[str]:
        """
        Get the include statements for the test file.

        Returns:
            List[str]: A list of include statements for each class in the test file.
        """
        return [f'#include "{klass.to_snake_case()}.hpp"' for klass in self.classes]

    def get_supplementary_klasses(self):
        """
        Get the supplementary sources for the schema.

        Returns:
            List[str]: The supplementary sources.
        """
        return ["identifiable", "index"]

    def get_root_klass(self) -> "Klass":
        """
        Get the root klass for the schema.

        Returns:
            Klass: The root klass.

        Raises:
            ValueError: If no root klass is found.
        """
        for klass in self.classes:
            if not klass.has_parent():
                return klass
        raise ValueError("No root klass found")

    def get_pool_classes(self) -> List["Klass"]:
        """
        Return a list of klasses that need pools.
        """
        return [klass for klass in self.classes if klass.has_pool and not klass.is_enum]

    @staticmethod
    def scalar_storage_kinds() -> List[tuple]:
        """
        Every TYPEMAP type name with how the native format stores its
        values: "Str", "Bool", "Float" or "Int", from its Python type. A
        file's descriptor names a scalar field by this schema type
        ("time", "dbu"), so the reader looks its kind up here.
        """
        kinds = {str: "Str", bool: "Bool", float: "Float", int: "Int"}
        return [(name, kinds[python_type]) for name, (_, python_type) in TYPEMAP.items()]

    def get_persistent_pool_classes(self) -> List["Klass"]:
        """
        The pooled classes the native file format saves, in schema order.
        """
        return [klass for klass in self.get_pool_classes() if klass.persistent]

    def get_non_pool_classes(self) -> List["Klass"]:
        """
        Return a list of klasses that do not need pools.
        """
        return [
            klass for klass in self.classes if not klass.has_pool and not klass.is_enum
        ]

    def get_classes_without_enums(self) -> list["Klass"]:
        return [klass for klass in self.classes if not klass.is_enum]

    def get_enums(self) -> list["Klass"]:
        return [klass for klass in self.classes if klass.is_enum]


# The sections of the Tcl command reference, in order (Klass.tcl_category,
# and the hand-written commands' table in le_tcl_procs.tcl).
TCL_CATEGORIES = ("Technology", "Abstract", "Layout", "Schematic", "Liberty", "GUI", "Settings", "General")

# The classes whose current object le_tcl_shim.cpp's Lookup holds, so a
# name unique within one of them can be a friendly id (Klass.tcl_id_scope_field).
TCL_NAME_SCOPES = ("Abstract", "Layout", "Schematic")


@dataclass
class Klass:
    """
    A class used to define the structure of the data in a model.

    Attributes:
        name (str): The name of the class.

        description (str): The description of the class.

        fields (List[Field]): The fields in the class. An enum's (is_enum=True)
            are its values, each with its number as value=.

        has_pool (bool): Store this kclass in a pool. Defaults to true.

    """

    name: str
    description: str
    fields: List["Field"] = field(default_factory=list)
    has_pool: bool = True
    is_enum: bool = False

    # TCL codegen (src/tcl) - not database codegen. `None` means
    # "default to has_pool": every pool-backed class is TCL-readable
    # (property tables + friendly-id resolution) unless explicitly opted
    # out with tcl_readable=False. See CLAUDE.md's TCL section.
    tcl_readable: Optional[bool] = None

    # Explicit override for the field backing this class's TCL friendly
    # id (e.g. "type:NAME" instead of "type:N"). Auto-derives to the
    # field with index=True if one exists (see tcl_friendly_id_field()) -
    # only needed when that isn't the field to name it by.
    tcl_id_field: Optional[str] = None

    # True when le_tcl_shim.cpp hand-writes this class's friendly-id
    # resolve/format pair (Design: `design:NAME` or `design:LIB/NAME`).
    tcl_id_hand_written: bool = False

    # Whether this class has a generated "current instance" concept (a
    # settable current_<type>_id on LeHandle, the views' current_<type>,
    # and generated current_X/set_current_X_cmd TCL commands). Opening a
    # Design's view in the GUI moves the matching one.
    # Every readable class's generated get_<type> search command derives
    # its default (-of omitted) scope from whichever has_current_access
    # class governs it, purely from schema parent/is_child structure - see
    # codegen/codegen/tcl_scope.py's own module docstring for the full
    # algorithm. Set on the classes that actually have an "in-progress
    # editing view" concept (Abstract, Schematic) plus any natural
    # session-singleton (Technology) - not every class needs this, only
    # ones other classes' defaults should anchor to.
    has_current_access: bool = False

    # The section of the Tcl command reference (docs/TCL_COMMANDS.md) this
    # class's generated commands appear under: one of TCL_CATEGORIES.
    tcl_category: Optional[str] = None
    # The plural its search is named by (get_<plural>), for a name the
    # simple rule in tcl_plural_snake_case gets wrong (NetParasitics).
    tcl_plural: Optional[str] = None

    # Draws this class in the Layout view (see Render). Only an extension's
    # classes use it so far.
    render: Optional["Render"] = None

    # Hand-written checks the generated le::edit::create_<type> and
    # update_<type> run before changing anything, after their own: the
    # names of functions in le::edit (declared in api/edit_ops.hpp) whose
    # message refuses the edit, so every editing front end (Tcl, the C
    # API, extensions) shares one rule.
    #   create_check: std::optional<std::string>(const Root &, const <Klass>Data &data)
    #   update_check: std::optional<std::string>(const Root &, const <Klass>Data &before, const <Klass>Changes &changes)
    create_check: Optional[str] = None
    update_check: Optional[str] = None
    #   delete_check: std::optional<std::string>(const Root &, <Klass>Id id),
    # run by delete_<type> and delete_<type>_batch for each object asked
    # for (not for those a cascade takes with it). An extension's class
    # gets its checks at run time instead (le::ext::Registry::add_create_check
    # and the rest), as its code isn't linked into the generated ops.
    delete_check: Optional[str] = None

    # False: create/update/delete of this class are validated and reported
    # to mutation listeners but never recorded for undo (undo skips them,
    # and a failed step's rollback leaves them) - for imported data and
    # results an extension manages itself. Its parents and children must
    # be non-undoable too (UndoableParentsRule).
    undoable: bool = True

    # False leaves out the generated Tcl create_<type>/update_<type>/
    # delete_<type> command (the C++ ops stay).
    tcl_create: bool = True
    tcl_update: bool = True
    tcl_delete: bool = True

    # Stores every list field as a CompactVector (one pointer, nothing
    # allocated when empty) instead of a std::vector (24 bytes empty) - for
    # a class with many objects that each fill few of their lists (Shape).
    # The native format stores lists the same either way.
    compact_lists: bool = False

    # False keeps this class out of the native file format: write_db never
    # saves its objects and its shape is not part of the schema fingerprint,
    # so adding or changing it needs no version bump or migration. A
    # persistent class can't store a reference to one (the
    # PersistentFieldsRule).
    persistent: bool = True

    # The extension whose schema_ext.py added this class (None: core).
    # Set by codegen.extension_schema; such classes stay out of the core
    # descriptor and go in that extension's own.
    extension: Optional[str] = field(default=None, repr=False, init=False, compare=False)

    _schema: Optional[Schema] = field(default=None, repr=False, init=False)
    # Memoizes embedded_scalar_leaves() - False (not None) means "computed,
    # and this Klass is not flattenable" (None means "not computed yet"),
    # since None is also embedded_scalar_leaves()'s own "not flattenable"
    # return value and can't double as the unpopulated-cache sentinel too.
    _leaves_cache: Any = field(default=None, repr=False, init=False, compare=False)
    _leaves_cache_set: bool = field(default=False, repr=False, init=False, compare=False)

    def is_tcl_readable(self) -> bool:
        """
        Whether this class gets a generated TCL property-reading surface
        (le_X_property_count/_at/_path, friendly-id resolution). Defaults
        to has_pool - a non-pooled (embedded value) class has no
        independent identity to hand out a friendly id for.
        """
        return self.tcl_readable if self.tcl_readable is not None else self.has_pool

    def tcl_friendly_id_field(self) -> Optional["Field"]:
        """
        The field backing this class's TCL friendly id ("type:<value>"),
        or None if this class uses a numeric ("type:<packed index>")
        friendly id instead. tcl_id_field wins if set; otherwise the
        first field with index=True (Root already generates
        get_<klass>_by_<field>() for it - see root_hpp_j2.py - so name-
        based resolution needs no new database-side lookup).
        """
        if self.tcl_id_field is not None:
            for f in self.fields:
                if f.name == self.tcl_id_field:
                    return f
            raise ValueError(
                f"Klass {self.name}: tcl_id_field={self.tcl_id_field!r} does not name a real field"
            )
        for f in self.fields:
            if f.index:
                return f
        return None

    def tcl_indexed_id_field(self) -> Optional["Field"]:
        """
        Like tcl_friendly_id_field(), but only returns a field actually
        backed by a real *global* Root::get_<klass>_by_<field>(value)
        lookup (index=True and not unique_per_parent - a unique_per_parent
        field is also index=True, but its generated Root lookup takes an
        extra parent-id parameter and only enforces/finds uniqueness
        within one parent's sibling group, e.g. Terminal's `name`, unique
        only per-Abstract - see Field.unique_per_parent's own docstring).
        Such a field is still the right one for glob-based
        name_expression search (tcl_friendly_id_field() covers that); its
        friendly id is scoped by the parent instead (tcl_id_scope_field()).
        """
        f = self.tcl_friendly_id_field()
        return f if f is not None and f.index and not f.unique_per_parent else None

    def tcl_id_scope_field(self) -> Optional["Field"]:
        """
        The parent field whose current object scopes this class's
        name-based friendly id: set when the id field is unique_per_parent
        and the one parent is a class le_tcl_shim.cpp's Lookup holds a
        current object of (TCL_NAME_SCOPES). `type:NAME` then resolves
        within the current Abstract/Layout (Schematic: also an Instance
        path from the current one). None otherwise: a unique_per_parent
        class under any other parent falls back to a numeric id.
        """
        if self.tcl_id_hand_written or self.tcl_indexed_id_field() is not None:
            return None
        f = self.tcl_friendly_id_field()
        if f is None or not f.unique_per_parent:
            return None
        parents = self.get_parent_fields()
        return parents[0] if len(parents) == 1 and parents[0].type in TCL_NAME_SCOPES else None

    def tcl_id_parent_field(self) -> Optional["Field"]:
        """
        The parent field that names this class's friendly id as
        `type:PARENT/NAME`: set when the id field is unique_per_parent
        under one parent that isn't a TCL_NAME_SCOPES class but has a
        name-based friendly id itself (PARENT is that id's text, so it
        nests). When the parent class has_current_access, `type:NAME`
        also resolves within the current parent. None otherwise.
        """
        if self.tcl_id_hand_written or self.tcl_indexed_id_field() is not None or self.tcl_id_scope_field() is not None:
            return None
        f = self.tcl_friendly_id_field()
        if f is None or not f.unique_per_parent:
            return None
        parents = self.get_parent_fields()
        if len(parents) != 1 or parents[0].owner:
            return None
        parent = parents[0]._type_klass
        if parent is None or parent is self or not parent.is_tcl_readable() or not parent.tcl_id_is_name():
            return None
        return parents[0]

    def tcl_id_is_name(self) -> bool:
        """Whether this class's friendly id is a name ("library:lib1")
        rather than a packed numeric id ("shape:4294967296")."""
        return (
            self.tcl_id_hand_written
            or self.tcl_indexed_id_field() is not None
            or self.tcl_id_scope_field() is not None
            or self.tcl_id_parent_field() is not None
        )

    def property_row_names(self) -> List[str]:
        """
        The names of this class's property-table rows (the Tcl property
        accessors' build_<x>_properties): to_properties()' rows plus a
        `<name>_count` per child list, each once, in order.
        """
        names = [f.property_row_name() for f in self.get_property_fields()]
        names += [f"{f.name}_count" for f in self.tcl_child_list_fields()]
        return list(dict.fromkeys(names))

    def tcl_child_list_fields(self) -> List["Field"]:
        """
        This class's own is_child list fields (e.g. Technology.layers) -
        the ones the TCL generator emits a friendly-id enumeration
        pair (le_X_<field>_count/_at) and a derived "<field>_count"
        property row for, since to_properties() itself never includes
        is_child fields (they're structural, not struct fields at all).
        """
        return [f for f in self.fields if f.is_child and f.is_list]

    def owned_child_list_fields(self) -> List["Field"]:
        """tcl_child_list_fields() without inverse lists: the children this
        class owns several of."""
        return [f for f in self.tcl_child_list_fields() if not f.is_inverse()]

    def owned_child_fields(self) -> List["Field"]:
        """
        Every field holding pooled objects this class owns, a list or a
        single one (Design.schematic): what a delete cascades through.
        """
        return [f for f in self.tcl_child_fields() if f._child_klass is None or f._child_klass.has_pool]

    def tcl_plural_snake_case(self) -> str:
        """
        snake_case, pluralized - the search naming convention
        (ReadView::get_terminals/get_terminals_cmd/the "get_terminals"
        Tcl proc). Simple English pluralization (+s, or
        -y -> -ies after a consonant) - covers every class name in this
        schema; extend here if a future class name needs an irregular
        plural codegen doesn't already know how to form.
        """
        if self.tcl_plural:
            return self.tcl_plural
        snake = self.to_snake_case()
        if len(snake) >= 2 and snake[-1] == "y" and snake[-2] not in "aeiou":
            return snake[:-1] + "ies"
        return snake + "s"

    def tcl_child_fields(self) -> List["Field"]:
        """
        Every one of this class's own is_child fields, list or scalar, but
        not inverse lists
        (e.g. both Technology.layers - a list - and Design.abstract - a
        single field, since a Design has at most one Abstract). Used by
        codegen/codegen/tcl_scope.py's default-scope graph walk, which
        needs to traverse scalar is_child edges too (Design->Abstract,
        Design->Schematic) - tcl_child_list_fields() alone (list-only)
        would miss them.
        """
        return [f for f in self.fields if f.is_child and not f.is_inverse()]

    def list_parent_fields(self) -> List["Field"]:
        """
        The parent fields whose parent keeps an ordered child list - one
        position each in Root::retire()'s result, so restore() puts the
        object back where it was.
        """
        return [f for f in self.get_ordered_fields() if f.parent and f._parent_field.is_list]

    def get_parent_fields(self) -> List["Field"]:
        """
        Every field on this class that names a parent (has_parent()) -
        usually exactly one, but a class can have more than one distinct
        parent type (e.g. Shape.terminal_port/Shape.obstruction - a Shape
        belongs to exactly one of the two, never both, per schema.py's own
        comment on Shape). Used by tcl_scope.py to walk "up" from a
        has_current_access class's current instance toward an ancestor
        class whose own default get_<type> scope it governs.
        """
        return [f for f in self.fields if f.has_parent()]

    def embedded_scalar_leaves(self) -> Optional[List[Tuple[str, "Field"]]]:
        """
        Every recursively-reached scalar leaf of this embedded
        (has_pool=False, non-enum) Klass, as (flat_name, leaf_field) pairs
        in declaration order - Point -> [("x", x), ("y", y)]; Rect ->
        [("ll_x", Point.x), ("ll_y", Point.y), ("ur_x", ...), ("ur_y",
        ...)]; Symmetry -> [("r90", r90), ("x", x), ("y", y)].

        Returns None (= "not flattenable, out of create_<type>/
        update_<type>'s compound-field scope") if any field, at any depth,
        is is_list/is_optional/is_child/has_parent()/references a pooled
        Klass/is an enum. The only embedded struct reachable singularly
        from a pool-backed Klass that this currently rejects is
        ParallelRunLengthSpacingTable (three dbu *lists* - a genuine
        variable-size table, not a fixed record).
        """
        if self._leaves_cache_set:
            return self._leaves_cache

        def compute() -> Optional[List[Tuple[str, "Field"]]]:
            leaves: List[Tuple[str, "Field"]] = []
            for f in self.fields:
                if f.is_list or f.is_optional or f.is_child or f.has_parent():
                    return None
                tk = f._type_klass
                if tk is not None and tk.is_enum:
                    return None
                if tk is not None:
                    if tk.has_pool:
                        return None
                    sub = tk.embedded_scalar_leaves()
                    if sub is None:
                        return None
                    leaves.extend((f"{f.name}_{flat}", leaf) for flat, leaf in sub)
                    continue
                leaves.append((f.name, f))
            return leaves

        result = compute()
        self._leaves_cache = result
        self._leaves_cache_set = True
        return result

    def compound_leaf_kind(self) -> str:
        """
        "numeric" if every leaf of embedded_scalar_leaves() is
        dbu/int/double (Point/Rect/DensityCheckWindow), "flags" if every
        leaf is bool (Symmetry). Raises if the leaves are mixed - no flag
        spelling is designed for a struct that's part coordinates and
        part switches, and none exists in the schema today.
        """
        leaves = self.embedded_scalar_leaves()
        if not leaves:
            raise ValueError(f"compound_leaf_kind: {self.name} has no flattenable leaves")
        types = {leaf.type for _, leaf in leaves}
        if types <= set(NUMERIC_LEAF_TYPES):
            return "numeric"
        if types == {"bool"}:
            return "flags"
        raise ValueError(f"compound_leaf_kind: {self.name} has mixed leaf types {types!r} - no flag convention designed for this")

    def is_point_list_wrapper(self) -> bool:
        """
        True for an embedded (has_pool=False, non-enum) Klass shaped like
        Polygon: exactly one field, itself is_list=True, whose own
        element type is flattenable (embedded_scalar_leaves() - e.g.
        Point, 2 scalar leaves). This is the building block
        Field.list_compound_kind()'s "points" and "points_plus_scalars"
        kinds are both defined in terms of - a variable-length list of
        fixed-size records (a polygon/path's own point list), as opposed
        to embedded_scalar_leaves()'s "single fixed-size record"
        (Point/Rect/Symmetry/...).
        """
        if self.has_pool or self.is_enum or len(self.fields) != 1:
            return False
        only = self.fields[0]
        if not only.is_list or only.has_parent() or only.is_child:
            return False
        leaf_tk = only._type_klass
        return leaf_tk is not None and not leaf_tk.is_enum and not leaf_tk.has_pool and leaf_tk.embedded_scalar_leaves() is not None

    def is_composed_of_records(self) -> Optional[List["Field"]]:
        """
        Whether this embedded_scalar_leaves()-
        eligible Klass's own *direct* fields are themselves each a
        flattenable record (e.g. Rect -> [ll: Point, ur: Point]), as
        opposed to being direct scalar leaves itself (e.g. Point -> [x:
        dbu, y: dbu], DensityCheckWindow -> [length: dbu, width: dbu]).
        Drives the Tcl wire format's own nesting depth for a single-struct
        "numeric" compound create/update flag (tcl_procs.field_cmd_tcl_preamble()) -
        one bracketed sub-list per direct field when this returns non-None
        (e.g. -bbox {{llx lly} {urx ury}}), a single flat lassign
        otherwise (e.g. -size {x y}) - matching the SAME nesting depth
        wrap_with_to_display_property() already produces for the same
        field, structurally, without either side needing to agree via a
        shared table (both simply mirror the schema's own record nesting).

        Returns the qualifying direct fields (every one, in declaration
        order) if every direct field qualifies, else None - a mix of
        record and plain-scalar direct fields doesn't occur anywhere in
        today's schema and has no generated wire format designed for it,
        so this deliberately doesn't half-nest.
        """
        if not self.fields:
            return None
        record_fields = [
            f
            for f in self.fields
            if f._type_klass is not None
            and not f._type_klass.is_enum
            and not f._type_klass.has_pool
            and f._type_klass.embedded_scalar_leaves() is not None
        ]
        return record_fields if len(record_fields) == len(self.fields) else None

    def get_create_fields(self) -> List["Field"]:
        """
        Every field that gets its own flag on this class's generated
        create_<type> command (see Field.is_create_field()), in schema
        (declaration) order.
        """
        return [f for f in self.fields if f.is_create_field()]

    def get_reference_create_fields(self) -> List["Field"]:
        """
        Every plain (non-parent, non-child, required) reference-to-
        pooled-klass field on this class (Field.is_plain_reference_field()) -
        e.g. Shape.layer, Placement.reference_design. Each gets its own
        create_<type>/update_<type> `-<field> <token>` flag, resolved via
        resolve_<type>_id() - see is_plain_reference_field()'s own
        docstring for why this is a separate mechanism from
        get_parent_fields(), not a broadening of it.
        """
        return [f for f in self.fields if f.is_plain_reference_field()]

    def get_singular_parent_fields(self) -> List["Field"]:
        """
        Every parent field whose parent holds at most one child of this
        class (a non-list is_child field, e.g. Layout.diearea): creating or
        moving one into an occupied slot fails rather than replacing it.
        """
        return [f for f in self.get_parent_fields() if not f._parent_field.is_list]

    def get_global_unique_fields(self) -> List["Field"]:
        """
        Every index=True field that isn't unique_per_parent: one global
        by-<field> map, so its value is unique across the whole Root and
        create/update refuse a clash.
        """
        return [f for f in self.fields if f.index and not f.unique_per_parent]

    def get_unique_per_parent_fields(self) -> List["Field"]:
        """
        Every field on this class with unique_per_parent=True - used by
        create_<type> generation to know whether Root::create_<type>() is
        fallible (a sibling collision under the same parent) and needs an
        error message distinct from the ordinary "unknown parent" case.
        """
        return [f for f in self.fields if f.unique_per_parent]

    def _create_field_param_parts(self, mode: str) -> List[str]:
        """
        "<type> <name>" declaration fragments for every create field's own
        slot(s) (Field.cmd_param_slots(mode)), in order - shared by
        create_native_params/create_shim_params (mode="create") and
        update_native_params/update_shim_params (mode="update"). Parent-field
        parts are each aggregator's own concern (the shape differs too
        much between create's "always every parent, required" and
        update's "at most one, optional" to share here).
        """
        parts = []
        for f in self.get_create_fields():
            for ctype, pname in f.cmd_param_slots(mode):
                parts.append(f"{ctype}{pname}" if ctype.endswith(("*", "&")) else f"{ctype} {pname}")
        return parts

    def _create_field_forward_parts(self, mode: str) -> List[str]:
        """Forwarding-argument counterpart of _create_field_param_parts()."""
        parts = []
        for f in self.get_create_fields():
            parts.extend(f.cmd_forward_exprs(mode))
        return parts

    def create_native_params(self) -> str:
        """
        Full comma-joined parameter list (after the leading
        le::WriteView &) of the Tcl shim's create_<type>_native, which
        create_<type>_cmd forwards to (create_shim_forward_args()): one
        le::<Parent>Id per non-owner parent field, the owner as
        le::<OwnerType>, each plain reference, then each create field's
        own slot(s) (plus a has_<field> companion for the ones that need
        one - see Field.create_needs_has_flag()).
        """
        parts = [f"le::{pf.type}Id {pf.name}_id" for pf in self.non_owner_parent_fields()]
        if self.get_owner_fields():
            parts.append(f"le::{self.owner_type_name()} owner")
        parts += [f"{rf.ref_value_type()} {rf.name}_id" for rf in self.get_reference_create_fields()]
        parts += self._create_field_param_parts("create")
        return ", ".join(parts)

    def create_shim_params(self) -> str:
        """
        The parameters of create_<type>_cmd, the SWIG/Tcl-facing shim:
        create_native_params()'s shape with each parent (and reference) as a
        `const char *` friendly-id token, and the owner as its option's
        name and token.
        """
        parts = [f"const char *{pf.name}_id" for pf in self.non_owner_parent_fields()]
        if self.get_owner_fields():
            parts += ["const char *owner_kind", "const char *owner_id"]  # the owner option's name, and its token
        parts += [f"{rf.ref_shim_c_type()}{rf.name}_id" for rf in self.get_reference_create_fields()]
        parts += self._create_field_param_parts("create")
        return ", ".join(parts)

    def create_shim_forward_args(self) -> str:
        """
        Comma-joined arguments forwarding create_<type>_cmd's own
        parameters (create_shim_params()) to create_<type>_native
        (create_native_params()): each token resolved with
        resolve_<klass>_id(lk, ...) against the open view's Lookup `lk`,
        each create field through Field.cmd_forward_exprs() (identity for
        numeric slots, empty-to-nullptr for an optional str/enum field).
        """
        parts = [f"resolve_{pf._parent_klass.to_snake_case()}_id(lk, {pf.name}_id)" for pf in self.non_owner_parent_fields()]
        if self.get_owner_fields():
            parts.append(f"resolve_{self.to_snake_case()}_owner(lk, owner_kind, owner_id)")
        parts += [rf.ref_resolve_expr("lk", f"{rf.name}_id") for rf in self.get_reference_create_fields()]
        parts += self._create_field_forward_parts("create")
        return ", ".join(parts)

    def list_compound_swig_applies(self) -> str:
        """
        `%apply` lines (le_api.i) letting each of this class's own
        list_compound_kind() and "number" scalar_list_kind() create fields
        reuse the existing POINTS_ARRAY_UM/POINTS_COORD_COUNT typemap (a
        "str" one the STRING_LIST typemap) (le_api.i's own
        coordinate-list typemap, hand-written there since it needs real
        Tcl_Interp/Tcl_ListObjGetElements access no generated code
        touches) under its own `<field>_flat_um`/
        `<field>_flat_count` parameter names - SWIG's %apply matches by
        exact parameter name, so a class with more than one such field
        (e.g. Shape's rects/polygons/paths) needs one line per field, and
        every one must appear before any declaration using those names
        (le_api_generated_i_j2.py emits these as a preamble, ahead of
        every create_<type>_cmd/update_<type>_cmd declaration, for
        exactly this reason). Empty string if this class has no
        list_compound_kind() create fields.
        """
        lines = [
            f"%apply const std::vector<std::string> &STRING_LIST {{ const std::vector<std::string> &{rf.name}_id }};"
            for rf in self.get_reference_create_fields()
            if rf.is_list
        ]
        for f in self.get_create_fields():
            if f.list_compound_kind() is not None:
                lines.append(
                    "%apply (const double *POINTS_ARRAY_UM, int32_t POINTS_COORD_COUNT) "
                    f"{{ (const double *{f.list_compound_c_param_name()}, int32_t {f.name}_flat_count) }};"
                )
            elif f.scalar_list_kind() == "number":
                values, count = f.scalar_list_c_param_names()
                lines.append(
                    "%apply (const double *POINTS_ARRAY_UM, int32_t POINTS_COORD_COUNT) "
                    f"{{ (const double *{values}, int32_t {count}) }};"
                )
            elif f.scalar_list_kind() == "str":
                lines.append(
                    "%apply const std::vector<std::string> &STRING_LIST "
                    f"{{ const std::vector<std::string> &{f.scalar_list_c_param_names()[0]} }};"
                )
        return "\n".join(lines)

    def _owns_dbu_scale(self) -> bool:
        """True for the class that itself holds the micron-to-dbu scale
        (Technology.database_units_microns) - its own dbu fields convert
        through that field, not through `::database_units_microns(root)`."""
        return any(f.name == "database_units_microns" and not f.is_list for f in self.fields)

    def update_native_params(self) -> str:
        """
        Full comma-joined parameter list (after the leading
        le::WriteView &) of the Tcl shim's update_<type>_native: the id,
        then (iff this class has exactly one parent field) a has-flag/id
        pair letting the caller reassign it, the same for each plain
        reference, then every create field's own slot(s) via
        Field.cmd_param_slots("update") - every field gets a has-flag (or,
        for str/enum, relies on the nullptr-means-omitted signal create
        uses), since an omitted update flag means "leave unchanged", not
        "unset". Multi-parent classes (Shape/ViaLayer/Foreign/
        LayerDensityEntry) get no parent flag at all - reassigning one
        parent field alone would violate their "exactly one parent set"
        invariant.
        """
        parts = [f"le::{self.name}Id id"]
        parent_fields = self.get_parent_fields()
        if len(parent_fields) == 1:
            pf = parent_fields[0]
            parts.append(f"int32_t has_{pf.name}")
            parts.append(f"le::{pf.type}Id {pf.name}_id")
        for rf in self.get_reference_create_fields():
            parts.append(f"int32_t has_{rf.name}")
            parts.append(f"{rf.ref_value_type()} {rf.name}_id")
        parts += self._create_field_param_parts("update")
        return ", ".join(parts)

    def update_shim_params(self) -> str:
        """
        The parameters of update_<type>_cmd: update_native_params()'s shape
        with `id`, a single parent and each reference as friendly-id
        tokens.
        """
        parts = ["const char *id"]
        parent_fields = self.get_parent_fields()
        if len(parent_fields) == 1:
            pf = parent_fields[0]
            parts.append(f"int32_t has_{pf.name}")
            parts.append(f"const char *{pf.name}_id")
        for rf in self.get_reference_create_fields():
            parts.append(f"int32_t has_{rf.name}")
            parts.append(f"{rf.ref_shim_c_type()}{rf.name}_id")
        parts += self._create_field_param_parts("update")
        return ", ".join(parts)

    def update_shim_forward_args(self) -> str:
        """
        Comma-joined arguments forwarding update_<type>_cmd's parameters,
        after `id` (resolved once by the caller, which also formats its
        return value from it - a rename can change a name-based token), to
        update_<type>_native (update_native_params()): the single parent
        and each reference with its has-flag, resolved against `lk`, and
        each create field through Field.cmd_forward_exprs("update").
        """
        parts = []
        parent_fields = self.get_parent_fields()
        if len(parent_fields) == 1:
            pf = parent_fields[0]
            parts.append(f"has_{pf.name}")
            parts.append(f"resolve_{pf._parent_klass.to_snake_case()}_id(lk, {pf.name}_id)")
        for rf in self.get_reference_create_fields():
            parts.append(f"has_{rf.name}")
            parts.append(rf.ref_resolve_expr("lk", f"{rf.name}_id"))
        parts += self._create_field_forward_parts("update")
        return ", ".join(parts)

    # --- Help system - create_<type>/update_<type>
    # only. get_<type>'s own usage/options depend on external SearchScope
    # data (tcl_scope.py's -of param computation, not knowable from a
    # Klass alone), so that string is still built inline in
    # le_tcl_procs_generated_tcl_j2.py's own get_<type> block, same as
    # today - these four methods cover the two families that are fully
    # self-contained on this Klass instead. ---

    def tcl_description_escaped(self) -> str:
        """
        This class's own description, escaped for safe embedding inside a
        generated Tcl "..."-quoted string (see tcl_dquote_escape) - used
        by create_tcl_usage()/update_tcl_usage() and by every family's
        register_command_help call in le_tcl_procs_generated_tcl_j2.py
        wherever it embeds the bare description as its own argument.
        """
        return tcl_dquote_escape(self.description)

    def tcl_property_scalars(self) -> str:
        """
        Tcl list literal (inner content) of this class's own scalar
        property names available for dot-path completion
        (complete_command, le_tcl_procs.tcl) - exactly
        get_filterable_scalar_fields()'s own field names, the same source
        api_filter_tables_inc_j2.py's C++ filter-field table already uses,
        so a suggested path can never diverge from what -filter/
        get_properties actually accepts.
        """
        return " ".join(f.name for f in self.get_filterable_scalar_fields())

    def tcl_property_hops(self) -> str:
        """
        Tcl list literal (inner content) of `{hop_name target_snake_case}`
        pairs for this class's own traversal hops
        (get_filterable_hop_fields()) - the target's own to_snake_case()
        key back into ::property_scalars/::property_hops, so
        complete_command can walk a chained dot-path
        (.terminal_port.terminal.name) one hop at a time.
        """
        return " ".join(
            f"{{{f.name} {f.hop_target_snake_case()}}}" for f in self.get_filterable_hop_fields()
        )

    def edit_changes_members(self) -> List[tuple]:
        """
        (C++ type, name) of each <Klass>Changes member (edit_types.hpp), in
        update_native_params() order: the parent (single-parent classes
        only, to move the object), each plain reference, then each create
        field - everything update_<type> can change. Types are bare, for
        use inside `namespace le`.
        """
        members = []
        parent_fields = self.get_parent_fields()
        if len(parent_fields) == 1:
            members.append((f"{parent_fields[0].type}Id", parent_fields[0].name))
        for rf in self.get_reference_create_fields():
            members.append((rf.ref_value_type(qualified=False), rf.name))
        for f in self.get_create_fields():
            members.append((f.root_value_cpp_type(qualified=False), f.name))
        return members

    def update_clearable_fields(self) -> List["Field"]:
        """The create fields update_<type> can unset (Field.update_clearable()):
        each a `clear_<field>` member of <Klass>Changes and a trailing
        `clear_<field>` parameter of Root::update_<klass>."""
        return [f for f in self.get_create_fields() if f.update_clearable()]

    def update_root_params(self, defaults: bool = True) -> str:
        """
        Full comma-joined parameter list for this class's generated
        Root::update_<klass>(...) (root_hpp_j2.py) - <Klass>Id id, then
        (iff single-parent) a bare <Parent>Id <parent_field> whose own
        .valid() *is* the "reassign?" signal (mirrors create_x's own
        convention for an optional/absent parent - see the pre-existing
        create_<klass> template's `if (d.<field>.valid()) index_...`
        pattern), then one std::optional<T> per create field (T =
        Field.root_value_cpp_type(qualified=False) - bare, no "le::"
        prefix, since this is emitted inside `namespace le` already) -
        has_value() is Root's own "was this field provided" signal, no
        separate has_<field> bool needed at this layer (unlike
        update_native_params(), which still needs explicit has-flags/
        nullptr-style raw slots, since that's the boundary where the "was
        it provided" signal first has to be materialized out of raw Tcl
        input).
        """
        parts = [f"{self.name}Id id"]
        parent_fields = self.get_parent_fields()
        if len(parent_fields) == 1:
            pf = parent_fields[0]
            parts.append(f"{pf.type}Id {pf.name}")
        for rf in self.get_reference_create_fields():
            parts.append(f"std::optional<{rf.ref_value_type(qualified=False)}> {rf.name}")
        for f in self.get_create_fields():
            parts.append(f"std::optional<{f.root_value_cpp_type(qualified=False)}> {f.name}")
        # Last, with defaults, so a call that clears nothing can leave them
        # out. `defaults=False` gives the out-of-class definition's list.
        for f in self.update_clearable_fields():
            parts.append(f"bool clear_{f.name}" + (" = false" if defaults else ""))
        return ", ".join(parts)

    def get_include_define(self) -> str:
        """
        Get the include define for the class.

        Returns:
            str: The include define.
        """
        return f"_{self.name.upper()}_HPP_"

    def get_forward_declarations(self, has_pool: bool | None = None) -> List[str]:
        """
        Get the forward declarations for the class.

        Returns:
            List[str]: The forward declarations.
        """
        forward_declarations = set()
        for field in self.fields:
            if field.is_reference() and field._type_klass is not None:
                if has_pool is not None:
                    if field._type_klass.has_pool != has_pool:
                        continue
                forward_declarations.add(field.type)
        return sorted(forward_declarations)

    def get_forward_includes(self, has_pool: bool | None = None) -> List[str]:
        """
        Get the forward includes for the class.

        Returns:
            List[str]: The forward includes.
        """
        return [
            to_snake_case(dec)
            for dec in self.get_forward_declarations(has_pool=has_pool)
        ]

    def to_snake_case(self) -> str:
        """
        Convert the class name to snake_case.

        Returns:
            str: The class name in snake_case.
        """
        return to_snake_case(self.name)

    def init_fields(self, parents=True) -> List["Field"]:
        """
        Initialize the fields for the class.

        Args:
            parents (bool): Whether to include parent fields.

        Returns:
            List[Field]: The initialized fields.
        """
        init_fields = []
        for field in self.fields:
            if field.has_parent() and not parents:
                continue
            if not field.has_default() and not field.is_child and not field.is_optional:
                init_fields.append(field)
        return init_fields

    def get_create_arguments(self) -> str:
        """
        Get the create arguments for the class.

        Returns:
            str: The create arguments.
        """
        arguments = []
        for field in self.init_fields():
            arguments.append(f"{field.get_cpp_type()} {field.to_camel_case()}")
        return ", ".join(arguments)

    def get_example_arguments(self) -> str:
        """
        Get the example arguments for the class.

        Returns:
            str: The example arguments.
        """
        arguments = []
        for field in self.init_fields():
            arguments.append(str(field.get_example()))
        return ", ".join(arguments)

    def get_example_update_arguments(self) -> str:
        """
        Get the example update arguments for the class.

        Returns:
            str: The example update arguments.
        """
        arguments = []
        for field in self.get_updatable_fields():
            if field.get_example() != "nullptr" and not field.has_parent():
                tuple_arg = f'{{"{field.to_camel_case()}", {field.get_example()}}}'
                arguments.append(tuple_arg)
        argument_str = ", ".join(arguments)

        return f"{{ {argument_str} }}"

    def get_ordered_fields(self):
        """
        Get the ordered fields for the class.

        Returns:
            List[Field]: The ordered fields.
        """
        # Returns a list of fields with the parent fields first, then other ordered alphabetically by name
        parent_fields = []
        other_fields = []
        for field in self.fields:
            if field.has_parent():
                parent_fields.append(field)
            else:
                other_fields.append(field)
        return sorted(parent_fields, key=lambda x: x.name) + sorted(
            other_fields, key=lambda x: x.name
        )

    def non_owner_parent_fields(self) -> List["Field"]:
        """The parent fields that aren't owner options - each its own create parameter."""
        return [f for f in self.get_parent_fields() if not f.owner]

    def get_owner_fields(self) -> List["Field"]:
        """The owner=True parent fields, stored together in one `owner` member."""
        return [f for f in self.fields if f.owner]

    def owner_type_name(self) -> str:
        """The C++ type of this class's `owner` member, e.g. ShapeOwner."""
        return f"{self.name}Owner"

    def get_struct_fields(self):
        """
        Get the struct fields when using INDEXED_POOL export style - the
        stored members, so owner=True fields (stored in `owner`) are left
        out.

        Returns:
            List[Field]: The struct fields.
        """
        struct_fields = []
        for field in self.fields:
            ## Ignore child references
            if field.is_child and field.is_reference():
                continue
            if field.owner:
                continue

            struct_fields.append(field)
        return struct_fields

    def get_property_fields(self):
        """
        Fields to expose as a to_properties() row (INDEXED_POOLS only) -
        get_struct_fields() minus parent back-references, which are
        structural (an Id into another pool), not user-facing data.
        """
        return [f for f in self.get_struct_fields() if not f.has_parent()]

    def get_filterable_scalar_fields(self):
        """
        Leaf/scalar fields usable directly in a filter-expression
        comparison (INDEXED_POOLS only) - see get_filterable_hop_fields()
        for the traversal counterpart. get_struct_fields() minus parent
        back-references (structural, not user-facing data - same
        exclusion get_property_fields() already makes) and minus
        anything list or a reference to another (non-enum) klass, since
        those are hops rather than leaves. An enum field stays a leaf -
        it's a small closed set, compared as a string, same as
        to_properties() already treats it via wrap_with_to_property().
        """
        return [
            f
            for f in self.get_struct_fields()
            if not f.is_list
            and not f.has_parent()
            and (not f.is_reference() or f._type_klass.is_enum)
        ]

    def get_filterable_hop_fields(self):
        """
        Fields that are a traversal hop to another class, for
        filter-expression path resolution (INDEXED_POOLS only) - see
        get_filterable_scalar_fields() for the leaf counterpart. Includes
        is_child fields, which are never struct fields themselves (see
        get_struct_fields() - reachable only through Root's own
        child-list/child accessor) alongside ordinary reference struct
        fields, so this uses the full field list rather than
        get_struct_fields(). An embedded class's reference to a pooled
        class isn't a hop: resolving it needs the Root, which an embedded
        value's match_hop() doesn't take.
        """
        return [
            f
            for f in self.get_ordered_fields()
            if f.is_reference() and not f._type_klass.is_enum and (self.has_pool or not f._type_klass.has_pool)
        ]

    def get_updatable_fields(self):
        """
        Get the updatable fields for the class.

        Returns:
            List[Field]: The updatable fields.
        """
        return [field for field in self.get_ordered_fields() if not field.is_list]

    def link(self) -> None:
        """
        Link the class to its fields and schema.
        """
        if not self._schema:
            raise ValueError("Schema is not linked")
        for field in self.fields:
            field._klass = self
            if field.is_reference():
                field._type_klass = self._schema.get_klass(field.type)

            if field.has_parent():
                field._parent_klass = self._schema.get_klass(field.type)
                field._parent_field = self._schema.get_field(field.type, field.parent)  # type: ignore
            elif field.is_inverse():
                field._child_klass = self._schema.get_klass(field.type)
            elif field.is_child:
                # Look for the opposite field in the child klass whose own
                # `parent=` names *this* field specifically - matching by
                # type alone breaks once a class pair has more than one
                # relationship between them (e.g. Abstract.boundary and
                # Abstract.free_shapes are both Shape-typed is_child
                # fields) - it would nondeterministically pick whichever
                # same-typed parent field it finds first. `parent=` already
                # names the intended sibling field's own name explicitly
                # (see ChildFieldHasMatchingParentRule, validation.py,
                # which already requires this exact pairing), so this is
                # tightening this cross-reference to match what validation
                # already enforces, not a new requirement.
                child_klass = self._schema.get_klass(field.type)
                for child_field in child_klass.fields:
                    if child_field.has_parent() and child_field.type == self.name and child_field.parent == field.name:
                        field._child_klass = child_klass
                        field._child_field = child_field
                        break

    def get_var_name(self) -> str:
        """
        Get the variable name for the class.

        Returns:
            str: The variable name.
        """
        # Return name with first letter lowercase
        return self.name[0].lower() + self.name[1:]

    def has_parent(self) -> bool:
        """
        Check if the class has a parent.

        Returns:
            bool: True if the class has a parent, False otherwise.
        """
        for field in self.fields:
            if field.has_parent():
                return True
        return False

    def get_create_ptr_type(self) -> str:
        """
        Get the create pointer type for the class.

        Returns:
            str: The create pointer type.
        """
        if self.has_parent():
            return f"std::weak_ptr<{self.name}>"
        else:
            return f"std::shared_ptr<{self.name}>"

    def get_parent_field(self) -> "Field":
        """
        Get the parent field for the class.

        Returns:
            Field: The parent field.

        Raises:
            ValueError: If no parent field is found.
        """
        for field in self.fields:
            if field.has_parent():
                return field
        raise ValueError("No parent field found")

    def is_root(self) -> bool:
        """
        Check if the class is the root klass.

        Returns:
            bool: True if the class is the root klass, False otherwise.
        """
        return not self.has_parent()

    def has_indecies(self) -> bool:
        for field in self.fields:
            if field.parent:
                return True
            if field.index:
                return True
        return False


@dataclass
class Field:
    """
    A field used to define the structure of the data in a model.

    Attributes:
        name (str): The name of the field.

        description (str): The description of the field.

        type (str): The type of the field.

        example (Any): The example value of the field.

        default (Optional[Any]): The value the field takes when it's left
            out: the struct member's initializer, and what create_<type>
            gives an omitted flag (which makes the flag optional). A single
            str, bool, number, physical quantity (in SI) or enum value name;
            not a dbu field (FieldDefaultMatchesTypeRule).

        parent (Optional[str]): The parent of the field.

        is_child (bool): Whether the field is a child.

        is_list (bool): Whether the field is a list.

        is_optional (bool): Whether the field is optional.

        index (bool): Create an index for this field: a single,
            non-optional str (IndexFieldsRule).

        unique_per_parent (bool): Requires index=True. Instead of a single
            flat index shared by every instance of this Klass, uniqueness
            (and the generated lookup) is scoped per sibling group sharing
            the same parent - e.g. Terminal.name is unique only within one
            Abstract, not globally, since real LEF libraries legitimately
            reuse pin names like VDD/IN0 across different Abstracts. The
            owning Klass must have exactly one parent field (get_parent_fields()
            == 1) - the scope is ambiguous otherwise. create_<klass> becomes
            fallible for such a Klass: it returns an invalid Id (rather than
            inserting) when a sibling under the same parent already has this
            field's value, mirroring this codebase's existing Id::valid()
            sentinel convention instead of introducing a new failure signal.

        create_excluded (bool): Opt this field out of create_<type>/
            update_<type> flag generation even though it would otherwise
            structurally qualify (a scalar, a flattenable compound, or a
            list_compound_kind()-eligible list) - e.g. Shape.rect_iterates/
            path_iterates/polygon_iterates (raw LEF ITERATE statements,
            re-expanded into concrete rects/paths/polygons by
            Geometry::expand_iterates, never meant to be directly
            authored) and Shape.texts (a computed render-time
            label, never LEF-authored data - see is_create_field()'s own
            docstring for the general "not user-authorable data" theme
            this flag exists for).

        value (int): Optional enum value.

        tcl_create_aliases (dict): Case-insensitive values of this flag
            that create_<type> rewrites into other flags before calling
            down - {"debug": {"purpose": "DEBUG"}} on Shape.layer makes
            `create_shape -layer debug` mean `-purpose DEBUG` with no
            layer, matching the shape_* commands' own `-layer debug`.

        occurrence (bool): On a plain reference (or a list of them): the
            reference also stores the occurrence it was named in (the
            Instances walked from the current Schematic, le::Occurrence), so
            `pin:u_mid2/u_leaf/A` reads back as that token, not the shared
            definition's shortest path. Stored as le::OccurrenceOf<XId>.

        unset_elements (bool): On a list of plain references: an element
            may be unset, for an entry whose object isn't known, where the
            list runs beside others (NetParasitics.cc_other). Edits still
            refuse one that is set and names nothing. Properties show each
            unset or deleted one as {}, so that the lists stay in step.

        owner (bool): Requires parent=. The field isn't stored on its own:
            every owner=True parent field of a Klass shares one generated
            `owner` member (<Klass>Owner: which of these fields is set, plus
            that parent's id), so at most one can ever be set. Generated code
            reads it through an accessor named after the field (`route()`)
            and builds one with <Klass>Owner::<field>(id). Flags, filter
            hops and change-log slots keep the field's name, as for any
            parent field.
    """

    name: str
    description: str
    type: str
    example: Optional[Any] = None
    default: Optional[Any] = None
    parent: Optional[str] = None
    is_child: bool = False
    is_list: bool = False
    is_optional: bool = False
    index: bool = False
    # A list of float, double, unsigned int or dbu stored as a SharedArray:
    # immutable and reference-counted, so copying an object or holding the
    # array is free and many objects can share one (a lookup table). An
    # update stores a new array. Stored in files like any list.
    shared_array: bool = False
    unique_per_parent: bool = False
    create_excluded: bool = False
    value: Optional[int] = None
    tcl_create_aliases: Optional[Dict[str, Dict[str, str]]] = None
    owner: bool = False
    occurrence: bool = False
    unset_elements: bool = False
    # No update_<type> flag in Tcl: set at create time (or by C++, whose
    # <Type>Changes still has it) and read-only to a user.
    read_only: bool = False
    # On a plain reference: the name of a list Schema.link() adds to the
    # referenced class, holding every object whose reference names it (Pin.net
    # with inverse="pins" gives Net.pins). Derived like a child list, but
    # owning nothing: unordered, never stored, and a deleted target keeps the
    # objects still naming it.
    inverse: Optional[str] = None
    # The extension whose class's parent= this derived child list was
    # synthesized for (None: declared in the schema). Kept out of every
    # descriptor: a child list isn't stored, and the class it's on doesn't
    # belong to that extension.
    synthesized_by: Optional[str] = field(default=None, repr=False, init=False, compare=False)
    # An extension's child list declared with owner=True: the owner option it
    # implies on the child class is synthesized (codegen.extension_schema),
    # and the descriptor records the declaration here, on the list.
    declares_owner: bool = field(default=False, repr=False, init=False, compare=False)
    # On a list Schema.link() synthesized for an `inverse=` reference: that
    # reference.
    _inverse_of: Optional["Field"] = field(default=None, repr=False, init=False, compare=False)
    _parent_klass: Optional[Klass] = field(default=None, repr=False, init=False)
    _parent_field: Optional["Field"] = field(default=None, repr=False, init=False)
    _child_klass: Optional[Klass] = field(default=None, repr=False, init=False)
    _child_field: Optional["Field"] = field(default=None, repr=False, init=False)
    _klass: Optional[Klass] = field(default=None, repr=False, init=False)
    _type_klass: Optional[Klass] = field(default=None, repr=False, init=False)

    def is_inverse(self) -> bool:
        """Whether this is a list synthesized for another class's
        `inverse=` reference (an is_child list that owns nothing)."""
        return self._inverse_of is not None

    def list_container(self) -> str:
        """The C++ template a list field is stored in: CompactVector for a
        class with compact_lists=True, else std::vector."""
        if self.shared_array:
            return "SharedArray"
        klass = getattr(self, "_klass", None)
        return "CompactVector" if klass is not None and klass.compact_lists else "std::vector"

    @property
    def accessor(self) -> str:
        """How generated C++ reads this field off its struct: `name`, or
        `name()` for an owner=True field (stored in the struct's `owner`)."""
        return f"{self.name}()" if self.owner else self.name

    def owner_kind(self) -> str:
        """This owner=True field's enumerator in <Klass>OwnerKind (PascalCase)."""
        return "".join(part.capitalize() for part in self.name.split("_"))

    def has_parent(self) -> bool:
        """
        Check if the field has a parent.

        Returns:
            bool: True if the field has a parent, False otherwise.
        """
        return self.parent is not None

    def update_clearable(self) -> bool:
        """
        Whether update_<type> can unset this field: a single is_optional
        value stored as std::optional (a number, bool, string, enum or
        embedded struct). Not a reference (an invalid id clears one), a
        list (an empty one clears it) or an indexed name.
        """
        return (
            self._optional_value_needs_unwrap()
            and not self.is_list
            and not self.index
            and not self.is_plain_reference_field()
            and not self.has_parent()
        )

    def has_default(self) -> bool:
        """
        Check if the field has a default value.

        Returns:
            bool: True if the field has a default value, False otherwise.
        """
        return self.default is not None

    def default_cpp(self) -> str:
        """
        `default` as a C++ expression of the field's stored type: an enum
        value by name, a physical quantity in SI.
        """
        if self.is_enum_type():
            return f"le::{self.type}::{self.default}"
        if self.type == "str":
            return f"std::string({json.dumps(self.default)})"
        if self.type == "bool":
            return "true" if self.default else "false"
        if self.type in ("double", "float") or self.type in UNIT_TYPES:
            return repr(float(self.default))
        if self.type in SMALL_UINT_MAX:
            return f"static_cast<{self.type}>({int(self.default)})"
        return str(int(self.default))

    def default_tcl(self) -> str:
        """`default` as the Tcl help shows it: a physical quantity with its SI unit."""
        if self.type == "bool":
            return "true" if self.default else "false"
        if self.type == "str":
            return f'"{self.default}"'
        if self.type in UNIT_TYPES:
            return f"{float(self.default):g} {SI_UNIT_SYMBOLS[self.type]}"
        return str(self.default)

    def to_camel_case(self, upper_first=False) -> str | None:
        """
        Convert the field name to camelCase.

        Args:
            upper_first (bool): Whether to capitalize the first letter.

        Returns:
            str: The field name in camelCase.
        """
        return to_camel_case(self.name, upper_first)

    def get_cpp_type(
        self,
        nolist=False,
        cast=False,
    ) -> str:
        """
        Get the C++ type for the field.

        Args:
            nolist (bool): Whether to exclude list types.
            cast (bool): Whether to cast the type.

        Returns:
            str: The C++ type.
        """
        # Handle parent fields
        if self.has_parent():
            return f"{self.type}Id"

        if self.is_plain_reference_field():
            return self.ref_value_type(qualified=False)

        # Handle child fields
        if self.is_reference():
            if self.is_list and not nolist:
                return f"{self.list_container()}<{self.type}>"
            if (
                not self.is_child
                and self._type_klass
                and not self._type_klass.is_enum
                and self._type_klass.has_pool
            ):
                return f"{self.type}Id"

        # Handle other (primitive) fields
        if self.type in TYPEMAP:
            type = TYPEMAP[self.type][0]
        else:
            type = self.type

        # A list of a primitive type (e.g. a plain list of str) - the
        # is_child/is_reference branches above already handle is_list for
        # fields that reference another Klass; this covers the remaining
        # case. Takes priority over is_optional (same convention as those
        # branches, which return their vector type without ever consulting
        # is_optional) - an empty vector already conveys "no items".
        if self.is_list and not nolist:
            return f"{self.list_container()}<{type}>"

        # Handle optional fields
        if self.is_optional:
            type = f"std::optional<{type}>"

        return type

    def is_reference(self) -> bool:
        """
        Check if the field is a reference.

        Returns:
            bool: True if the field is a reference, False otherwise.

        Raises:
            ValueError: If the class or schema is not linked.
        """
        if self._klass is None:
            raise ValueError("Klass is not linked")

        if self._klass._schema is None:
            raise ValueError("Schema is not linked")

        return self.type in [klass.name for klass in self._klass._schema.classes]

    def is_plain_reference_field(self) -> bool:
        """
        Whether this is a scalar reference to another pooled
        (has_pool=True), non-enum Klass that is neither a parent
        relationship (has_parent()) nor a child relationship (is_child) -
        e.g. Shape.layer, Shape.blockage's own sibling Shape.layer/
        Placement.reference_design. Klass.get_reference_create_fields()
        collects these; each gets its own create_<type>/update_<type>
        `-<field> <token>` flag, resolved via resolve_<type>_id() exactly
        like a single-parent field's own token (see Klass.
        tcl_shim.create_native_body()/tcl_shim.update_native_body()'s own reference-field
        sections) - a small, deliberately separate mechanism from
        get_parent_fields()/has_parent(), which several other structural
        concerns (is_child enumeration, delete cascade, tcl_scope's
        current-instance-anchor algorithm) depend on and must not see one
        of these fields as a parent/ownership relationship.

        Both required and is_optional=True fields are supported (e.g.
        Shape.layer, unset when Shape.purpose is set instead) - an
        optional one follows the same "omitted means unset" convention a
        parent-field token already does at the API layer (an invalid,
        default-constructed Le<Type>Id) and a str/enum field already does
        at the shim layer (an empty token) - see tcl_shim.create_native_body()'s
        own reference-field section for exactly how required vs optional
        differs there (only in whether an unresolved/omitted value is an
        error). Its own get_cpp_type() stores it as a bare <Type>Id either
        way (never std::optional<...>-wrapped), same as a parent field -
        "unset" is representationally just the default-invalid id, not a
        real std::optional, so is_optional here must never trigger the
        generic .value_or(...) treatment other optional scalar fields get
        in wrap_with_to_property()/wrap_with_to_display_property() (see
        their own is_reference() branches, checked first for exactly this
        reason).
        """
        return (
            self.is_reference()
            and not self.is_child
            and not self.has_parent()
            and self._type_klass is not None
            and not self._type_klass.is_enum
            and self._type_klass.has_pool
            and not self.create_excluded
        )

    def ref_value_type(self, qualified: bool = True) -> str:
        """
        The C++ type a plain reference field (is_plain_reference_field())
        stores and every layer passes it as: `XId`, `OccurrenceOf<XId>`
        (occurrence=True), or a std::vector of either (is_list=True).
        """
        ns = "le::" if qualified else ""
        value = f"{ns}{self.type}Id"
        if self.occurrence:
            value = f"{ns}OccurrenceOf<{value}>"
        return f"std::vector<{value}>" if self.is_list else value

    def ref_resolve_expr(self, lookup: str, token: str) -> str:
        """
        The Tcl shim's expression turning this reference field's token
        argument (a token, or a std::vector of them for a list) into its
        ref_value_type(): resolve_<type>_id per token, keeping the
        occurrence each was named in for occurrence=True.
        """
        resolve = f"resolve_{self._type_klass.to_snake_case()}_id"
        if not self.occurrence and not self.is_list:
            return f"{resolve}({lookup}, {token})"
        helper = {(True, False): "resolve_occurrence", (False, True): "resolve_list", (True, True): "resolve_occurrence_list"}[(self.occurrence, self.is_list)]
        return f"{helper}<le::{self.type}Id>({lookup}, {token}, {resolve})"

    def ref_shim_c_type(self) -> str:
        """The Tcl shim's parameter type for this reference field's token(s)."""
        return "const std::vector<std::string> &" if self.is_list else "const char *"

    def is_enum_type(self) -> bool:
        """
        Whether this field's type is an enum Klass (RoutingDirection,
        SignalDirection, Orientation, ...) rather than a primitive
        (str/int/double/dbu/bool) or an embedded (has_pool=False) struct
        like Point/Rect/Symmetry.
        """
        return self._type_klass is not None and self._type_klass.is_enum

    def hop_target_snake_case(self) -> str:
        """
        snake_case key of this hop field's own target Klass
        (self._type_klass) - le_tcl_procs_generated_tcl_j2.py's own
        ::property_hops table key, so complete_command's dot-path walk
        (le_tcl_procs.tcl) can look up the next class's own
        ::property_scalars/::property_hops entry after following this hop.
        Only meaningful for a field get_filterable_hop_fields() would
        return (is_reference() and not an enum) - self._type_klass is
        None/an enum otherwise.
        """
        return self._type_klass.to_snake_case()

    def compound_klass(self) -> Optional[Klass]:
        """
        This field's embedded-struct type Klass, if it's a flattenable
        compound field (Point/Rect/Symmetry/DensityCheckWindow/...) - see
        Klass.embedded_scalar_leaves(). None for a plain scalar/enum
        field, a pooled-class reference, or an embedded struct that isn't
        flattenable (e.g. ParallelRunLengthSpacingTable).
        """
        tk = self._type_klass
        if tk is None or tk.is_enum or tk.has_pool:
            return None
        return tk if tk.embedded_scalar_leaves() is not None else None

    def is_compound_create_field(self) -> bool:
        """
        Whether this field is a flattenable-embedded-struct create field
        (see compound_klass()) - distinct from is_create_field()'s
        broader "gets a flag at all" check, since a compound field's flag
        explodes into several C slots (one per scalar leaf) rather than
        one, and is always optional (see Field.create_required()).
        """
        if self.has_parent() or self.is_child or self.is_list:
            return False
        return self.compound_klass() is not None

    def list_compound_kind(self) -> Optional[str]:
        """
        Whether this is_list field is a *list* of flattenable embedded
        structs eligible for its own create_<type>/update_<type> flag -
        distinct from compound_klass()'s single-struct case (Point/Rect/
        Symmetry) in both shape (N records, not one) and Tcl wire format
        (a nested list, flattened with embedded per-record lengths rather
        than a fixed slot count - see tcl_procs.cmd_tcl_preamble()/
        list_compound_parse_lines()). Three kinds, all built on top of
        Klass.embedded_scalar_leaves()/is_point_list_wrapper():

        - "flat": the element Klass is itself flattenable
          (embedded_scalar_leaves() - e.g. Shape.rects: List[Rect], each
          Rect always exactly 4 scalar leaves) - every record has the
          same fixed arity, so the Tcl wire format needs no per-record
          length prefix, just `{{{ll_x ll_y} {ur_x ur_y}} ...}`
          (one bracketed point per Rect's
          own direct ll/ur field, matching Klass.is_composed_of_records()'s
          same nesting the single-struct case already uses for -bbox).
        - "points": the element Klass is itself a point-list wrapper
          (Klass.is_point_list_wrapper() - e.g. Shape.polygons:
          List[Polygon], each Polygon a variable-length list of Points) -
          each record's own length varies, so the wire format needs a
          per-record point-count prefix: `{{{x0 y0} {x1 y1} ...} ...}`,
          one bracketed point per Point.
        - "points_plus_scalars": the element Klass has exactly one
          point-list-wrapper-typed field (e.g. Path.polygon) plus one or
          more plain fields (e.g. Path.width) of the types "flat" takes
          - see list_compound_point_field()/list_compound_scalar_fields().
          The wire format prefixes each record's scalar field(s) (in
          declaration order) before its own point-count/coordinates:
          `{{width {{x0 y0} {x1 y1} ...}} ...}`.

        None for a plain scalar list (e.g. Shape.rect_masks - already
        excluded from is_create_field() the same way it always was), an
        is_child/parent list, or an embedded-struct list whose element
        doesn't match any of the three shapes above.
        """
        if not self.is_list or self.has_parent() or self.is_child:
            return None
        if self.create_excluded:
            return None
        tk = self._type_klass
        if tk is None or tk.is_enum or tk.has_pool:
            return None
        leaves = tk.embedded_scalar_leaves()
        flag_leaf_types = NUMERIC_LEAF_TYPES + ("bool",)
        if leaves is not None and all(leaf.type in flag_leaf_types for _, leaf in leaves):
            # Excludes a str-leaved flattenable struct (e.g. Text - label
            # is a str leaf embedded_scalar_leaves() itself doesn't
            # reject, since it only checks structural well-formedness,
            # not leaf types) - list_compound_parse_lines()'s "flat" kind
            # always converts leaves numerically (_leaf_value_expr()), so
            # a str leaf would either misconvert silently or fail to
            # compile; excluded here instead of ever generating either.
            return "flat"
        if tk.is_point_list_wrapper():
            return "points"
        point_fields = [
            f
            for f in tk.fields
            if not f.is_list
            and not f.has_parent()
            and not f.is_child
            and f._type_klass is not None
            and f._type_klass.is_point_list_wrapper()
        ]
        if len(point_fields) != 1:
            return None
        others = [f for f in tk.fields if f is not point_fields[0]]
        others_ok = others and all(
            not f.is_list
            and not f.has_parent()
            and not f.is_child
            and not f.is_optional
            and f.type in flag_leaf_types
            for f in others
        )
        return "points_plus_scalars" if others_ok else None

    def list_compound_point_field(self) -> Optional["Field"]:
        """
        For a "points_plus_scalars" list-compound field (see
        list_compound_kind()), the element Klass's own single
        point-list-wrapper-typed field (e.g. Path.polygon) - None for
        "flat"/"points" kinds, which have no such field to single out.
        """
        if self.list_compound_kind() != "points_plus_scalars":
            return None
        tk = self._type_klass
        for f in tk.fields:
            if not f.is_list and not f.has_parent() and not f.is_child and f._type_klass is not None and f._type_klass.is_point_list_wrapper():
                return f
        return None

    def list_compound_scalar_fields(self) -> List["Field"]:
        """
        For a "points_plus_scalars" list-compound field (see
        list_compound_kind()), the element Klass's own remaining fields
        besides list_compound_point_field() (e.g. Path.width) - in
        declaration order, the order list_compound_parse_lines() reads
        them from the flat wire encoding (each record's own scalars
        prefix its point-count/coordinates). Empty for "flat"/"points"
        kinds.
        """
        point_field = self.list_compound_point_field()
        if point_field is None:
            return []
        return [f for f in self._type_klass.fields if f is not point_field]

    @staticmethod
    def _compound_ctor_expr_indexed(klass: "Klass", array_expr: str, base_expr: str, start_offset: int = 0) -> Tuple[str, int]:
        """
        `_compound_ctor_expr()`'s own array-indexed counterpart, used for
        the "flat" list_compound_kind() (e.g. Rect) instead of the
        named-parameter version create_<type>'s own single-struct
        compound fields use - there are no named per-leaf parameters
        here, only a flat `array_expr[base_expr + offset]` positional
        walk (offset 0 omits the "+ 0"). `start_offset` threads a plain
        integer accumulator through nested recursion (Rect -> ll/ur, each
        a Point) rather than nesting "+ 2 + 1"-style string
        concatenation, so a doubly-nested leaf's own index still reads as
        a single "+ 3", not a chain of additions. Returns (ctor
        expression, number of flat slots this call itself consumed - not
        counting start_offset), so a caller stepping through several such
        records in a loop knows how far to advance.
        """
        parts = []
        offset = start_offset
        for f in klass.fields:
            tk = f._type_klass
            if tk is not None and not tk.is_enum:
                sub_expr, consumed = Field._compound_ctor_expr_indexed(tk, array_expr, base_expr, offset)
                parts.append(f".{f.name} = {sub_expr}")
                offset += consumed
            else:
                index_expr = base_expr if offset == 0 else f"{base_expr} + {offset}"
                parts.append(f".{f.name} = " + _array_leaf_value_expr(f, f"{array_expr}[{index_expr}]"))
                offset += 1
        return f"le::{klass.name}{{" + ", ".join(parts) + "}", offset - start_offset

    def list_compound_c_param_name(self) -> str:
        """The flat-array C parameter name for this list-compound create field - `<field>_flat_um`."""
        return f"{self.name}_flat_um"

    def scalar_list_kind(self) -> Optional[str]:
        """
        Whether this is_list field is a list of plain values eligible for
        its own create_<type>/update_<type> flag, which takes a Tcl list:
        "str" for a list of str or of an enum (crossing the Tcl shim as a
        `const std::vector<std::string> &`, an enum's values by name),
        "number" for a list of int/double/dbu/bool or a physical quantity
        (a `const double *` plus count, a dbu list in microns, a quantity
        in the session's user units). None for anything else,
        including a list of embedded structs (see list_compound_kind()).
        """
        if not self.is_list or self.has_parent() or self.is_child or self.create_excluded:
            return None
        tk = self._type_klass
        if tk is not None:
            return "str" if tk.is_enum else None
        if self.type == "str":
            return "str"
        return "number" if self.type in LIST_FIELD_TYPES else None

    def scalar_list_c_param_names(self) -> List[str]:
        """The C parameter name(s) of this scalar-list create field's value:
        `<field>_list` for a "str" list, `<field>_values`/`<field>_value_count`
        for a "number" list."""
        if self.scalar_list_kind() == "str":
            return [f"{self.name}_list"]
        return [f"{self.name}_values", f"{self.name}_value_count"]

    def scalar_list_parse_lines(self, mode: str, fail: Callable[[str], List[str]]) -> List[str]:
        """
        Tcl-shim statements (8-space indented, like
        list_compound_parse_lines()) turning this scalar-list create
        field's slots into a `<field>_value` local of root_value_cpp_type():
        always parsed in create mode (an omitted flag is an empty list),
        only when `has_<field>` is set in update mode. An enum list parses
        each name, an int list refuses a fraction and a small unsigned
        type a value out of its range, a dbu list converts microns
        (needs `dbu_per_um`, see cmd_uses_dbu()) and a physical quantity
        list user units (needs `user_units`).
        """
        name = self.name
        lines: List[str] = []

        def add(text: str = "", depth: int = 0) -> None:
            lines.append(f"        {'    ' * depth}{text}" if text else "")

        # A SharedArray is immutable: collect into a std::vector, which
        # converts to one where the value is used.
        local_type = f"std::vector<{TYPEMAP[self.type][0]}>" if self.shared_array else self.root_value_cpp_type()
        add(f"{local_type} {name}_value;")
        guarded = mode == "update"
        if guarded:
            add(f"if (has_{name})")
            add("{")
        d = 1 if guarded else 0
        tk = self._type_klass
        if self.scalar_list_kind() == "str":
            (param,) = self.scalar_list_c_param_names()
            if tk is None:
                add(f"{name}_value = {self.root_value_cpp_type()}({param}.begin(), {param}.end());", d)
            else:
                add(f"for (const std::string &item : {param})", d)
                add("{", d)
                add(f"    const std::optional<le::{self.type}> parsed = le::{tk.to_snake_case()}_from_string(item.c_str());", d)
                add("    if (!parsed)", d)
                add("    {", d)
                for fail_line in fail(f"-{name}: unrecognized value '{{}}'", "item"):
                    add(f"        {fail_line}", d)
                add("    }", d)
                add(f"    {name}_value.push_back(*parsed);", d)
                add("}", d)
        else:
            param, count = self.scalar_list_c_param_names()
            add(f"for (int32_t i = 0; i < {count}; ++i)", d)
            add("{", d)
            add(f"    const double item = {param}[i];", d)
            if self.type in DBU_TYPES:
                if self.type == "dbu32":
                    add("    if (!fits_dbu32(item, *dbu_per_um))", d)
                    add("    {", d)
                    for fail_line in fail(f"-{name}: {{}} um is too long", "item"):
                        add(f"        {fail_line}", d)
                    add("    }", d)
                value = f"{_to_dbu_fn(self.type)}(item, *dbu_per_um)"
            elif self.type == "bool":
                value = "item != 0.0"
            elif self.type == "double":
                value = "item"
            elif self.type in UNIT_TYPES:
                value = f"le::from_user_units(item, le::PropertyValue::Unit::{UNIT_TYPES[self.type]}, user_units)"
            elif self.type == "float":
                value = "static_cast<float>(item)"
            elif self.type == "unsigned int":
                add("    if (item != std::floor(item) || item < 0 || item > 4294967295.0)", d)
                add("    {", d)
                for fail_line in fail(f"-{name}: {{}} is not an integer from 0 to 4294967295", "item"):
                    add(f"        {fail_line}", d)
                add("    }", d)
                value = "static_cast<unsigned int>(item)"
            else:
                cpp_type = "int" if self.type == "int" else self.type
                if self.type in SMALL_UINT_MAX:
                    bad = f"item != std::floor(item) || item < 0 || item > {SMALL_UINT_MAX[self.type]}"
                    message = f"-{name}: {{}} is not an integer from 0 to {SMALL_UINT_MAX[self.type]}"
                else:
                    bad = _not_an_int("item")
                    message = f"-{name}: {{}} is not an integer"
                add(f"    if ({bad})", d)
                add("    {", d)
                for fail_line in fail(message, "item"):
                    add(f"        {fail_line}", d)
                add("    }", d)
                value = f"static_cast<{cpp_type}>(item)"
            add(f"    {name}_value.push_back({value});", d)
            add("}", d)
        if guarded:
            add("}")
        return lines

    def list_compound_parse_lines(self, mode: str, fail: Callable[[str], List[str]]) -> List[str]:
        """
        Tcl-shim-layer statements (8-space indented, matching tcl_shim.create_native_body()/
        tcl_shim.update_native_body()'s own base indent) that parse this list-compound
        create field's own `<field>_flat_um`/`<field>_flat_count` slots
        (cmd_param_slots()) - the flat, per-record-length-prefixed
        encoding tcl_procs.cmd_tcl_preamble() builds Tcl-side (see its own
        docstring for the exact wire format per kind) - into a ready-to-
        use `<field>_value` local: a plain `std::vector<ElementKlass>` in
        create mode (an omitted flag already means "no records", so the
        parse loop just runs unconditionally over a possibly-empty flat
        array); the same declaration but the parse loop itself guarded by
        `if (has_<field>)` in update mode, so `<field>_value` stays
        default-constructed (empty) - matched by
        Field.update_root_arg_expr()'s own `has_<field> ? std::optional
        (...) : std::nullopt` wrapping - when the flag was never provided
        at all. Assumes a local `dbu_per_um` already exists
        (cmd_uses_dbu() is always True for a list-compound field, so
        tcl_shim.create_native_body()/tcl_shim.update_native_body() already guarantee this by
        the time this runs). Every arity/malformed-encoding check here is
        defense in depth against a caller reaching *_cmd directly with a
        hand-built flat array - the generated Tcl preamble already
        guarantees a well-formed one. `fail(message)` gives the
        statements that report a malformed entry and leave the function.
        """
        kind = self.list_compound_kind()
        element_klass = self._type_klass
        name = self.name
        param = self.list_compound_c_param_name()
        count_param = f"{name}_flat_count"
        lines: List[str] = []

        def add(text: str = "", depth: int = 0) -> None:
            lines.append(f"        {'    ' * depth}{text}" if text else "")

        def add_int_check(value: str, leaf_name: str, depth: int) -> None:
            add(f"if ({_not_an_int(value)})", depth)
            add("{", depth)
            for fail_line in fail(f"-{name}: {leaf_name} {{}} is not an integer", value):
                add(f"    {fail_line}", depth)
            add("}", depth)

        add(f"std::vector<le::{element_klass.name}> {name}_value;")
        guarded = mode == "update"
        if guarded:
            add(f"if (has_{name})")
            add("{")
        d = 1 if guarded else 0

        if kind == "flat":
            leaves = element_klass.embedded_scalar_leaves()
            leaf_count = len(leaves)
            add(f"if ({count_param} % {leaf_count} != 0)", d)
            add("{", d)
            for fail_line in fail(f"-{name}: each entry needs {leaf_count} coordinates"):
                add(f"    {fail_line}", d)
            add("}", d)
            ctor_expr, _ = Field._compound_ctor_expr_indexed(element_klass, param, "i")
            add(f"for (int32_t i = 0; i < {count_param}; i += {leaf_count})", d)
            add("{", d)
            for offset, (flat_name, leaf) in enumerate(leaves):
                if leaf.type == "int":
                    add_int_check(f"{param}[i]" if offset == 0 else f"{param}[i + {offset}]", flat_name, d + 1)
            add(f"    {name}_value.push_back({ctor_expr});", d)
            add("}", d)
        elif kind == "points":
            # {count_param} == 0 is a genuinely valid "zero records"
            # input (not just the Tcl preamble's own always-present
            # record-count prefix collapsing to a 1-element {0} - a
            # direct C caller reasonably passes a truly empty array/0
            # count for "none provided" too), so it's guarded separately
            # from the malformed-encoding checks inside the loop, which
            # only apply once we know at least the record-count prefix
            # itself is present.
            point_field = element_klass.fields[0]  # the sole is_list field (Klass.is_point_list_wrapper())
            add(f"if ({count_param} > 0)", d)
            add("{", d)
            add("    int32_t i = 0;", d)
            add(f"    const int32_t {name}_record_count = static_cast<int32_t>({param}[i++]);", d)
            add(f"    for (int32_t r = 0; r < {name}_record_count; ++r)", d)
            add("    {", d)
            add(f"        if (i >= {count_param})", d)
            add("        {", d)
            for fail_line in fail(f"-{name}: malformed entry"):
                add(f"            {fail_line}", d)
            add("        }", d)
            add(f"        const int32_t {name}_point_count = static_cast<int32_t>({param}[i++]);", d)
            add(f"        if ({name}_point_count < 2 || i + {name}_point_count * 2 > {count_param})", d)
            add("        {", d)
            for fail_line in fail(f"-{name}: each entry needs at least 2 points"):
                add(f"            {fail_line}", d)
            add("        }", d)
            add(f"        le::{element_klass.name} {name}_record;", d)
            add(f"        for (int32_t c = 0; c < {name}_point_count; ++c)", d)
            add("        {", d)
            add(
                f"            {name}_record.{point_field.name}.push_back(le::Point{{.x = to_dbu({param}[i], "
                f"*dbu_per_um), .y = to_dbu({param}[i + 1], *dbu_per_um)}});",
                d,
            )
            add("            i += 2;", d)
            add("        }", d)
            add(f"        {name}_value.push_back(std::move({name}_record));", d)
            add("    }", d)
            add("}", d)
        else:  # "points_plus_scalars"
            # See the "points" branch's own comment on why {count_param}
            # == 0 is guarded separately as a valid "zero records" input,
            # not folded into the malformed-encoding checks below.
            point_field = self.list_compound_point_field()
            scalar_fields = self.list_compound_scalar_fields()
            add(f"if ({count_param} > 0)", d)
            add("{", d)
            add("    int32_t i = 0;", d)
            add(f"    const int32_t {name}_record_count = static_cast<int32_t>({param}[i++]);", d)
            add(f"    for (int32_t r = 0; r < {name}_record_count; ++r)", d)
            add("    {", d)
            add(f"        if (i + {len(scalar_fields)} >= {count_param})", d)
            add("        {", d)
            for fail_line in fail(f"-{name}: malformed entry"):
                add(f"            {fail_line}", d)
            add("        }", d)
            scalar_value_exprs = []
            for sf in scalar_fields:
                if sf.type == "int":
                    add_int_check(f"{param}[i]", sf.name, d + 2)
                scalar_value_exprs.append(_array_leaf_value_expr(sf, f"{param}[i]"))
                add(f"        const auto {name}_{sf.name} = {scalar_value_exprs[-1]};", d)
                add("        ++i;", d)
            add(f"        const int32_t {name}_point_count = static_cast<int32_t>({param}[i++]);", d)
            add(f"        if ({name}_point_count < 2 || i + {name}_point_count * 2 > {count_param})", d)
            add("        {", d)
            for fail_line in fail(f"-{name}: each entry needs at least 2 points"):
                add(f"            {fail_line}", d)
            add("        }", d)
            add(f"        le::{point_field.type} {name}_points;", d)
            add(f"        for (int32_t c = 0; c < {name}_point_count; ++c)", d)
            add("        {", d)
            add(
                f"            {name}_points.{point_field._type_klass.fields[0].name}.push_back(le::Point{{.x = "
                f"to_dbu({param}[i], *dbu_per_um), .y = to_dbu({param}[i + 1], *dbu_per_um)}});",
                d,
            )
            add("            i += 2;", d)
            add("        }", d)
            # Built in element_klass's own declaration order (e.g. Path's
            # width before polygon - the display convention), not
            # point-field-first - C++20 designated initializers must
            # appear in declaration order, and GCC (unlike Clang, which
            # accepts out-of-order designators as a silent extension)
            # rejects a mismatch outright.
            ctor_parts = [
                f".{point_field.name} = std::move({name}_points)" if f is point_field else f".{f.name} = {name}_{f.name}"
                for f in element_klass.fields
            ]
            add(f"        {name}_value.push_back(le::{element_klass.name}{{" + ", ".join(ctor_parts) + "});", d)
            add("    }", d)
            add("}", d)

        if guarded:
            add("}")
        return lines

    def is_create_field(self) -> bool:
        """
        Whether this field gets its own flag on the generated
        create_<type>/update_<type> TCL/API commands - a scalar leaf value
        (str/int/double/dbu/bool/enum), not a parent reference, not a
        child relationship (is_child, set via a future add_X/set_X round,
        not at creation), a flattenable embedded-struct field (Point/Rect/
        Symmetry/DensityCheckWindow/... - see is_compound_create_field()),
        exploded into one flag with several C slots, or a *list* of
        flattenable embedded structs (see list_compound_kind() - e.g.
        Shape.rects/polygons/paths), or a list of plain values (see
        scalar_list_kind() - e.g. Shape.rect_masks). A non-flattenable
        embedded struct (e.g. ParallelRunLengthSpacingTable, a genuine
        variable-size table) stays excluded. Never
        True if create_excluded is set, regardless of what this field
        would otherwise structurally qualify as.
        """
        if self.create_excluded or self.has_parent() or self.is_child:
            return False
        if self.is_list:
            return self.list_compound_kind() is not None or self.scalar_list_kind() is not None
        if self._type_klass is None or self._type_klass.is_enum:
            return True
        return self.is_compound_create_field()

    def create_required(self, mode: str = "create") -> bool:
        """
        Whether create_<type>/update_<type> makes this an unconditionally-
        required flag. mode="update" is always False - nothing is ever
        required to *update* an existing object, that's the entire point
        of the command (an omitted flag there means "leave unchanged", not
        "unset" - see tcl_shim.update_native_body()). In mode="create", mirrors
        is_optional, with these exceptions:
        - A field with a `default` is optional: left out, it takes the
          default.
        - A `bool` flag is always optional: left out, it is false, or
          unset if the field is_optional, or its default.
        - A compound (embedded-struct) field is likewise always optional
          regardless of is_optional - several, e.g. Abstract.size/origin/
          bbox, are is_optional=False today only because they were
          explicitly skipped during the is_optional audit (not a real
          LEF-syntax judgment), and forcing them required would enforce
          that scoping accident rather than a deliberate one.
        """
        if mode == "update":
            return False
        if self.has_default() or self.type == "bool":
            return False
        if self.is_compound_create_field():
            return False
        if self.list_compound_kind() is not None or self.scalar_list_kind() is not None:
            return False
        if self.is_list and self.is_plain_reference_field():
            return False
        return not self.is_optional

    def create_needs_has_flag(self, mode: str = "create") -> bool:
        """
        Whether this create-flag needs a companion `has_<field>` int32_t
        parameter to distinguish "omitted" from "explicitly set to the
        type's zero value" (0/0.0/false) - true nullopt (create) or "leave
        unchanged" (update), not a zero-value default or an unconditional
        overwrite.
        - A compound field always needs one (one has-flag for the whole
          struct, not one per leaf - create_required() is always False for
          these, so this fires in both modes). A list_compound field
          (Field.list_compound_kind()) likewise always needs one - the
          flat array's own element count can't distinguish "omitted" from
          "explicitly provided as an empty list" (both flatten to count
          0), the same "zero is a legitimate value" reasoning `bool`
          needs one for in update mode.
        - str/enum need one only in mode="update" when update_clearable():
          empty means omitted there, so the flag's 2 says "unset it".
        - `bool` needs one in mode="update", where "omitted" (leave
          unchanged) and "explicitly set to false" differ, and in create
          when the field is_optional (omitted means unset) or has a
          default (omitted means the default); otherwise an omitted bool
          is simply false.
        - `int`/`double`/`dbu` need one whenever the flag isn't
          unconditionally required - i.e. always in update mode (nothing
          is required there), and in create mode whenever create_required()
          is False.
        """
        if self.is_compound_create_field() or self.list_compound_kind() is not None or self.scalar_list_kind() is not None:
            return True
        if mode == "update":
            # A clearable str/enum needs one too: 2 means "unset it".
            return self.type in ("int", "double", "bool") or self.type in DBU_TYPES or self.type in SMALL_UINT_MAX or self.type in UNIT_TYPES or self.update_clearable()
        if self.type == "bool":
            return self.has_default() or self.is_optional
        return self.create_required() is False and (self.type in ("int", "double") or self.type in DBU_TYPES or self.type in SMALL_UINT_MAX or self.type in UNIT_TYPES)

    def create_c_param_name(self) -> str:
        """
        The C-level parameter name for this create-field's value slot -
        `<name>_um` for a dbu field (its value crosses the Tcl shim in
        microns, converted via database_units_microns()/to_dbu() - the
        same microns-at-the-C-boundary convention every dbu-crossing
        parameter in this generated surface follows), the bare field
        name for everything else.
        """
        return f"{self.name}_um" if self.type in DBU_TYPES else self.name

    def create_c_type(self) -> str:
        """
        The C type of this create-field's own value slot (not counting
        any companion has_<field> parameter - see create_needs_has_flag).
        str and enum fields both cross the Tcl shim as `const char *` -
        enum-typed flags take the same spelling to_string()/from_string()
        use (e.g. "INPUT"), parsed via the matching generated
        <enum>_from_string() inside the generated create_<type> body,
        rather than a raw numeric code a caller would have to already
        know the encoding of.
        """
        if self.type == "str" or self.is_enum_type():
            return "const char *"
        if self.type in DBU_TYPES:
            return "double"
        if self.type == "bool":
            return "int32_t"
        if self.type == "int" or self.type in SMALL_UINT_MAX:
            return "int32_t"
        if self.type == "double" or self.type in UNIT_TYPES:
            return "double"
        raise ValueError(f"create_c_type: unsupported create-field type {self.type!r} on field {self.name!r}")

    def cmd_param_slots(self, mode: str = "create") -> List[Tuple[str, str]]:
        """
        Every (c_type, param_name) positional slot this field occupies in
        a generated create_<type>_native/update_<type>_native (or the matching
        create_<type>_cmd/update_<type>_cmd shim) signature, in order: the
        has_<field> companion first (create_needs_has_flag(mode)), then
        one value slot per scalar leaf - exactly one for a plain field,
        N for a compound one (Point 2, Rect 4, Symmetry 3). This is the
        single place "one field -> one or more positional slots" is
        defined - create_api_params/create_shim_params/their update_*
        counterparts and cmd_forward_exprs() all derive from it, so a
        signature can never drift from a call site.
        """
        slots: List[Tuple[str, str]] = []
        if self.create_needs_has_flag(mode):
            slots.append(("int32_t", f"has_{self.name}"))
        if self.list_compound_kind() is not None:
            slots.append(("const double *", self.list_compound_c_param_name()))
            slots.append(("int32_t", f"{self.name}_flat_count"))
            return slots
        if self.scalar_list_kind() == "str":
            slots.append(("const std::vector<std::string> &", self.scalar_list_c_param_names()[0]))
            return slots
        if self.scalar_list_kind() == "number":
            values, count = self.scalar_list_c_param_names()
            slots += [("const double *", values), ("int32_t", count)]
            return slots
        ck = self.compound_klass()
        if ck is None:
            slots.append((self.create_c_type(), self.create_c_param_name()))
            return slots
        for flat, leaf in ck.embedded_scalar_leaves():
            slots.append((_leaf_c_type(leaf), _leaf_param_name(self.name, flat, leaf)))
        return slots

    def cmd_forward_exprs(self, mode: str = "create") -> List[str]:
        """
        The expression(s) forwarding this field's own value(s) from a
        create_<type>_cmd/update_<type>_cmd shim call to
        create_<type>_native/update_<type>_native, in cmd_param_slots(mode) order
        - identical to the raw parameter for a numeric/compound-leaf slot,
        but converts an empty/null string to a real nullptr for an
        optional (or update-mode) str/enum field. Tcl/SWIG can't produce a
        null `const char *` argument directly (a Tcl string is never
        itself "null", only empty), so "empty means omitted" has to be
        applied here, at the first point value is actually plain C++ -
        matches the same "empty flag value means omitted" convention this
        codebase's hand-written -flag parsing already used everywhere
        (e.g. create_terminal_port's own `if {$opts(-terminal) eq {}}`
        check) before this generator existed.
        """
        exprs: List[str] = []
        if self.create_needs_has_flag(mode):
            exprs.append(f"has_{self.name}")
        if self.list_compound_kind() is not None:
            exprs.append(self.list_compound_c_param_name())
            exprs.append(f"{self.name}_flat_count")
            return exprs
        if self.scalar_list_kind() is not None:
            return exprs + self.scalar_list_c_param_names()
        ck = self.compound_klass()
        if ck is not None:
            for flat, leaf in ck.embedded_scalar_leaves():
                exprs.append(_leaf_param_name(self.name, flat, leaf))
            return exprs
        name = self.create_c_param_name()
        if (self.type == "str" or self.is_enum_type()) and not self.create_required(mode):
            exprs.append(f"({name} && {name}[0]) ? {name} : nullptr")
        else:
            exprs.append(name)
        return exprs

    def cmd_uses_dbu(self) -> bool:
        """
        Whether this create/update field needs the shared `dbu_per_um`
        local (database_units_microns()) computed somewhere in the
        generated body - true for a plain dbu field, or a compound field
        with at least one dbu leaf (Point/Rect/DensityCheckWindow all
        qualify; Symmetry, all-bool, does not).
        """
        if self.type in DBU_TYPES:
            return True
        if self.list_compound_kind() is not None:
            return True
        ck = self.compound_klass()
        if ck is None:
            return False
        return any(leaf.type in DBU_TYPES for _, leaf in ck.embedded_scalar_leaves())

    def cmd_value_expr(self) -> str:
        """
        The Tcl-shim-layer expression producing this field's final typed
        C++ value, assuming it was provided - no has-flag/nullopt
        wrapping (create_struct_init_expr() and tcl_shim.update_native_body()
        each apply that themselves, since they wrap it differently -
        std::optional in a struct initializer vs. a plain value forwarded
        to Root::update_<klass>()). A plain field reuses the exact
        to_dbu(...)/*parsed_<enum>/!= 0/identity conversions
        create_struct_init_expr() already established; a compound field
        recurses over the *struct* (not the flat leaf list, so nesting
        like Rect{ll: Point, ur: Point} round-trips correctly) via
        _compound_ctor_expr().
        """
        ck = self.compound_klass()
        if ck is not None:
            return self._compound_ctor_expr(ck, self.name)
        name = self.create_c_param_name()
        if self.is_enum_type():
            return f"*parsed_{self.name}"
        if self.type in DBU_TYPES:
            return f"{_to_dbu_fn(self.type)}({name}, *dbu_per_um)"
        if self.type in UNIT_TYPES:
            return f"le::from_user_units({name}, le::PropertyValue::Unit::{UNIT_TYPES[self.type]}, user_units)"
        if self.type == "bool":
            return f"{name} != 0"
        if self.type in SMALL_UINT_MAX:
            return f"static_cast<{self.type}>({name})"
        return name

    @staticmethod
    def _compound_ctor_expr(klass: Klass, prefix: str) -> str:
        """
        `le::<Klass>{.field = <expr>, ...}` for a compound field's value,
        recursing into any nested embedded struct (e.g. Rect's own ll/ur
        Points) so the constructed value has the right nested shape, not
        a flat list of leaves. `prefix` accumulates the flattened
        parameter-name prefix (e.g. "bbox", then "bbox_ll" for Rect.ll).
        """
        parts = []
        for f in klass.fields:
            tk = f._type_klass
            if tk is not None and not tk.is_enum:
                parts.append(f".{f.name} = " + Field._compound_ctor_expr(tk, f"{prefix}_{f.name}"))
            else:
                parts.append(f".{f.name} = " + _leaf_value_expr(f, _leaf_param_name(prefix, f.name, f)))
        return f"le::{klass.name}{{" + ", ".join(parts) + "}"

    def create_struct_init_expr(self) -> str:
        """
        The `.field = <expr>` initializer value for this create-field
        inside create_<type>_native's own `le::<Klass>Data{...}` construction.
        Assumes (built by tcl_shim.create_native_body(), which emits them in
        this order): a local `parsed_<name>` variable already exists for
        an enum field (declared/validated earlier in the function body),
        and `dbu_per_um` already exists for a field with cmd_uses_dbu().
        """
        if self.is_compound_create_field():
            # The flag is optional either way; a non-optional field
            # defaults to the zero value when it's omitted.
            if not self.is_optional:
                return f"has_{self.name} ? {self.cmd_value_expr()} : le::{self.type}{{}}"
            return f"has_{self.name} ? std::optional<le::{self.type}>({self.cmd_value_expr()}) : std::nullopt"
        if self.list_compound_kind() is not None:
            # tcl_shim.create_native_body() already parsed the flat wire
            # encoding into a `<field>_value` std::vector<ElementKlass>
            # local (see Field.list_compound_parse_lines()) - an omitted
            # flag already means "no records" there (create mode's parse
            # loop always runs, has_<field> or not), so this is a plain
            # move, never optional-wrapped - ShapeData.rects etc. are
            # themselves plain std::vector<T>, never std::optional<...>.
            return f"std::move({self.name}_value)"
        if self.scalar_list_kind() is not None:
            # Parsed by Field.scalar_list_parse_lines(); stored as a plain list.
            return f"std::move({self.name}_value)"
        name = self.create_c_param_name()
        if self.is_enum_type():
            given, value = f"parsed_{self.name}", f"*parsed_{self.name}"
        elif self.type == "str":
            given, value = name, name
        elif self.type in DBU_TYPES or self.type in UNIT_TYPES or self.type in SMALL_UINT_MAX or self.type in ("bool", "int", "double"):
            given, value = f"has_{self.name}", self.cmd_value_expr()
        else:
            raise ValueError(f"create_struct_init_expr: unsupported create-field type {self.type!r} on field {self.name!r}")
        if self.create_required():
            return name if self.type == "str" else value
        if self.type == "bool" and not self.create_needs_has_flag():
            return value
        value_type = self.root_value_cpp_type(qualified=True)
        if self.has_default():
            # An omitted flag takes the field's default.
            if self.is_optional:
                return f"{given} ? std::optional<{value_type}>({value}) : std::optional<{value_type}>({self.default_cpp()})"
            return f"{given} ? {value} : {self.default_cpp()}"
        if self.is_enum_type():
            return given
        return f"{given} ? std::optional<{value_type}>({value}) : std::nullopt"

    def root_value_cpp_type(self, qualified: bool = True) -> str:
        """
        The bare (non-is_optional-wrapped) final C++ type of this create
        field's own value - the T in Root::update_<klass>'s
        std::optional<T> parameter for this field (Klass.
        update_root_params()) and in the std::optional<T>(...) this
        field's own update_root_arg_expr() constructs at the Tcl shim
        call site. Deliberately independent of get_cpp_type()'s own
        is_optional wrapping - Root's "was this field provided in this
        update call" signal (the outer std::optional this method's
        result gets wrapped in) is a different concept from whether the
        field's own database storage is itself is_optional (the inner
        type here), and wrapping both together would double-wrap a field
        that's_optional=True in storage (e.g. Terminal.shape,
        Abstract.size). `qualified=True` (the Tcl-shim-layer call site,
        outside `namespace le`) prefixes an enum/compound type with
        "le::"; `qualified=False` (root_hpp_j2.py's own parameter
        declaration, already inside `namespace le`) leaves it bare.
        """
        if self.list_compound_kind() is not None or self.scalar_list_kind() is not None:
            if self.list_compound_kind() is not None or self.is_enum_type():
                element = f"le::{self.type}" if qualified else self.type
            else:
                element = TYPEMAP[self.type][0] if self.type in TYPEMAP else self.type
            container = self.list_container()
            if container != "std::vector" and qualified:
                container = "le::" + container
            return f"{container}<{element}>"
        ck = self.compound_klass()
        if ck is not None:
            return f"le::{self.type}" if qualified else self.type
        if self.is_enum_type():
            return f"le::{self.type}" if qualified else self.type
        if self.type == "str":
            return "std::string"
        if self.type in DBU_TYPES:
            return "int64_t"
        if self.type == "bool":
            return "bool"
        if self.type == "int":
            return "int"
        if self.type in SMALL_UINT_MAX:
            return self.type
        if self.type == "double" or self.type in UNIT_TYPES:
            return "double"
        raise ValueError(f"root_value_cpp_type: unsupported create-field type {self.type!r} on field {self.name!r}")

    def update_root_arg_expr(self) -> str:
        """
        The Tcl-shim-layer argument this field contributes to the single
        Root::update_<klass>(...) call in tcl_shim.update_native_body() -
        always std::optional<T> (T = root_value_cpp_type()), regardless
        of whether the field's own database storage is is_optional
        (Root's "was this field provided" signal is independent of
        storage optionality - see root_value_cpp_type()). An enum field
        reuses the parsed_<name> local tcl_shim.update_native_body() already builds
        (identical shape to tcl_shim.create_native_body()'s own non-required enum
        branch, since create_required("update") is always False); a str
        field applies the same "empty means omitted" convention inline
        (no has_<field> companion exists for str - see
        create_needs_has_flag()); every other field (numeric/bool/
        compound) uses its own has_<field> flag and cmd_value_expr() -
        safe to dereference *dbu_per_um inside that expression even
        though it's fetched unconditionally, since the surrounding
        ternary only evaluates the branch it selects.
        """
        if self.scalar_list_kind() is not None:
            return f"has_{self.name} ? std::optional<{self.root_value_cpp_type()}>(std::move({self.name}_value)) : std::nullopt"
        if self.is_enum_type():
            return f"parsed_{self.name}"
        if self.type == "str":
            name = self.create_c_param_name()
            return f"({name} && {name}[0]) ? std::optional<std::string>({name}) : std::nullopt"
        if self.list_compound_kind() is not None:
            # tcl_shim.update_native_body()'s own list-compound parsing already
            # guards the parse loop itself with `if (has_<field>)`, but
            # `<field>_value` stays a plain std::vector<ElementKlass> (see
            # Field.list_compound_parse_lines()) - the optional wrap
            # happens here, at the same call site every other has-flag
            # field wraps its own value at.
            return f"has_{self.name} ? std::optional<{self.root_value_cpp_type()}>({self.name}_value) : std::nullopt"
        cpp_type = self.root_value_cpp_type()
        # A clearable field's has-flag is 2 to unset it: only 1 is a value.
        given = f"has_{self.name} == 1" if self.update_clearable() else f"has_{self.name}"
        return f"{given} ? std::optional<{cpp_type}>({self.cmd_value_expr()}) : std::nullopt"

    def get_example(self) -> Any:
        """
        Get the example value for the field.

        Returns:
            Any: The example value.
        """
        example = self.example
        if self._parent_field is not None:
            example = self.to_camel_case()
        elif isinstance(example, str):
            example = f'std::string("{example}")'
        elif isinstance(example, list):
            example = "{}"
        elif example is None:
            example = "nullptr"
        elif isinstance(example, bool):
            example = str(example).lower()
        elif isinstance(example, float):
            example = f"{example}f"
        return example

    def _optional_default_cpp(self) -> str:
        """
        Value-initialized default ("<bare-type>{}") for an is_optional
        field's unset case - 0/0.0 for numeric types, "" for std::string,
        a zero-initialized aggregate for a reference to another (always
        non-pooled, plain-struct) Klass like Point/Foreign. Same bare-type
        resolution get_cpp_type() itself uses before wrapping in
        std::optional<...>, kept in sync with it deliberately (not calling
        get_cpp_type() directly, since that already applies the
        std::optional<> wrapper this method exists to unwrap).
        """
        cpp_type = TYPEMAP[self.type][0] if self.type in TYPEMAP else self.type
        # A multi-word builtin ("unsigned char") can't be written T{}.
        return f"static_cast<{cpp_type}>(0)" if " " in cpp_type else f"{cpp_type}{{}}"

    def _optional_value_needs_unwrap(self) -> bool:
        """
        Whether an is_optional field's storage is actually
        std::optional<T>-wrapped in generated C++ (get_cpp_type()'s own
        rule), so wrap_with_to_string() reads it with `.value_or(...)` and
        the property wrappers check has_value() and show an unset one as
        no value (`PropertyValue::make_none`, or `{}` in a
        to_property_string() element). True for
        every is_optional field except a reference to another pooled
        (has_pool=True), non-enum Klass (Instance.reference_design,
        Shape.layer) - get_cpp_type() stores that as a bare <Type>Id
        either way (never std::optional<...>-wrapped, since "unset" is
        just the id's own default-invalid value, the same convention a
        parent field's own bare <Parent>Id already uses) - calling
        .value_or(...) on one would be a compile error, not just wrong
        output.
        """
        return self.is_optional and not (
            self.is_reference()
            and self._type_klass is not None
            and not self._type_klass.is_enum
            and self._type_klass.has_pool
        )

    def wrap_with_to_string(self, code, namespace) -> str:
        if self.is_list:
            return f"std::to_string({code}.size())"

        if self._optional_value_needs_unwrap():
            # .value_or(...), not .value() - an unset optional field (LEF
            # marks plenty of fields genuinely optional, e.g. Abstract's
            # own POWER statement) must never throw
            # std::bad_optional_access just because to_string()/
            # to_properties() below got called on it - matches this
            # project's "no exceptions for expected-missing-data paths"
            # convention (CLAUDE.md), not merely a style preference here.
            # Skipped for a reference-to-pooled-klass field (Shape.layer) -
            # see _optional_value_needs_unwrap()'s own docstring for why.
            code = f"{code}.value_or({self._optional_default_cpp()})"

        if self.is_reference():
            return f"{namespace}::to_string({code}{'.id' if self.occurrence else ''})"

        if self.type == "str":
            return code

        return f"std::to_string({code})"

    def _references_embedded_klass(self) -> bool:
        """
        True only for a reference field whose target has its own
        to_property_string() overload - a plain embedded (non-pooled)
        struct like Point/Rect/Polygon. False for an enum (only
        to_string() is generated for those) and false for a reference to
        a pooled Klass (INDEXED_POOLS export represents those as a bare
        XxxId - e.g. Instance.reference_design - which likewise only has
        a generic to_string() overload in ids.hpp, not a per-class
        to_property_string()).
        """
        return (
            self._type_klass is not None
            and not self._type_klass.is_enum
            and not self._type_klass.has_pool
        )

    def wrap_with_to_property_string(self, code, namespace, dbu_var="dbu_per_um", unwrapped=False) -> str:
        """
        Fully-expanded string form of this field, used by
        to_property_string() - the get_properties()-facing analog of
        wrap_with_to_string(), which deliberately collapses list fields
        (and, transitively, anything nested inside them) to a bare count
        for compact debug logging. This one recurses all the way down
        instead, so e.g. Shape.polygons's own Polygon.points list - and
        Shape.paths's Path.polygon.points, one level deeper still -
        actually appear, not just their counts. An enum-typed reference,
        or a reference to a pooled Klass (stored as a bare Id, e.g.
        Instance.reference_design), is the exception: neither has a
        to_property_string() overload (see _references_embedded_klass()),
        so those keep going through to_string(), same as
        wrap_with_to_string() already does for them.

        A `dbu`-typed scalar converts to microns via `dbu_var` (in scope
        at every to_property_string()/to_property_list_string() call site
        - see struct_hpp_j2.py) and formats with format_coordinate_um(),
        instead of the raw integer std::to_string() would otherwise give,
        so every `dbu` field converts the same way, recursively.

        Every value is one Tcl list element: a string is quoted
        (tcl_list_element), so an empty one or one with spaces keeps its
        place, and a list of plain values is one braced element of its
        values, each shown as wrap_with_to_display_property shows them.

        A scalar reference to an embedded klass is wrapped in its own
        "{...}" here - to_property_string() itself returns bare,
        unbracketed content (its own fields space-joined, no enclosing
        brace of its own), so every *splice* site (this one, a scalar
        reference field nested in a parent struct; and
        wrap_with_to_display_property()'s own matching branch, a
        top-level property-table row) is responsible for adding exactly
        one wrapping brace pair around the nested value it embeds - the
        same responsibility to_property_list_string() already carries
        per list item. This gives the "{{llx lly} {urx ury}}" shape
        generically: Point has no embedded-klass fields of its own so it
        stays bare ("llx lly"), Rect's own "ll"/"ur" fields each wrap
        their Point in one brace pair, and whatever embeds a whole Rect
        (a list, or a scalar field like Abstract.bbox) adds the outer
        pair.
        """
        if self.is_list:
            if self.is_reference() and self._references_embedded_klass():
                return f"{namespace}::to_property_list_string({code}, {dbu_var})"
            item = self._scalar_list_item_display_expr("item", namespace, dbu_var)
            if item is not None:
                return (
                    f"{namespace}::tcl_list_element({namespace}::to_tcl_list({code}, "
                    f"[&](const auto &item) {{ return {item}; }}))"
                )
            return f"std::to_string({code}.size())"

        if self._optional_value_needs_unwrap() and not unwrapped:
            # An unset optional field is an empty element.
            value = self.wrap_with_to_property_string(f"(*{code})", namespace, dbu_var, unwrapped=True)
            return f'({code}.has_value() ? {value} : std::string("{{}}"))'

        if self.is_reference():
            if self._references_embedded_klass():
                return f'"{{" + {namespace}::to_property_string({code}, {dbu_var}) + "}}"'
            return f"{namespace}::to_string({code}{'.id' if self.occurrence else ''})"

        if self.type == "str":
            return f"{namespace}::tcl_list_element({code})"

        if self.type in DBU_TYPES:
            return f"{namespace}::format_coordinate_um({namespace}::{_to_um_fn(self.type)}({code}, {dbu_var}))"

        if self.type == "bool":
            return f"{namespace}::bool_text({code})"

        return f"std::to_string({code})"

    def wrap_with_to_property(self, code, namespace, unwrapped=False) -> str:
        """
        PropertyValue::make_*(name, ...) call for this field - the
        property-table analog of wrap_with_to_string. A list of a
        non-pooled Klass (Rect/Polygon/Path/etc. - get_property_fields()
        already excludes is_child+is_reference fields like
        Abstract.terminals as structural, not user-facing data, so any
        is_list+is_reference field reaching here is always an embedded
        value list) reports its full contents, one brace-delimited
        Tcl-list item per element via that element's own
        to_property_string() (the fully-recursive sibling of to_string()
        - see wrap_with_to_property_string()), rather than just
        "<name>_count" - a bare count was confusing once the real data
        (e.g. every Shape.rects coordinate) was one property lookup away
        anyway. A list of a plain scalar (int/str/double/...) still
        reports only "<name>_count", numeric kind (INT vs DOUBLE)
        preserved rather than collapsed to a string. A scalar
        (non-list) embedded-struct reference field is expanded the same
        fully-recursive way (e.g. Path.polygon's own points list, not
        just its count) - an enum, or a reference to a pooled Klass
        (e.g. Instance.reference_design, stored as a bare Id), is the
        exception, via to_string() same as before - see
        _references_embedded_klass().

        Deliberately leaves `dbu` fields as a raw PropertyValue::INT (not
        micron-converted) - this is also the method backing get_field(),
        the filter-expression leaf lookup (struct_hpp_j2.py), which has
        no Root/dbu_per_um context and whose numeric comparisons
        (`-filter "width > 1000"`) are defined in raw database units. Use
        wrap_with_to_display_property() instead for anything actually
        shown to a user - see its own docstring.
        """
        # Note: get_filterable_scalar_fields() (the only real caller, via
        # get_field()) excludes every reference-to-non-enum-klass field
        # (see its own docstring), so the is_list/is_reference-embedded
        # branches below are unreachable in practice - kept correct
        # (with a literal dbu_per_um=1.0, since no such variable is ever
        # in scope in get_field()) as defense-in-depth rather than left
        # subtly broken if that filter ever changes.
        name = self.name
        if self.is_list:
            if self.is_reference() and self._references_embedded_klass():
                return f'{namespace}::PropertyValue::make_string("{name}", {namespace}::to_property_list_string({code}, 1.0))'
            return f'{namespace}::PropertyValue::make_int("{self.property_row_name()}", static_cast<int64_t>({code}.size()))'

        if self._optional_value_needs_unwrap() and not unwrapped:
            # An unset optional field has no value (not 0).
            value = self.wrap_with_to_property(f"(*{code})", namespace, unwrapped=True)
            return f'({code}.has_value() ? {value} : {namespace}::PropertyValue::make_none("{name}"))'
        value = code

        if self.is_reference():
            if not self._references_embedded_klass():
                return f'{namespace}::PropertyValue::make_string("{name}", {namespace}::to_string({value}{".id" if self.occurrence else ""}))'
            return f'{namespace}::PropertyValue::make_string("{name}", "{{" + {namespace}::to_property_string({value}, 1.0) + "}}")'
        if self.type == "str":
            return f'{namespace}::PropertyValue::make_string("{name}", {value})'
        if self.type in ("float", "double", "long double"):
            return f'{namespace}::PropertyValue::make_double("{name}", static_cast<double>({value}))'
        if self.type in UNIT_TYPES:
            # The SI value, tagged so -filter compares it in user units.
            return f'{namespace}::PropertyValue::make_double("{name}", {value}, {namespace}::PropertyValue::Unit::{UNIT_TYPES[self.type]})'
        if self.type in DBU_TYPES:
            # Still the raw value, but tagged so -filter and chained
            # property paths can work in microns - see filter.hpp.
            unit = "DBU2" if self.type == "dbu2" else "DBU"
            return f'{namespace}::PropertyValue::make_int("{name}", static_cast<int64_t>({value}), {namespace}::PropertyValue::Unit::{unit})'
        if self.type == "bool":
            return f'{namespace}::PropertyValue::make_bool("{name}", {value})'
        return f'{namespace}::PropertyValue::make_int("{name}", static_cast<int64_t>({value}))'

    def _scalar_list_item_display_expr(self, item: str, namespace: str, dbu_var: str) -> Optional[str]:
        """
        A std::string expression showing one element `item` of this list
        of plain values (str, enum, number, bool) the way a scalar field
        of its type shows - a dbu in microns, a bool as true/false. None for a
        list of anything else.
        """
        tk = self._type_klass
        if tk is not None:
            return f"{namespace}::to_string({item})" if tk.is_enum else None
        if self.type == "str":
            return f"std::string({item})"
        if self.type in DBU_TYPES:
            return f"{namespace}::format_coordinate_um({namespace}::{_to_um_fn(self.type)}({item}, {dbu_var}))"
        if self.type in ("float", "double", "long double") or self.type in UNIT_TYPES:
            return f"std::format(\"{{}}\", static_cast<double>({item}))"
        if self.type == "bool":
            return f"{namespace}::bool_text({item})"
        if self.type in ("int", "unsigned int") or self.type in SMALL_UINT_MAX:
            return f"std::to_string(static_cast<int64_t>({item}))"
        return None

    def property_row_name(self) -> str:
        """
        The name of this field's to_properties() row: its own, or
        `<name>_count` for a list shown only by its length.
        """
        if (
            self.is_list
            and not (self.is_reference() and self._references_embedded_klass())
            and not self.is_plain_reference_field()
            and self._scalar_list_item_display_expr("item", "le", "dbu_per_um") is None
        ):
            return f"{self.name}_count"
        return self.name

    def wrap_with_to_display_property(self, code, namespace, dbu_var="dbu_per_um", unwrapped=False) -> str:
        """
        The to_properties()-facing sibling of wrap_with_to_property(),
        used for every user-visible property table (get_properties/
        report_properties, the Property Viewer) - identical except a
        `dbu` scalar becomes a micron-formatted STRING
        (format_coordinate_um(to_um(value, dbu_var))) instead of a raw
        PropertyValue::INT, and every recursive to_property_string()/
        to_property_list_string() call threads `dbu_var` through so a
        `dbu` field nested inside an embedded struct (e.g. Point.x via
        Rect.ll) converts too, so every type's embedded
        Rect/Point/Polygon/Path fields show clean microns. A list of plain
        values shows as a Tcl list of them under its own name; a list of a
        physical quantity is SI, tagged with its unit for the session to
        convert, as a single value is.
        """
        name = self.name
        if self.is_list:
            if self.is_reference() and self._references_embedded_klass():
                return f'{namespace}::PropertyValue::make_string("{name}", {namespace}::to_property_list_string({code}, {dbu_var}))'
            if self.is_plain_reference_field():
                # Tokens need the Root: the property table fills them in.
                return f'{namespace}::PropertyValue::make_string("{name}", std::string())'
            item = self._scalar_list_item_display_expr("item", namespace, dbu_var)
            if item is not None:
                unit = f", {namespace}::PropertyValue::Unit::{UNIT_TYPES[self.type]}" if self.type in UNIT_TYPES else ""
                return (
                    f'{namespace}::PropertyValue::make_string("{name}", {namespace}::to_tcl_list({code}, '
                    f"[&](const auto &item) {{ return {item}; }}){unit})"
                )
            return f'{namespace}::PropertyValue::make_int("{self.property_row_name()}", static_cast<int64_t>({code}.size()))'

        if self._optional_value_needs_unwrap() and not unwrapped:
            value = self.wrap_with_to_display_property(f"(*{code})", namespace, dbu_var, unwrapped=True)
            return f'({code}.has_value() ? {value} : {namespace}::PropertyValue::make_none("{name}"))'
        value = code

        if self.is_reference():
            if not self._references_embedded_klass():
                return f'{namespace}::PropertyValue::make_string("{name}", {namespace}::to_string({value}{".id" if self.occurrence else ""}))'
            return f'{namespace}::PropertyValue::make_string("{name}", "{{" + {namespace}::to_property_string({value}, {dbu_var}) + "}}")'
        if self.type == "str":
            return f'{namespace}::PropertyValue::make_string("{name}", {value})'
        if self.type in DBU_TYPES:
            return f'{namespace}::PropertyValue::make_string("{name}", {namespace}::format_coordinate_um({namespace}::{_to_um_fn(self.type)}({value}, {dbu_var})))'
        if self.type in UNIT_TYPES:
            # The SI value, tagged: the session shows it in user units.
            return f'{namespace}::PropertyValue::make_double("{name}", {value}, {namespace}::PropertyValue::Unit::{UNIT_TYPES[self.type]})'
        if self.type in ("float", "double", "long double"):
            return f'{namespace}::PropertyValue::make_double("{name}", static_cast<double>({value}))'
        if self.type == "bool":
            return f'{namespace}::PropertyValue::make_bool("{name}", {value})'
        return f'{namespace}::PropertyValue::make_int("{name}", static_cast<int64_t>({value}))'


@dataclass
class Purpose:
    """
    One view-layer purpose: a kind of object the renderer draws, toggled as
    one column across every layer. Declaration order is the C++ enum's
    order; anything persisted uses the label, never the ordinal.

    Attributes:
        name (str): The C++ enumerator, UPPER_SNAKE_CASE (e.g. TRACK_PREFERRED).
        label (str): The user-facing keyword, camelCase (e.g. trackPreferred) -
            what the Tcl purpose commands take and the Layers panel shows.
        description (str): What is drawn on it, for users.
        visible_by_default (bool): Visible until the user hides it.
        selectable_by_default (bool): Selectable until the user turns it off.
        has_selectable_objects (bool): Whether anything drawn on it can be
            selected at all; false hides its selectable toggle.
        under_placements (bool): Background, drawn beneath a design's placed
            cells' content (rows, outlines); otherwise drawn over it (wires,
            pins), so a design's own routes stay visible over its cells.
    """

    name: str
    label: str
    description: str
    visible_by_default: bool = True
    selectable_by_default: bool = True
    has_selectable_objects: bool = False
    under_placements: bool = False


@dataclass
class Render:
    """
    Declares that a class is drawn in the Layout view: each object's owned
    Shapes go on `purpose`'s own row (one pseudo-row, whatever their
    layers), or with `per_layer` in `purpose`'s column of their layer's row.
    When the purpose has selectable objects, a click on a Shape selects its
    object whole (a RenderedObject). The class needs a parent field of type Layout and a list of
    Shapes it owns (owner=True). codegen --target render lists every such
    class in renderable_classes.hpp, which the resolver, the hit tests and
    collect_dirty read, so a renderable class needs no hand-written core
    code.

    Attributes:
        purpose (Purpose): The class's own purpose, added after the core
            purposes. An extension's purpose name and label carry its prefix.
        tiled (bool): Split a Layout's objects into spatial tiles, like
            routes, so an edit rebuilds a tile or two rather than all of
            them - for classes with many objects per Layout.
        per_layer (bool): Draw each Shape in a `purpose` column of its
            layer's row, like routes, so it is shown and selected per layer
            as well as per purpose. A Shape with no layer, or one the
            Technology doesn't have, still draws on the purpose's own row.
        label_field (str): A `str` field of the class whose value labels
            each object in the Layout view, like a placement's name: one
            label per row it draws on, placed on its shapes there and
            hidden with that row. None draws no labels.
        outline_color (tuple): The purpose's own row's outline color,
            (r, g, b) or (r, g, b, a), each 0-255. None takes fill_color's
            red, green and blue, opaque, or with neither set the next
            palette color.
        fill_color (tuple): The purpose's own row's fill color, as
            outline_color; an alpha of 0 draws outlines only. None takes
            outline_color's red, green and blue, translucent.
        fill_pattern (str): How shapes are filled: NONE (flat, in the fill
            color), DIAGONAL_STRIPES_NE, DIAGONAL_STRIPES_NW, BRICK or DOTS
            (in the outline color; none when the fill color's alpha is 0),
            or CROSS (no fill, an X across each shape).
            Applies to the purpose's own row and, with `per_layer`, its
            columns, which otherwise take their layer's conductor pattern.
            Colors don't apply to the columns: those follow their layer.
    """

    purpose: "Purpose"
    tiled: bool = False
    per_layer: bool = False
    label_field: Optional[str] = None
    outline_color: Optional[tuple] = None
    fill_color: Optional[tuple] = None
    fill_pattern: Optional[str] = None
