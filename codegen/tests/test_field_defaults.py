"""Field.default: the struct member's initializer, and what create_<type>
gives an omitted flag, which makes the flag optional."""

import unittest

from codegen.emitters import tcl_procs, tcl_shim
from codegen.schema import Field, Klass, Schema, tcl_help_description
from codegen.validation import FieldDefaultMatchesTypeRule


def _schema(*fields):
    top = Klass(name="Top", description="Top", fields=[Field(name="corners", description="Corners", type="Corner", is_list=True, is_child=True)])
    direction = Klass(
        name="Direction",
        description="Direction",
        is_enum=True,
        fields=[Field(name="INPUT", description="In", type="int", value=0), Field(name="OUTPUT", description="Out", type="int", value=1)],
    )
    corner = Klass(
        name="Corner",
        description="Corner",
        fields=[Field(name="top", description="Top", type="Top", parent="corners"), *fields],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[top, direction, corner])
    schema.link()
    return schema


def _corner():
    return _schema(
        Field(name="enabled", description="On", type="bool", example=False, default=True),
        Field(name="temperature", description="Temperature", type="double", example=125.0, default=25.0),
        Field(name="supply", description="Supply", type="voltage", example=1.1, default=0.9),
        Field(name="paths", description="Paths", type="int", example=5, default=10),
        Field(name="process", description="Process", type="str", example="slow", default="typical"),
        Field(name="direction", description="Direction", type="Direction", example="INPUT", default="OUTPUT"),
        Field(name="derate", description="Derate", type="double", example=1.05, default=1.0, is_optional=True),
        Field(name="signoff", description="Signoff", type="bool", example=True, is_optional=True),
        Field(name="flag", description="Flag", type="bool", example=True),
    ).get_klass("Corner")


class TestFieldDefaults(unittest.TestCase):
    def field(self, name):
        return next(f for f in _corner().fields if f.name == name)

    def test_a_default_makes_the_flag_optional(self):
        for name in ("temperature", "supply", "paths", "process", "direction"):
            self.assertFalse(self.field(name).create_required(), name)
        usage = tcl_procs.create_tcl_usage(_corner())
        self.assertIn("\\[-temperature <double>\\]", usage)
        self.assertIn("\\[-process <str>\\]", usage)

    def test_an_omitted_flag_takes_the_default(self):
        expected = {
            "enabled": "has_enabled ? enabled != 0 : true",
            "temperature": "has_temperature ? temperature : 25.0",
            "supply": "has_supply ? le::from_user_units(supply, le::PropertyValue::Unit::VOLTAGE, user_units) : 0.9",
            "paths": "has_paths ? paths : 10",
            "process": 'process ? process : std::string("typical")',
            "direction": "parsed_direction ? *parsed_direction : le::Direction::OUTPUT",
            "derate": "has_derate ? std::optional<double>(derate) : std::optional<double>(1.0)",
        }
        for name, expr in expected.items():
            self.assertEqual(self.field(name).create_struct_init_expr(), expr, name)

    def test_an_optional_bool_is_left_unset(self):
        signoff = self.field("signoff")
        self.assertTrue(signoff.create_needs_has_flag())
        self.assertEqual(signoff.create_struct_init_expr(), "has_signoff ? std::optional<bool>(signoff != 0) : std::nullopt")
        self.assertIn("[expr {$opts(-signoff) ne {} ? 1 : 0}]", tcl_procs.cmd_tcl_call_args(signoff))

    def test_a_plain_bool_is_false_when_omitted(self):
        flag = self.field("flag")
        self.assertFalse(flag.create_needs_has_flag())
        self.assertEqual(flag.create_struct_init_expr(), "flag != 0")

    def test_the_shim_skips_the_required_check(self):
        body = tcl_shim.create_native_body(_corner())
        self.assertNotIn("process is required", body)
        self.assertNotIn("direction is required", body)

    def test_the_struct_member_is_initialized(self):
        self.assertEqual(self.field("process").default_cpp(), 'std::string("typical")')
        self.assertEqual(self.field("direction").default_cpp(), "le::Direction::OUTPUT")
        self.assertEqual(self.field("temperature").default_cpp(), "25.0")

    def test_help_names_the_default(self):
        self.assertIn("created as 25.0 when left out", tcl_help_description(self.field("temperature")))
        self.assertIn("unit: report_units; created as 0.9 V when left out", tcl_help_description(self.field("supply")))
        self.assertIn('created as "typical" when left out', tcl_help_description(self.field("process")))
        self.assertEqual(tcl_help_description(self.field("signoff")), "Signoff")


class TestDefaultRule(unittest.TestCase):
    def errors(self, field):
        return [e.message for e in FieldDefaultMatchesTypeRule("r", "").validate(_schema(field))]

    def test_good_defaults_pass(self):
        self.assertEqual([e.message for e in FieldDefaultMatchesTypeRule("r", "").validate(_corner()._schema)], [])

    def test_a_bad_default_is_refused(self):
        self.assertIn("does not match the type double", self.errors(Field(name="t", description="T", type="double", example=1.0, default="hot"))[0])
        self.assertTrue(self.errors(Field(name="n", description="N", type="int", example=1, default=True)))
        self.assertIn("isn't a Direction value", self.errors(Field(name="d", description="D", type="Direction", example="INPUT", default="SIDEWAYS"))[0])
        self.assertIn("database units", self.errors(Field(name="w", description="W", type="dbu", example=10, default=5))[0])
        self.assertIn("only a single", self.errors(Field(name="l", description="L", type="int", is_list=True, example=1, default=1))[0])


if __name__ == "__main__":
    unittest.main()
