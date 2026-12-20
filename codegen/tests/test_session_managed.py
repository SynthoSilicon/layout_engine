"""Session-managed classes and edit control: Klass.undoable, tcl_create/
tcl_update/tcl_delete, delete_check, extension checks, Field.read_only and
create_<type>_batch."""

import logging
import tempfile
import unittest
from pathlib import Path

from codegen import edit_op_tests, tcl_generator
from codegen.emitters import edit_ops, tcl_procs
from codegen.schema import Field, Klass, Schema
from codegen.validation import UndoableParentsRule


def _schema(run_undoable=False, result_undoable=False):
    run = Klass(
        name="Run",
        description="Run",
        undoable=run_undoable,
        tcl_update=False,
        delete_check="check_run_delete",
        fields=[
            Field(name="name", description="Name", type="str", example="r", index=True),
            Field(name="results", description="Results", type="Result", is_list=True, is_child=True),
        ],
    )
    result = Klass(
        name="Result",
        description="Result",
        undoable=result_undoable,
        tcl_create=False,
        tcl_delete=False,
        fields=[
            Field(name="run", description="Run", type="Run", parent="results"),
            Field(name="slack", description="Slack", type="double", example=0.5, read_only=True),
            Field(name="note", description="Note", type="str", example="n"),
        ],
    )
    result.extension = "ext"
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[run, result])
    schema.link()
    return schema


class TestSessionManaged(unittest.TestCase):
    def test_a_non_undoable_class_records_nothing(self):
        schema = _schema()
        run, result = schema.classes
        self.assertNotIn("record_create", edit_ops.create_op_body(run))
        self.assertNotIn("record_update", edit_ops.update_op_body(run))
        self.assertIn("le::editing::Transaction *txn = nullptr;", edit_ops.delete_op_body(run))

    def test_an_undoable_class_records_unless_batched(self):
        schema = _schema(run_undoable=True, result_undoable=True)
        run = schema.classes[0]
        self.assertIn("txn && record)", edit_ops.create_op_body(run))
        self.assertIn("record_update", edit_ops.update_op_body(run))
        self.assertIn("handle.command_history.current();", edit_ops.delete_op_body(run))

    def test_undoable_and_not_cant_be_parent_and_child(self):
        self.assertEqual(UndoableParentsRule("r", "").validate(_schema()), [])
        errors = UndoableParentsRule("r", "").validate(_schema(run_undoable=True))
        self.assertTrue(any("Result (undoable=False) can't be a child of Run (undoable=True)" in e.message for e in errors), errors)

    def test_delete_check_and_extension_checks(self):
        schema = _schema()
        run, result = schema.classes
        self.assertIn("check_run_delete(handle.root, run_id)", edit_ops.delete_op_body(run))
        self.assertIn("check_run_delete(handle.root, run_id)", edit_ops.delete_batch_op_body(run))
        self.assertNotIn("create_checks", edit_ops.create_op_body(run), "a core class has no registered checks")
        self.assertIn("le::edit::create_checks<le::ResultData>()", edit_ops.create_op_body(result))
        self.assertIn("le::edit::update_checks<le::ResultData, le::ResultChanges>()", edit_ops.update_op_body(result))
        self.assertIn("le::edit::delete_checks<le::ResultId>()", edit_ops.delete_op_body(result))

    def test_read_only_field_has_no_update_flag(self):
        result = _schema().classes[1]
        self.assertNotIn("-slack", tcl_procs.update_tcl_flag_defaults(result))
        self.assertIn("-note", tcl_procs.update_tcl_flag_defaults(result))
        self.assertEqual(tcl_procs.update_tcl_read_only_flags(result), ["slack"])
        self.assertNotIn("-slack", tcl_procs.update_tcl_usage(result))
        self.assertNotIn("-slack", tcl_procs.update_tcl_help_options(result))

    def test_tcl_switches_leave_out_commands(self):
        schema = _schema()
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(tcl_generator.generate(schema, out, logging.getLogger("test")), 0)
            procs = (Path(out) / "tcl" / "le_tcl_procs_generated.tcl").read_text()
            defs = "".join(p.read_text() for p in sorted((Path(out) / "api").glob("edit_ops_[0-9]*.cpp")))
        self.assertIn("proc create_run ", procs)
        self.assertNotIn("proc update_run ", procs)
        self.assertIn("proc delete_run ", procs)
        self.assertNotIn("proc create_result ", procs)
        self.assertIn("proc update_result ", procs)
        self.assertIn("set opts(-slack) {}", procs)
        self.assertNotIn("proc delete_result ", procs)
        self.assertIn("create_run_batch(LeHandle &handle, std::vector<RunData> items)", defs)
        self.assertIn("ChangeKlass::Run, items.size(), false,", defs)

    def test_generated_tests_expect_no_undo(self):
        schema = _schema()
        source = edit_op_tests.generate_test_source(schema.classes)
        self.assertIn("Run_CreateDeleteNotUndoable", source)
        self.assertIn("Run_BatchCreate", source)
        self.assertNotIn("Run_CreateDeleteUndoRedo", source)


if __name__ == "__main__":
    unittest.main()
