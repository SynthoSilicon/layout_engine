"""Validates a schema against a set of rules"""

from abc import ABC
from dataclasses import dataclass
from typing import List, Sequence

from codegen.schema import (
    DBU_TYPES,
    LIST_FIELD_TYPES,
    NUMERIC_LEAF_TYPES,
    SHARED_ARRAY_TYPES,
    SINGLE_FIELD_TYPES,
    TYPEMAP,
    UNIT_TYPES,
    Klass,
    Schema,
)


@dataclass
class RuleError:
    """
    Represents a rule error

    Attributes:
        message: The error message
    """

    message: str


@dataclass
class BaseRule(ABC):
    """
    Base class for all rules

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    name: str
    description: str

    def validate(self, schema: Schema) -> List[RuleError]:
        """
        Validates a schema against a rule

        Args:
            schema: The schema to validate

        Returns:
            A list of errors
        """

        raise NotImplementedError


class RuleSet:
    """
    Represents a set of rules

    Attributes:
        rules: The list of rules
    """

    def __init__(self, rules: Sequence[BaseRule]):
        self.rules = rules

    def validate(self, schema) -> List[RuleError]:
        """
        Validates a schema against a set of rules

        Args:
            schema: The schema to validate

        Returns:
            A list of errors
        """

        errors = []

        for rule in self.rules:
            errors += rule.validate(schema)

        return errors


class FieldsHaveValidTypeRules(BaseRule):
    """
    Rule that checks if all fields have a valid type

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        # Valid primitive types
        valid_types = list(TYPEMAP.keys())

        # Valid class types
        valid_types.extend([klass.name for klass in schema.classes])

        errors = []
        for klass in schema.classes:
            for field in klass.fields:
                if field.type in valid_types:
                    continue
                errors.append(
                    RuleError(
                        f"Field {field.name} in klass {klass.name} has an invalid type {field.type}"
                    )
                )
        return errors


class FieldExampleMatchesTypeRule(BaseRule):
    """
    Rule that checks if the example matches the field type

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            if klass.is_enum:
                continue
            for field in klass.fields:
                has_error = False
                if field.type in TYPEMAP and field.example is not None:
                    if not isinstance(field.example, TYPEMAP[field.type][1]):
                        has_error = True

                if has_error:
                    errors.append(
                        RuleError(
                            f"Field {field.name} in klass {klass.name} has an example {field.example} that does not match the type {field.type}"
                        )
                    )
        return errors


class FieldDefaultMatchesTypeRule(BaseRule):
    """
    Rule that checks a default is a value of its field's type, on a field
    that can have one: a single str, bool, number, physical quantity (in
    SI) or enum value (by name). A dbu field can't, since its default would
    have to be in database units and every caller gives microns; nor can a
    list, an embedded struct or a reference.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        enums = {k.name: k for k in schema.classes if k.is_enum}
        others = {k.name for k in schema.classes if not k.is_enum}
        for klass in schema.classes:
            for field in klass.fields:
                if field.default is None:
                    continue
                where = f"Field {field.name} in klass {klass.name}"
                if field.is_list or field.type in others:
                    errors.append(RuleError(f"{where}: only a single str, bool, number or enum field can have a default"))
                elif field.type in DBU_TYPES:
                    errors.append(RuleError(f"{where}: a {field.type} field can't have a default (it would be in database units); make it is_optional instead"))
                elif field.type in enums:
                    names = [v.name for v in enums[field.type].fields]
                    if field.default not in names:
                        errors.append(RuleError(f"{where} has a default {field.default!r} that isn't a {field.type} value ({', '.join(names)})"))
                elif field.type in TYPEMAP:
                    expected = TYPEMAP[field.type][1]
                    value_ok = isinstance(field.default, expected) and (expected is bool or not isinstance(field.default, bool))
                    if not value_ok:
                        errors.append(RuleError(f"{where} has a default value {field.default!r} that does not match the type {field.type}"))
        return errors


class EnumValuesRule(BaseRule):
    """
    Rule that checks an enum (is_enum=True) has values: a Field each, whose
    value= is its number, unique and from 0 to 255 (the generated enum is a
    uint8_t).

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            if not klass.is_enum:
                continue
            if not klass.fields:
                errors.append(RuleError(f"Enum {klass.name} has no values: give it a Field for each, in fields="))
            seen = {}
            for field in klass.fields:
                where = f"Value {field.name} of enum {klass.name}"
                if not isinstance(field.value, int) or isinstance(field.value, bool) or not 0 <= field.value <= 255:
                    errors.append(RuleError(f"{where} needs value= a number from 0 to 255, got {field.value!r}"))
                elif field.value in seen:
                    errors.append(RuleError(f"{where} has the same number, {field.value}, as {seen[field.value]}"))
                else:
                    seen[field.value] = field.name
        return errors


class ParentFieldExistsRule(BaseRule):
    """
    Rule that checks if the parent field exists

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            for field in klass.fields:
                if field.parent:
                    parent_klass = next(
                        (k for k in schema.classes if k.name == field.type), None
                    )
                    if parent_klass is None:
                        continue

                    parent_field = next(
                        (f for f in parent_klass.fields if f.name == field.parent), None
                    )

                    if parent_field is None:
                        errors.append(
                            RuleError(
                                f"Field {field.name} in klass {klass.name} has a parent field {field.parent} that does not exist in klass {field.type}"
                            )
                        )

        return errors


class KlassNamesUniqueRule(BaseRule):
    """
    Rule that checks if all class names are unique

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        class_names = [klass.name for klass in schema.classes]
        visited_klass_names = set()
        for klass in schema.classes:
            if (
                klass.name not in visited_klass_names
                and class_names.count(klass.name) > 1
            ):
                errors.append(RuleError(f"Klass {klass.name} is not unique"))
            visited_klass_names.add(klass.name)
        return errors


class KlassNameNotReservedRule(BaseRule):
    """
    Rule that checks no class is named Root: the generated container class
    that owns every pool is `Root`, so a schema class of that name produces
    code that doesn't compile.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        return [
            RuleError(f"Klass {klass.name} is reserved for the generated container class")
            for klass in schema.classes
            if klass.name == "Root"
        ]


class FieldNamesUniqueRule(BaseRule):
    """
    Rule that checks if all field names are unique

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            field_names = [field.name for field in klass.fields]
            visited_field_names = set()
            for field in klass.fields:
                if (
                    field.name not in visited_field_names
                    and field_names.count(field.name) > 1
                ):
                    errors.append(
                        RuleError(
                            f"Field {field.name} in klass {klass.name} is not unique"
                        )
                    )
                visited_field_names.add(field.name)
        return errors


class ChildHasParentRule(BaseRule):
    """
    Rule that checks if the child has a parent

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            for field in klass.fields:
                if field.is_child and not field.is_inverse():
                    child_klass = next(
                        (k for k in schema.classes if k.name == field.type), None
                    )
                    if child_klass is None:
                        continue

                    parent_field = next(
                        (
                            f
                            for f in child_klass.fields
                            if f.parent == field.name and f.type == klass.name
                        ),
                        None,
                    )

                    if parent_field is None:
                        errors.append(
                            RuleError(
                                f"Field {field.name} in klass {klass.name} is a child field but does not have a parent field in klass {field.type}"
                            )
                        )
        return errors


class UniquePerParentRequiresIndexAndSingleParentRule(BaseRule):
    """
    Rule that checks unique_per_parent fields have index=True and that
    their owning Klass has exactly one parent field (the scope a
    per-parent uniqueness check is relative to would otherwise be
    ambiguous - see Field.unique_per_parent's own docstring).

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            for field in klass.fields:
                if not field.unique_per_parent:
                    continue
                if not field.index:
                    errors.append(
                        RuleError(
                            f"Field {field.name} in klass {klass.name} has unique_per_parent=True but index=False"
                        )
                    )
                parent_fields = klass.get_parent_fields()
                if len(parent_fields) != 1:
                    errors.append(
                        RuleError(
                            f"Field {field.name} in klass {klass.name} has unique_per_parent=True but its klass has {len(parent_fields)} parent fields (exactly 1 required)"
                        )
                    )
        return errors


class IndexFieldsRule(BaseRule):
    """
    Rule that checks index=True is on a single, non-optional str field: the
    generated lookup is keyed by it and Tcl names the object with it.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        return [
            RuleError(f"Field {field.name} in klass {klass.name}: index=True needs a single str field that isn't is_optional")
            for klass in schema.classes
            for field in klass.fields
            if field.index and (field.type != "str" or field.is_list or field.is_optional)
        ]


class OwnerFieldsRule(BaseRule):
    """
    Rule that checks owner=True fields (see Field.owner): each is a single,
    non-optional parent field, and its Klass has no other field named
    `owner` (the generated member that stores them).

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            owner_fields = [f for f in klass.fields if f.owner]
            if not owner_fields:
                continue
            if any(f.name == "owner" for f in klass.fields):
                errors.append(RuleError(f"Klass {klass.name} has owner=True fields, so it can't also have a field named owner"))
            for field in owner_fields:
                if not field.parent:
                    errors.append(RuleError(f"Field {field.name} in klass {klass.name} has owner=True but no parent"))
                if field.is_list or field.is_optional:
                    errors.append(RuleError(f"Field {field.name} in klass {klass.name} has owner=True, so it can't be a list or optional"))
        return errors


class PersistentFieldsRule(BaseRule):
    """
    Rule that checks a persistent class stores no field whose type is a
    non-persistent class (Klass.persistent=False): the native file format
    would have nothing to save it as. A child list (is_child) is derived,
    not stored, so a persistent parent may list non-persistent children.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        by_name = {k.name: k for k in schema.classes}
        for klass in schema.classes:
            if not klass.persistent:
                continue
            for field in klass.fields:
                if field.is_child:
                    continue
                target = by_name.get(field.type)
                if target is not None and not target.persistent:
                    errors.append(
                        RuleError(
                            f"Field {field.name} in persistent klass {klass.name} has type {field.type}, which is not persistent"
                        )
                    )
        return errors


class SharedArrayFieldsRule(BaseRule):
    """
    Rule that checks a shared_array=True field is a list of plain numbers
    (float, double, unsigned int, a dbu type or a physical quantity) owned
    by its class: not a child list, parent or reference.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        allowed = ("double",) + SHARED_ARRAY_TYPES + DBU_TYPES + tuple(UNIT_TYPES)
        for klass in schema.classes:
            for field in klass.fields:
                if not field.shared_array:
                    continue
                if not field.is_list or field.is_child or field.has_parent() or field.type not in allowed:
                    errors.append(
                        RuleError(
                            f"Field {field.name} in klass {klass.name}: shared_array needs a list of {', '.join(allowed)}, not a child list, parent or reference"
                        )
                    )
        return errors


class UnitFieldsRule(BaseRule):
    """
    Rule that checks a physical quantity field (time, capacitance, ...),
    a single value or a list, is on a pooled class: only those convert to
    and from the session's user units.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        for klass in schema.classes:
            for field in klass.fields:
                if field.type not in UNIT_TYPES:
                    continue
                if not klass.has_pool:
                    errors.append(RuleError(f"Field {field.name} in klass {klass.name}: a {field.type} field must be on a pooled class, not an embedded one"))
        return errors


# The classes an occurrence names: what a Schematic owns, and Pins.
OCCURRENCE_CLASSES = ("Instance", "Net", "Port", "Pin", "NetBus", "PortBus")


class ReferenceFieldsRule(BaseRule):
    """
    Rule that checks occurrence=True is on a plain reference (or list of
    them) to a netlist class, and unset_elements=True on a list of plain
    references.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        classes = {klass.name: klass for klass in schema.classes}
        for klass in schema.classes:
            for field in klass.fields:
                where = f"Field {field.name} in klass {klass.name}"
                target = classes.get(field.type)
                plain_reference = (
                    target is not None
                    and not target.is_enum
                    and target.has_pool
                    and not field.is_child
                    and not field.has_parent()
                    and not field.create_excluded
                )
                if field.occurrence and (not plain_reference or field.type not in OCCURRENCE_CLASSES):
                    errors.append(RuleError(f"{where}: occurrence=True needs a reference to one of {', '.join(OCCURRENCE_CLASSES)}"))
                if field.unset_elements and not (plain_reference and field.is_list):
                    errors.append(RuleError(f"{where}: unset_elements=True needs a list of references"))
        return errors


class InverseFieldsRule(BaseRule):
    """
    Rule that checks inverse= is on a plain, scalar, non-occurrence
    reference of a pooled class to a pooled class: the list it adds holds
    one entry per referring object.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        classes = {klass.name: klass for klass in schema.classes}
        for klass in schema.classes:
            for field in klass.fields:
                if not field.inverse:
                    continue
                target = classes.get(field.type)
                plain = (
                    klass.has_pool
                    and target is not None
                    and not target.is_enum
                    and target.has_pool
                    and not field.is_child
                    and not field.has_parent()
                    and not field.is_list
                    and not field.occurrence
                )
                if not plain:
                    errors.append(
                        RuleError(f"Field {field.name} in klass {klass.name}: inverse= needs a plain, single, non-occurrence reference between pooled classes")
                    )
        return errors


class UndoableParentsRule(BaseRule):
    """
    Rule that checks a non-undoable class (Klass.undoable=False) has only
    non-undoable parents and children: a cascade or an undo would
    otherwise delete or restore one side without the other.

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        by_name = {k.name: k for k in schema.classes}
        for klass in schema.classes:
            for field in klass.fields:
                if not (field.parent or field.is_child) or field.is_inverse():
                    continue
                other = by_name.get(field.type)
                if other is None or other.undoable == klass.undoable or not other.has_pool:
                    continue
                child, parent = (other, klass) if field.is_child else (klass, other)
                errors.append(
                    RuleError(
                        f"{child.name} (undoable={child.undoable}) can't be a child of {parent.name} "
                        f"(undoable={parent.undoable}): a class and its parents must all be undoable or all not"
                    )
                )
        return errors


class SchemaContainsOneRootKlassRule(BaseRule):
    """
    Rule that checks if the schema contains one root klass

    Attributes:
        name: The name of the rule
        description: The description of the rule
    """

    def validate(self, schema) -> List[RuleError]:
        errors = []
        root_klasses = [klass for klass in schema.classes if not klass.has_parent()]
        if len(root_klasses) != 1:
            root_class_names = [klass.name for klass in root_klasses]
            errors.append(
                RuleError(
                    f"Schema must contain exactly one root klass, {len(root_klasses)} found: {', '.join(root_class_names)}"
                )
            )
        return errors


class SchemaRuleSet(RuleSet):
    """
    Rule set for schema validation

    Attributes:
        rules: The list of rules
    """

    def __init__(self):
        rules = [
            FieldsHaveValidTypeRules(
                "FieldsHaveValidTypeRules",
                "Checks if all fields have a valid type",
            ),
            FieldExampleMatchesTypeRule(
                "FieldExampleMatchesTypeRule",
                "Checks if the example matches the field type",
            ),
            EnumValuesRule(
                "EnumValuesRule",
                "Checks enums have values, each with its own number",
            ),
            ParentFieldExistsRule(
                "ParentFieldExistsRule",
                "Checks if the parent field exists",
            ),
            IndexFieldsRule(
                "IndexFieldsRule",
                "Checks index=True is on a single, non-optional str field",
            ),
            OwnerFieldsRule(
                "OwnerFieldsRule",
                "Checks owner=True fields are single, non-optional parent fields",
            ),
            PersistentFieldsRule(
                "PersistentFieldsRule",
                "Checks persistent klasses store no non-persistent klass",
            ),
            SharedArrayFieldsRule(
                "SharedArrayFieldsRule",
                "Checks shared_array fields are lists of plain numbers",
            ),
            UnitFieldsRule(
                "UnitFieldsRule",
                "Checks physical quantity fields are on pooled klasses",
            ),
            ReferenceFieldsRule(
                "ReferenceFieldsRule",
                "Checks occurrence=True and list references",
            ),
            InverseFieldsRule(
                "InverseFieldsRule",
                "Checks inverse= is on a plain single reference between pooled classes",
            ),
            UndoableParentsRule(
                "UndoableParentsRule",
                "Checks non-undoable klasses have only non-undoable parents and children",
            ),
            FieldDefaultMatchesTypeRule(
                "FieldDefaultMatchesTypeRule",
                "Checks if the default value matches the field type",
            ),
            KlassNamesUniqueRule(
                "KlassNamesUniqueRule",
                "Checks if all klass names are unique",
            ),
            KlassNameNotReservedRule(
                "KlassNameNotReservedRule",
                "Checks no klass is named Root",
            ),
            FieldNamesUniqueRule(
                "FieldNamesUniqueRule",
                "Checks if all field names are unique",
            ),
            ChildHasParentRule(
                "ChildHasParentRule",
                "Checks if the child has a parent",
            ),
            UniquePerParentRequiresIndexAndSingleParentRule(
                "UniquePerParentRequiresIndexAndSingleParentRule",
                "Checks unique_per_parent fields have index=True and exactly one parent field",
            ),
            # Off: value types (Point, Rect, ...) and enums have no parent, so
            # a schema has many parentless classes.
            # SchemaContainsOneRootKlassRule(
            #     "SchemaContainsOneRootKlassRule",
            #     "Checks if the schema contains one root klass",
            # ),
        ]

        super().__init__(rules)


def unsupported_type_errors(klass: Klass) -> List[RuleError]:
    """
    Every field of the pooled `klass` that create_<type>/update_<type> would
    take a value for (one without create_excluded), but whose type they
    can't convert. A TYPEMAP type is still usable in a create_excluded field
    or an embedded struct stored in a list. `klass` must be linked.
    """
    errors = []
    for field in klass.fields:
        if field.create_excluded or field.is_child or field.has_parent():
            continue
        where = f"Field {field.name} in klass {klass.name}"
        if field._type_klass is None:
            supported = LIST_FIELD_TYPES if field.is_list else SINGLE_FIELD_TYPES
            if field.type not in supported:
                kind = "a list" if field.is_list else "a single field"
                hint = f" ({field.type} is only supported in a list)" if field.type in LIST_FIELD_TYPES else ""
                errors.append(RuleError(f"{where}: type {field.type} isn't supported for {kind}{hint}; use one of {', '.join(supported)}, or create_excluded=True to set it only from C++"))
        elif field.is_compound_create_field():
            leaves = field._type_klass.embedded_scalar_leaves()
            types = {leaf.type for _, leaf in leaves}
            if not types or not (types <= set(NUMERIC_LEAF_TYPES) or types == {"bool"}):
                found = ", ".join(f"{name}: {leaf.type}" for name, leaf in leaves) or "no fields"
                errors.append(
                    RuleError(
                        f"{where}: struct {field.type} ({found}) isn't supported for a single field, whose struct must hold only "
                        f"{', '.join(NUMERIC_LEAF_TYPES)}, or only bool; make them separate fields, or set create_excluded=True"
                    )
                )
    return errors


def unreadable_class_errors(schema: Schema) -> List[RuleError]:
    """
    Every field of a Tcl-readable class whose type is a pooled class with
    tcl_readable=False: its properties and commands would name objects that
    have no Tcl token. `schema` must be linked, so inverse lists count.
    """
    return [
        RuleError(f"Klass {field.type} has tcl_readable=False, so {klass.name} can't have it as the type of its field {field.name}")
        for klass in schema.get_pool_classes()
        if klass.is_tcl_readable()
        for field in klass.fields
        if field._type_klass is not None and not field._type_klass.is_enum and field._type_klass.has_pool and not field._type_klass.is_tcl_readable()
    ]


def validate_and_link(schema: Schema) -> List[RuleError]:
    """
    Checks `schema` against every rule and links it. Returns the errors,
    empty if it's ready to generate from; it's only linked if the rules that
    don't need that pass.
    """
    errors = SchemaRuleSet().validate(schema)
    if errors:
        return errors
    schema.link()
    for klass in schema.get_pool_classes():
        errors += unsupported_type_errors(klass)
    return errors + unreadable_class_errors(schema)
