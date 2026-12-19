"""update_<type> -<field> {} unsets a single optional field: a clear_<field>
member of <Klass>Changes, a trailing Root::update_<klass> parameter, and
a has-flag of 2 from the Tcl proc."""

import unittest

from codegen.emitters import edit_ops, root, tcl_procs, tcl_shim
from codegen.schema import Field, Klass, Schema


def _schema():
    direction = Klass(
        name="Direction",
        description="Direction",
        is_enum=True,
        fields=[Field(name="INPUT", description="In", type="int", value=0), Field(name="OUTPUT", description="Out", type="int", value=1)],
    )
    owner = Klass(
        name="Owner",
        description="Owner",
        fields=[Field(name="name", description="Name", type="str", example="o", index=True)],
    )
    item = Klass(
        name="Item",
        description="Item",
        fields=[
            Field(name="owner", description="Owner", type="Owner", parent="items"),
            Field(name="name", description="Name", type="str", example="i", index=True),
            Field(name="load", description="Load", type="capacitance", example=1e-15, is_optional=True),
            Field(name="flag", description="Flag", type="bool", example=True, is_optional=True),
            Field(name="direction", description="Direction", type="Direction", example="INPUT", is_optional=True),
            Field(name="note", description="Note", type="str", example="n", is_optional=True),
            Field(name="peer", description="Peer", type="Owner", is_optional=True),
            Field(name="loads", description="Loads", type="double", example=1.0, is_list=True),
            Field(name="plain", description="Plain", type="int", example=1),
        ],
    )
    owner.fields.append(Field(name="items", description="Items", type="Item", is_list=True, is_child=True, parent="owner"))
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[direction, owner, item])
    schema.link()
    return schema


class TestClearOptionalFields(unittest.TestCase):
    def setUp(self):
        self.item = _schema().get_klass("Item")

    def test_which_fields_are_clearable(self):
        self.assertEqual([f.name for f in self.item.update_clearable_fields()], ["load", "flag", "direction", "note"])

    def test_root_takes_trailing_clear_flags(self):
        params = self.item.update_root_params()
        self.assertTrue(params.endswith("bool clear_load = false, bool clear_flag = false, bool clear_direction = false, bool clear_note = false"))
        body = root.update_root_body(self.item)
        self.assertIn("if (clear_load) existing->load.reset();", body)
        self.assertIn("else if (load) existing->load = std::move(*load);", body)
        self.assertIn("if (plain) existing->plain = std::move(*plain);", body)

    def test_the_edit_op_refuses_set_and_clear_together(self):
        body = edit_ops.update_op_body(self.item)
        self.assertIn("if (changes.clear_note && changes.note)", body)
        self.assertIn("changes.clear_note)", body)

    def test_the_shim_clears_on_a_has_flag_of_2(self):
        body = tcl_shim.update_native_body(self.item)
        self.assertIn("changes.clear_direction = has_direction == 2;", body)
        self.assertIn("changes.load = has_load == 1 ?", body)
        self.assertIn("changes.clear_note = has_note == 2;", body)

    def test_a_clearable_str_and_enum_take_a_has_flag_in_update_only(self):
        for name in ("note", "direction"):
            field = next(f for f in self.item.fields if f.name == name)
            self.assertTrue(field.create_needs_has_flag("update"))
            self.assertFalse(field.create_needs_has_flag("create"))

    def test_the_proc_passes_2_for_an_empty_value(self):
        args = tcl_procs.update_tcl_call_args(self.item)
        self.assertIn("[expr {$opts(-load) ne {} ? 1 : ([_flag_given $args -load] ? 2 : 0)}]", args)
        # A str or enum passes its value as given, after the has-flag.
        self.assertIn("[expr {$opts(-note) ne {} ? 1 : ([_flag_given $args -note] ? 2 : 0)}] $opts(-note)", args)


if __name__ == "__main__":
    unittest.main()
