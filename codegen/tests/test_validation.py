import copy
import logging
import tempfile
import unittest

from codegen import generator, tcl_generator, validation
from codegen.schema import LIST_FIELD_TYPES, SINGLE_FIELD_TYPES, TYPEMAP, UNIT_TYPES, Field, Klass, Schema


class TestValidation(unittest.TestCase):
    def test_failures(self):
        schema = generator.schema_loader("tests/schemas/validation_failures.py")
        errors = [error.message for error in validation.SchemaRuleSet().validate(schema)]
        self.assertEqual(
            sorted(errors),
            sorted(
                [
                    "Field incorrect_primitive in klass Top has an invalid type string",
                    "Field incorrect_class in klass Top has an invalid type InvalidClass",
                    "Field root in klass BadChild has an invalid type Rootz",
                    "Field incorrect_example in klass Top has an example 1 that does not match the type str",
                    "Field root2 in klass BadChild has a parent field childrenz that does not exist in klass Top",
                    "Field incorrect_default in klass Top has a default value 1 that does not match the type str",
                    "Klass BadChild is not unique",
                    "Field name in klass BadChild is not unique",
                    "Klass Root is reserved for the generated container class",
                    "Field incorrect_parent in klass Top is a child field but does not have a parent field in klass NoParent",
                ]
            ),
        )

    def test_examples_are_valid(self):
        from examples import eda, solar_system

        for schema in (eda.schema, solar_system.schema):
            self.assertEqual([e.message for e in validation.SchemaRuleSet().validate(schema)], [], schema.name)


_EXAMPLES = {str: "a", int: 3, float: 1.5, bool: True}


def _example(type_name):
    return _EXAMPLES[TYPEMAP[type_name][1]]


def _schema(*fields, others=(), **options):
    """A schema of a Thing with `fields` in a Top, and the classes `others`."""
    top = Klass(name="Top", description="The top", fields=[
        Field(name="name", description="Name", type="str", example="a", index=True),
        Field(name="things", description="Things", type="Thing", is_list=True, is_child=True),
    ])
    parent = Field(name="top", description="Its top", type="Top", parent="things")
    thing = Klass(name="Thing", description="A thing", fields=[parent, *fields], **options)
    return Schema(name="t", description="", namespace="t", version="1.0.0", classes=[top, thing, *others])


def _struct(*fields, name="Part"):
    return Klass(name=name, description="A struct", has_pool=False, fields=list(fields))


def _enum(*values):
    return Klass(name="Kind", description="An enum", is_enum=True, has_pool=False,
                 fields=[Field(name=name, description=name, type="int", value=value) for name, value in values])


class TestUnsupportedTypes(unittest.TestCase):
    """A type codegen can't generate create/update code for is an error naming
    the field, from both targets, never a Python exception or a missing flag."""

    def errors(self, schema):
        """What each target logs, which must be the same."""
        logged = []
        for target in (generator, tcl_generator):
            with tempfile.TemporaryDirectory() as out, self.assertLogs("test", level="INFO") as logs:
                code = target.generate(copy.deepcopy(schema), out, logging.getLogger("test"))
            errors = [r.getMessage() for r in logs.records if r.levelno == logging.ERROR]
            self.assertEqual(code, 1 if errors else 0)
            logged.append(errors)
        self.assertEqual(*logged)
        return logged[0]

    def assertRefused(self, schema, *parts):
        errors = self.errors(schema)
        self.assertEqual(len(errors), 1, errors)
        for part in parts:
            self.assertIn(part, errors[0])

    def test_every_type_generates_or_is_refused(self):
        for is_list, supported in ((False, SINGLE_FIELD_TYPES), (True, LIST_FIELD_TYPES)):
            fields = {t: Field(name="v", description="v", type=t, example=_example(t), is_list=is_list) for t in TYPEMAP}
            # Every supported type at once, then each other on its own.
            together = [copy.copy(fields[t]) for t in supported]
            for n, f in enumerate(together):
                f.name = f"v{n}"
            self.assertEqual(self.errors(_schema(*together)), [])
            for type_name in set(TYPEMAP) - set(supported):
                with self.subTest(type=type_name, is_list=is_list):
                    self.assertRefused(_schema(fields[type_name]), f"Field v in klass Thing: type {type_name} isn't supported")

    def test_the_message_says_when_a_list_would_do(self):
        single = Field(name="v", description="v", type="float", example=1.5)
        self.assertRefused(_schema(single), "for a single field (float is only supported in a list); use one of str, ")
        self.assertNotIn("only supported", self.errors(_schema(Field(name="v", description="v", type="long", example=1)))[0])

    def test_a_class_without_tcl_commands_is_checked_too(self):
        # Root::update_<type> is generated for it all the same.
        hidden = Klass(name="Hidden", description="Hidden", tcl_readable=False, fields=[Field(name="v", description="v", type="long")])
        self.assertRefused(_schema(others=[hidden]), "Field v in klass Hidden: type long")

    def test_a_readable_class_cant_name_an_unreadable_one(self):
        self.assertRefused(_schema(tcl_readable=False), "Klass Thing has tcl_readable=False, so Top can't have it as the type of its field things")
        hidden = Klass(name="Hidden", description="Hidden", tcl_readable=False, fields=[Field(name="v", description="v", type="int")])
        reference = Field(name="hidden", description="A reference", type="Hidden")
        self.assertRefused(_schema(reference, others=[hidden]), "so Thing can't have it as the type of its field hidden")
        self.assertEqual(self.errors(_schema(others=[hidden])), [])

    def test_create_excluded_allows_any_type(self):
        fields = [Field(name=f"v{n}", description="v", type=t, create_excluded=True) for n, t in enumerate(TYPEMAP)]
        self.assertEqual(self.errors(_schema(*fields)), [])

    def test_char_pointer_types_are_unknown(self):
        self.assertRefused(_schema(Field(name="v", description="v", type="char*", example="a")), "invalid type char*")

    def test_struct_leaves(self):
        def part(*types, **options):
            leaves = [Field(name=f"f{n}", description="f", type=t, example=_example(t)) for n, t in enumerate(types)]
            return _schema(Field(name="part", description="p", type="Part", example={}, **options), others=[_struct(*leaves)])

        self.assertEqual(self.errors(part("int", "double", "dbu", "dbu2")), [])
        self.assertEqual(self.errors(part("bool", "bool")), [])
        self.assertRefused(part("int", "bool"), "Field part in klass Thing: struct Part (f0: int, f1: bool) isn't supported")
        self.assertRefused(part("dbu32"), "(f0: dbu32)")
        self.assertRefused(part("str", is_optional=True), "(f0: str)")
        self.assertRefused(part(), "(no fields)")
        self.assertEqual(self.errors(part("int", "bool", create_excluded=True)), [])
        for type_name in set(TYPEMAP) - set(UNIT_TYPES):
            self.assertEqual(self.errors(part(type_name, is_list=True)), [], type_name)

    def test_only_numeric_records_with_points_get_a_list_flag(self):
        """What a list of structs with a point list may hold beside it, each value crossing the Tcl shim as a double."""
        for type_name, flag in (("int", True), ("bool", True), ("dbu", True), ("str", False), ("Kind", False), ("dbu32", False), ("long", False), ("Point", False)):
            point = _struct(Field(name="x", description="x", type="dbu", example=1000), name="Point")
            polygon = _struct(Field(name="points", description="p", type="Point", is_list=True), name="Polygon")
            example = {"Kind": "B", "Point": {"x": 1000}}.get(type_name) or _example(type_name)
            value = Field(name="value", description="v", type=type_name, example=example)
            part = _struct(Field(name="polygon", description="p", type="Polygon"), value)
            schema = _schema(Field(name="parts", description="p", type="Part", is_list=True, example={"polygon": {"points": [{}]}}),
                             others=[point, polygon, part, _enum(("A", 0), ("B", 1))])
            self.assertEqual(self.errors(schema), [], type_name)
            self.assertEqual(validation.validate_and_link(schema), [])
            self.assertEqual(schema.get_field("Thing", "parts").is_create_field(), flag, type_name)

    def test_a_single_dbu32_can_be_left_out(self):
        for options in ({}, {"is_optional": True}):
            schema = _schema(Field(name="v", description="v", type="dbu32", example=1000, **options))
            self.assertEqual(validation.validate_and_link(schema), [])
            field = schema.get_field("Thing", "v")
            self.assertTrue(field.create_needs_has_flag("update"))
            self.assertEqual(field.create_needs_has_flag("create"), "is_optional" in options)

    def test_a_nested_structs_leaves_are_checked(self):
        inner = _struct(Field(name="v", description="v", type="float", example=1.5), name="Inner")
        outer = _struct(Field(name="inner", description="i", type="Inner"))
        self.assertRefused(_schema(Field(name="part", description="p", type="Part", example={}), others=[inner, outer]), "(inner_v: float)")


class TestIndex(unittest.TestCase):
    def errors(self, **options):
        field = Field(**{"name": "v", "description": "v", "type": "str", "example": "a", "index": True, **options})
        kind = _enum(("A", 0), ("B", 1))
        return [e.message for e in validation.validate_and_link(_schema(field, others=[kind]))]

    def test_only_a_single_required_str(self):
        self.assertEqual(self.errors(), [])
        self.assertEqual(self.errors(unique_per_parent=True), [])
        refused = ["Field v in klass Thing: index=True needs a single str field that isn't is_optional"]
        self.assertEqual(self.errors(type="Kind", example="B"), refused)
        self.assertEqual(self.errors(type="int", example=1), refused)
        self.assertEqual(self.errors(is_list=True), refused)
        self.assertEqual(self.errors(is_optional=True), refused)


class TestEnums(unittest.TestCase):
    def errors(self, *values):
        kind = Field(name="kind", description="Its kind", type="Kind", example="B")
        return [e.message for e in validation.validate_and_link(_schema(kind, others=[_enum(*values)]))]

    def test_valid(self):
        self.assertEqual(self.errors(("A", 0), ("B", 255)), [])

    def test_no_values(self):
        self.assertEqual(self.errors(), ["Enum Kind has no values: give it a Field for each, in fields="])

    def test_a_value_needs_a_number_in_range(self):
        for value in (None, -1, 256, True, "1"):
            self.assertEqual(self.errors(("A", 0), ("B", value)), [f"Value B of enum Kind needs value= a number from 0 to 255, got {value!r}"])

    def test_two_values_with_one_number(self):
        self.assertEqual(self.errors(("A", 1), ("B", 1)), ["Value B of enum Kind has the same number, 1, as A"])


if __name__ == "__main__":
    unittest.main()
