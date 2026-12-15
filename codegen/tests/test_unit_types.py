"""Physical quantity field types (time, capacitance, ...): stored as SI
doubles, tagged for display and -filter, converted from the session's user
units on the way in from Tcl."""

import unittest

from codegen.emitters import tcl_shim
from codegen.schema import TYPEMAP, UNIT_TYPES, Field, Klass, Schema, tcl_help_description
from codegen.validation import UnitFieldsRule


def _schema(delay_list=False):
    top = Klass(name="Top", description="Top", fields=[Field(name="arcs", description="Arcs", type="Arc", is_list=True, is_child=True)])
    arc = Klass(
        name="Arc",
        description="Arc",
        fields=[
            Field(name="top", description="Top", type="Top", parent="arcs"),
            Field(name="delay", description="The delay", type="time", example=1e-9, is_list=delay_list),
            Field(name="load", description="The load", type="capacitance", example=1e-15, is_optional=True),
        ],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[top, arc])
    schema.link()
    return schema


class TestUnitTypes(unittest.TestCase):
    def test_every_unit_type_is_a_double(self):
        for name in UNIT_TYPES:
            self.assertEqual(TYPEMAP[name][0], "double")

    def test_properties_carry_the_unit(self):
        delay = _schema().classes[1].fields[1]
        self.assertIn("PropertyValue::Unit::TIME", delay.wrap_with_to_property("data.delay", "le"))
        self.assertIn("PropertyValue::Unit::TIME", delay.wrap_with_to_display_property("data.delay", "le"))

    def test_tcl_values_convert_from_user_units(self):
        arc = _schema().classes[1]
        self.assertEqual(arc.fields[1].create_c_type(), "double")
        self.assertEqual(arc.fields[1].cmd_value_expr(), "le::from_user_units(delay, le::PropertyValue::Unit::TIME, user_units)")
        self.assertIn("has_load ? std::optional<double>(le::from_user_units(load, le::PropertyValue::Unit::CAPACITANCE", arc.fields[2].create_struct_init_expr())
        self.assertIn("const le::UserUnits user_units = view.user_units();", tcl_shim.create_native_body(arc))
        self.assertIn("const le::UserUnits user_units = view.user_units();", tcl_shim.update_native_body(arc))
        self.assertIn("session's time unit", tcl_help_description(arc.fields[1]))

    def test_a_unit_field_is_a_single_value_on_a_pooled_class(self):
        self.assertEqual(UnitFieldsRule("r", "").validate(_schema()), [])
        errors = UnitFieldsRule("r", "").validate(_schema(delay_list=True))
        self.assertTrue(any("can't be a list" in e.message for e in errors), errors)


if __name__ == "__main__":
    unittest.main()
