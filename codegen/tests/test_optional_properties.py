"""An unset optional field has no property value (PropertyValue::make_none),
not its type's zero, and is an empty element in to_property_string()."""

import unittest

from codegen.schema import Field, Klass, Schema


def _klass():
    direction = Klass(
        name="Direction",
        description="Direction",
        is_enum=True,
        fields=[Field(name="INPUT", description="In", type="int", value=0), Field(name="OUTPUT", description="Out", type="int", value=1)],
    )
    item = Klass(
        name="Item",
        description="Item",
        fields=[
            Field(name="load", description="Load", type="capacitance", example=1e-15, is_optional=True),
            Field(name="count", description="Count", type="int", example=1, is_optional=True),
            Field(name="flag", description="Flag", type="bool", example=True, is_optional=True),
            Field(name="direction", description="Direction", type="Direction", example="INPUT", is_optional=True),
            Field(name="width", description="Width", type="dbu", example=10, is_optional=True),
            Field(name="plain", description="Plain", type="int", example=1),
        ],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[direction, item])
    schema.link()
    return schema.get_klass("Item")


class TestOptionalProperties(unittest.TestCase):
    def field(self, name):
        return next(f for f in _klass().fields if f.name == name)

    def test_an_unset_field_has_no_value(self):
        self.assertEqual(
            self.field("load").wrap_with_to_property("value.load", "le"),
            '(value.load.has_value() ? le::PropertyValue::make_double("load", (*value.load), le::PropertyValue::Unit::CAPACITANCE) : le::PropertyValue::make_none("load"))',
        )
        self.assertEqual(
            self.field("flag").wrap_with_to_display_property("value.flag", "le"),
            '(value.flag.has_value() ? le::PropertyValue::make_int("flag", static_cast<int64_t>((*value.flag))) : le::PropertyValue::make_none("flag"))',
        )
        self.assertEqual(
            self.field("direction").wrap_with_to_display_property("value.direction", "le"),
            '(value.direction.has_value() ? le::PropertyValue::make_string("direction", le::to_string((*value.direction))) : le::PropertyValue::make_none("direction"))',
        )
        self.assertIn('make_none("width")', self.field("width").wrap_with_to_display_property("value.width", "le"))

    def test_an_unset_field_is_an_empty_element(self):
        self.assertEqual(
            self.field("count").wrap_with_to_property_string("value.count", "le"),
            '(value.count.has_value() ? std::to_string((*value.count)) : std::string("{}"))',
        )

    def test_a_required_field_is_unchanged(self):
        plain = self.field("plain")
        self.assertEqual(plain.wrap_with_to_property("value.plain", "le"), 'le::PropertyValue::make_int("plain", static_cast<int64_t>(value.plain))')
        self.assertNotIn("make_none", plain.wrap_with_to_display_property("value.plain", "le"))


if __name__ == "__main__":
    unittest.main()
