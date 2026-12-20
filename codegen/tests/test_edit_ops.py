import copy
import logging
import re
import tempfile
import unittest
from pathlib import Path

from codegen import tcl_generator
from examples import eda


class TestEditOps(unittest.TestCase):
    """The C API's create/update/delete are shims over le::edit's ops, which
    WriteView exposes to extensions."""

    def setUp(self):
        # generate() links the schema in place; keep the shared example pristine.
        self.schema = copy.deepcopy(eda.schema)
        self.out = tempfile.TemporaryDirectory()
        self.assertEqual(tcl_generator.generate(self.schema, self.out.name, logging.getLogger("test")), 0)
        self.readable = [k for k in self.schema.classes if not k.is_enum and k.has_pool and k.is_tcl_readable()]

    def tearDown(self):
        self.out.cleanup()

    def read(self, name):
        return (Path(self.out.name) / "api" / name).read_text()

    def read_edit_ops(self):
        """Every edit_ops_<n>.cpp, the generated le::edit ops."""
        return "".join(p.read_text() for p in sorted((Path(self.out.name) / "api").glob("edit_ops_[0-9]*.cpp")))

    def test_changes_hold_exactly_what_update_can_change(self):
        text = self.read("edit_types.hpp")
        for klass in self.readable:
            body = re.search(rf"struct {klass.name}Changes\n    {{\n(.*?)    }};", text, re.S)
            self.assertIsNotNone(body, klass.name)
            members = re.findall(r"std::optional<.*> (\w+);", body.group(1))
            parents = klass.get_parent_fields()
            expected = ([parents[0].name] if len(parents) == 1 else [])
            expected += [f.name for f in klass.get_reference_create_fields()]
            expected += [f.name for f in klass.get_create_fields()]
            self.assertEqual(members, expected, klass.name)

    def test_ops_record_undo(self):
        ops = self.read_edit_ops()
        for klass in self.readable:
            snake = klass.to_snake_case()
            self.assertIn(f"std::expected<{klass.name}Id, std::string> create_{snake}(LeHandle &handle, {klass.name}Data data)", ops)
        self.assertGreaterEqual(ops.count("txn->record_create(created);"), len(self.readable))

    def test_write_view_has_each_op(self):
        decls = self.read("view_edit_decls.inc")
        defs = self.read("view_edit_defs.inc")
        for klass in self.readable:
            snake = klass.to_snake_case()
            for op in ("create", "update", "delete"):
                self.assertIn(f" {op}_{snake}(", decls)
                self.assertIn(f"WriteView::{op}_{snake}(", defs)
        for klass in self.schema.classes:
            if klass.has_current_access:
                self.assertIn(f"WriteView::set_current_{klass.to_snake_case()}({klass.name}Id id)", defs)

    def test_delete_cascades_deepest_first(self):
        # eda: Design -> Module (list) -> Instance (list).
        ops = self.read_edit_ops()
        body = re.search(r"delete_design\(LeHandle &handle, DesignId id\)\n\{\n(.*?)\n\}", ops, re.S).group(1)

        def in_order(*needles):
            positions = [body.find(n) for n in needles]
            self.assertNotIn(-1, positions, needles)
            self.assertEqual(positions, sorted(positions), needles)

        # Collected before anything is deleted, then deleted deepest first
        # and newest first within a level (each child is then its parent's
        # last); undo replays in reverse, restoring parents before children.
        in_order(
            "casc0_modules_ids",
            "casc1_instances_ids.push_back(child_id);",
            "for (auto child = casc1_instances_ids.rbegin(); child != casc1_instances_ids.rend(); ++child)",
            "for (auto child = casc0_modules_ids.rbegin(); child != casc0_modules_ids.rend(); ++child)",
            "le::editing::delete_object(handle.root, txn, design_id);",
        )
        self.assertNotIn("delete_instance(", body)

if __name__ == "__main__":
    unittest.main()
