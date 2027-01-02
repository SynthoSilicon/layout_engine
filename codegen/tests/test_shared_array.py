"""Field(shared_array=True): a list of plain numbers stored as an immutable,
reference-counted SharedArray."""

import logging
import tempfile
import unittest
from pathlib import Path

from codegen.generator import generate
from codegen.schema import Field, Klass, Schema
from codegen.validation import SharedArrayFieldsRule


def _schema(values_type="double", shared=True):
    table = Klass(
        name="Table",
        description="Table",
        fields=[
            Field(name="values", description="Values", type=values_type, is_list=True, shared_array=shared, example=1.5 if values_type == "double" else "a"),
            Field(name="indices", description="Indices", type="unsigned int", is_list=True, shared_array=True, example=2),
        ],
    )
    schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[table])
    schema.link()
    return schema


class TestSharedArray(unittest.TestCase):
    def test_stored_as_a_shared_array(self):
        values, indices = _schema().classes[0].fields
        self.assertEqual(values.list_container(), "SharedArray")
        self.assertEqual(values.root_value_cpp_type(), "le::SharedArray<double>")
        self.assertEqual(indices.scalar_list_kind(), "number")
        self.assertEqual(_schema(shared=False).classes[0].fields[0].list_container(), "std::vector")
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(generate(_schema(), out, logging.getLogger("test")), 0)
            header = (Path(out) / "table.hpp").read_text()
            self.assertIn("SharedArray<double> values", header)
            self.assertTrue((Path(out) / "shared_array.hpp").exists())

    def test_tcl_parses_into_a_vector_first(self):
        indices = _schema().classes[0].fields[1]
        lines = "\n".join(indices.scalar_list_parse_lines("update", lambda message, args="": ["return fail();"]))
        self.assertIn("std::vector<unsigned int> indices_value;", lines)
        self.assertIn("item > 4294967295.0", lines)
        self.assertIn("indices_value.push_back(static_cast<unsigned int>(item));", lines)

    def test_only_lists_of_plain_numbers(self):
        self.assertEqual(SharedArrayFieldsRule("r", "").validate(_schema()), [])
        errors = SharedArrayFieldsRule("r", "").validate(_schema(values_type="str"))
        self.assertTrue(any("shared_array needs a list" in e.message for e in errors), errors)


if __name__ == "__main__":
    unittest.main()


class TestOptionalLengths(unittest.TestCase):
    def test_a_class_whose_lengths_are_lists_needs_a_technology_only_for_one_given(self):
        from codegen.emitters import tcl_shim

        def body(fields, emit=tcl_shim.create_native_body):
            top = Klass(name="Top", description="Top", fields=[Field(name="things", description="T", type="Thing", is_list=True, is_child=True)])
            thing = Klass(name="Thing", description="Thing", fields=[Field(name="top", description="Top", type="Top", parent="things")] + fields)
            schema = Schema(name="t", description="", namespace="le", version="1.0.0", classes=[top, thing])
            schema.link()
            return emit(thing)

        xs = Field(name="xs", description="Xs", type="dbu", is_list=True, shared_array=True, example=1)
        self.assertIn("if (!dbu_per_um && (xs_value_count > 0))", body([xs]))
        width = Field(name="width", description="W", type="dbu", example=1)
        self.assertIn("if (!dbu_per_um)\n", body([Field(name="xs", description="Xs", type="dbu", is_list=True, example=1), width]))
        # An optional length is only needed when given, and no update needs one.
        extra = Field(name="extra", description="E", type="dbu", example=1, is_optional=True)
        self.assertIn("if (!dbu_per_um && (xs_value_count > 0 || has_extra))", body([xs, extra]))
        self.assertIn("if (!dbu_per_um && (has_width || has_extra))", body([width, extra], tcl_shim.update_native_body))


class TestHelpLabel(unittest.TestCase):
    def test_an_unsigned_list_has_a_one_word_help_type(self):
        from codegen.emitters import tcl_procs

        indices = _schema().classes[0].fields[1]
        self.assertEqual(tcl_procs.tcl_help_type_label(indices), "uint...")
