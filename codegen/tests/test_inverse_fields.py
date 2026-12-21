"""inverse= on a plain reference: the list Schema.link() adds to the
referenced class, which owns nothing (no cascade, no scope), isn't
described in files, and is maintained by Root's index ops."""

import unittest

from codegen.descriptor import build_descriptor
from codegen.emitters import edit_ops, root
from codegen.schema import Field, Klass, Schema
from codegen.tcl_scope import _find_down_paths
from codegen.validation import FieldNamesUniqueRule, InverseFieldsRule


def _schema(inverse="pins", **net_field):
    top = Klass(
        name="Top",
        description="Top",
        fields=[
            Field(name="nets", description="Nets", type="Net", is_list=True, is_child=True),
            Field(name="pins", description="Pins", type="Pin", is_list=True, is_child=True),
        ],
    )
    net = Klass(
        name="Net",
        description="Net",
        fields=[
            Field(name="top", description="Top", type="Top", parent="nets"),
            Field(name="name", description="Name", type="str", example="n"),
        ],
    )
    pin = Klass(
        name="Pin",
        description="Pin",
        fields=[
            Field(name="top", description="Top", type="Top", parent="pins"),
            Field(name="net", description="Its net", type="Net", is_optional=True, inverse=inverse, **net_field),
        ],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[top, net, pin])
    schema.link()
    return schema


class TestInverseFields(unittest.TestCase):
    def test_link_adds_the_list_to_the_referenced_class(self):
        schema = _schema()
        net, pin = schema.get_klass("Net"), schema.get_klass("Pin")
        pins = net.fields[-1]
        self.assertEqual((pins.name, pins.type, pins.is_list, pins.is_child), ("pins", "Pin", True, True))
        self.assertTrue(pins.is_inverse())
        self.assertIs(pins._inverse_of, pin.fields[1])
        self.assertIs(pins._child_klass, pin)
        self.assertEqual(pins.description, "Every Pin whose net is this Net")
        # Linking again adds nothing.
        schema.link()
        self.assertEqual([f.name for f in net.fields].count("pins"), 1)

    def test_the_list_is_enumerated_but_owns_nothing(self):
        schema = _schema()
        net = schema.get_klass("Net")
        self.assertEqual([f.name for f in net.tcl_child_list_fields()], ["pins"])
        self.assertEqual(net.owned_child_list_fields(), [])
        self.assertEqual(net.tcl_child_fields(), [])
        self.assertIn("pins", [f.name for f in net.get_filterable_hop_fields()])
        # Deleting a Net doesn't delete its Pins.
        self.assertNotIn("pin", edit_ops.delete_op_body(net).lower().replace("pins", ""))
        # Pins are found from Top through Top.pins only, not through Top.nets and Net.pins.
        for list_only in (True, False):
            paths = _find_down_paths(schema.get_klass("Top"), "Pin", list_only)
            self.assertEqual([[f.name for f in path] for path in paths], [["pins"]])

    def test_files_never_describe_it(self):
        descriptor = build_descriptor(_schema())
        net = next(k for k in descriptor["classes"] if k["name"] == "Net")
        self.assertNotIn("pins", [f["name"] for f in net["fields"]])
        self.assertEqual(build_descriptor(_schema()), build_descriptor(_schema(inverse=None)))

    def test_root_update_moves_the_object_between_lists(self):
        body = root.update_root_body(_schema().get_klass("Pin"))
        self.assertIn("if (net && *net != existing->net)", body)
        self.assertIn("inverse_remove_pin_net_(id, existing->net);", body)
        self.assertIn("inverse_insert_pin_net_(id, existing->net);", body)
        self.assertNotIn("inverse_", root.update_root_body(_schema(inverse=None).get_klass("Pin")))

    def test_rules(self):
        self.assertEqual(InverseFieldsRule("r", "").validate(_schema()), [])
        listed = InverseFieldsRule("r", "").validate(_schema(is_list=True))
        self.assertEqual(len(listed), 1)
        self.assertIn("inverse= needs a plain, single", listed[0].message)
        clash = FieldNamesUniqueRule("r", "").validate(_schema(inverse="name"))
        self.assertTrue(clash)


if __name__ == "__main__":
    unittest.main()
