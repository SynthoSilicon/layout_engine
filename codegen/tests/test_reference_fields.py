"""Plain reference fields that keep an occurrence (occurrence=True) or hold a
list (is_list=True): their C++ type at every layer, Tcl resolution, -of
axes, filter hops, the rule that limits them and how files describe them."""

import unittest

from codegen.descriptor import build_descriptor
from codegen.emitters import edit_ops, tcl_procs
from codegen.schema import Field, Klass, Schema
from codegen.tcl_scope import compute_search_scope, render_of_check_cpp_query
from codegen.validation import ReferenceFieldsRule


def _schema(persistent=False, occurrence_type="Net"):
    top = Klass(
        name="Top",
        description="Top",
        fields=[
            Field(name="nets", description="Nets", type="Net", is_list=True, is_child=True),
            Field(name="probes", description="Probes", type="Probe", is_list=True, is_child=True),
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
    probe = Klass(
        name="Probe",
        description="Probe",
        persistent=persistent,
        fields=[
            Field(name="top", description="Top", type="Top", parent="probes"),
            Field(name="net", description="One net", type=occurrence_type, occurrence=True, is_optional=True),
            Field(name="nets", description="Some nets", type="Net", is_list=True),
            Field(name="placed", description="Placed nets", type="Net", is_list=True, occurrence=True),
        ],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[top, net, probe])
    schema.link()
    return schema


class TestReferenceFields(unittest.TestCase):
    def test_each_kind_has_its_value_type(self):
        _, net, nets, placed = _schema().classes[2].fields
        self.assertEqual(net.ref_value_type(), "le::OccurrenceOf<le::NetId>")
        self.assertEqual(nets.ref_value_type(), "std::vector<le::NetId>")
        self.assertEqual(placed.ref_value_type(qualified=False), "std::vector<OccurrenceOf<NetId>>")
        self.assertEqual(placed.get_cpp_type(), "std::vector<OccurrenceOf<NetId>>")
        self.assertTrue(all(f.is_plain_reference_field() for f in (net, nets, placed)))
        self.assertFalse(nets.create_required())

    def test_tcl_resolves_each_token(self):
        probe = _schema().classes[2]
        _, net, nets, placed = probe.fields
        self.assertEqual(net.ref_resolve_expr("lk", "net_id"), "resolve_occurrence<le::NetId>(lk, net_id, resolve_net_id)")
        self.assertEqual(nets.ref_resolve_expr("lk", "nets_id"), "resolve_list<le::NetId>(lk, nets_id, resolve_net_id)")
        self.assertEqual(placed.ref_resolve_expr("lk", "p"), "resolve_occurrence_list<le::NetId>(lk, p, resolve_net_id)")
        self.assertIn("const std::vector<std::string> &nets_id", probe.create_shim_params())
        self.assertIn("&STRING_LIST { const std::vector<std::string> &placed_id }", probe.list_compound_swig_applies())
        self.assertIn("foreach token $opts(-nets)", tcl_procs.tcl_reference_token_checks(probe, "create_probe"))
        self.assertIn("-nets <token...>", tcl_procs.create_tcl_usage(probe))

    def test_edits_check_every_element(self):
        body = edit_ops.create_op_body(_schema().classes[2])
        self.assertIn("le::edit::reference_set(data.placed) && !le::edit::reference_exists(root, data.placed,", body)

    def test_an_element_may_be_unset(self):
        probe = _schema().classes[2]
        nets = probe.fields[2]
        self.assertNotIn("ref.valid()", edit_ops.create_op_body(probe))
        nets.unset_elements = True
        allowed = "reference_exists(root, %snets, [&](le::NetId ref) { return !ref.valid() || root.get_net(ref) != nullptr; })"
        self.assertIn(allowed % "data.", edit_ops.create_op_body(probe))
        self.assertIn(allowed % "*changes.", edit_ops.update_op_body(probe))
        checks = tcl_procs.tcl_reference_token_checks(probe, "create_probe")
        self.assertIn("if {$token ne {} && ![net_token_resolves $token]}", checks)
        self.assertEqual(checks.count("$token ne {}"), 1)  # not -placed's

    def test_a_list_or_occurrence_reference_is_an_of_axis(self):
        schema = _schema()
        scope = compute_search_scope(schema.classes[2], [])
        axes = [(op.parent_field.name, op.reference) for op in scope.of_params]
        self.assertEqual(axes, [("top", False), ("net", True), ("nets", True), ("placed", True)])
        self.assertIn("le::edit::references(item_data->placed, of_id, query.occurrence)", render_of_check_cpp_query(scope))

    def test_rule(self):
        self.assertEqual(ReferenceFieldsRule("r", "").validate(_schema()), [])
        self.assertEqual(ReferenceFieldsRule("r", "").validate(_schema(persistent=True)), [])
        errors = [e.message for e in ReferenceFieldsRule("r", "").validate(_schema(occurrence_type="Top"))]
        self.assertTrue(any("occurrence=True needs a reference" in e for e in errors), errors)
        schema = _schema()
        schema.classes[2].fields[2].unset_elements = True
        self.assertEqual(ReferenceFieldsRule("r", "").validate(schema), [])
        schema.classes[2].fields[1].unset_elements = True
        errors = [e.message for e in ReferenceFieldsRule("r", "").validate(schema)]
        self.assertEqual(errors, ["Field net in klass Probe: unset_elements=True needs a list of references"])

    def test_a_saved_class_describes_each_kind(self):
        probe = next(k for k in build_descriptor(_schema(persistent=True))["classes"] if k["name"] == "Probe")
        kinds = {f["name"]: (f["kind"], f["type"], f.get("list", False)) for f in probe["fields"]}
        self.assertEqual(kinds["net"], ("occurrence", "Net", False))
        self.assertEqual(kinds["nets"], ("ref", "Net", True))
        self.assertEqual(kinds["placed"], ("occurrence", "Net", True))


if __name__ == "__main__":
    unittest.main()
