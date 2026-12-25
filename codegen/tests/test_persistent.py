import logging
import re
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from codegen import descriptor as d
from codegen import generator
from codegen.generator import generate
from codegen.schema import Field, Klass, Schema
from codegen.validation import SchemaRuleSet


def _schema(note_persistent=False, design_refers_to_note=False):
    design_fields = [Field(name="name", description="Name", type="str")]
    if design_refers_to_note:
        design_fields.append(Field(name="note", description="Note", type="Note"))
    return Schema(
        name="t",
        description="test",
        namespace="t",
        version="1.0.0",
        classes=[
            Klass(name="Design", description="Design", fields=design_fields),
            Klass(
                name="Note",
                description="Session-only",
                persistent=note_persistent,
                fields=[
                    Field(name="text", description="Text", type="str"),
                    Field(name="lines", description="Lines", type="Line", is_list=True),
                ],
            ),
            Klass(
                name="Line",
                description="One line",
                has_pool=False,
                persistent=note_persistent,
                fields=[Field(name="kind", description="Kind", type="Kind"), Field(name="words", description="Words", type="str", is_list=True)],
            ),
            Klass(
                name="Kind",
                description="Kind",
                is_enum=True,
                has_pool=False,
                persistent=note_persistent,
                fields=[Field(name="A", description="A", type="int", value=0)],
            ),
        ],
    )


def _linked(**kwargs):
    schema = _schema(**kwargs)
    schema.link()
    return schema


class TestPersistent(unittest.TestCase):
    def test_non_persistent_classes_stay_out_of_the_descriptor_and_fingerprint(self):
        names = [k["name"] for k in d.build_descriptor(_linked())["classes"]]
        self.assertEqual(names, ["Design"])
        self.assertNotEqual(d.fingerprint(d.build_descriptor(_linked())), d.fingerprint(d.build_descriptor(_linked(note_persistent=True))))

    def test_native_tables_leave_them_out_but_root_keeps_their_pool(self):
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(generate(_schema(), out, logging.getLogger("test")), 0)
            tables = (Path(out) / "native_tables.hpp").read_text()
            root = (Path(out) / "root.hpp").read_text()
        self.assertIn("kPooledClassCount = 1;", tables)
        self.assertIn("struct Pooled<DesignTag>", tables)
        self.assertNotIn("NoteTag", tables)
        self.assertNotIn("Fields<Line>", tables)
        self.assertNotIn("EnumInfo<Kind>", tables)
        self.assertIn("NoteId create_note(NoteData data)", root)

    def test_native_class_ops_files_split_the_persistent_classes(self):
        schema = Schema(
            name="t",
            description="test",
            namespace="t",
            version="1.0.0",
            classes=[
                Klass(name=f"Klass{i}", description="A class", persistent=i != 3, fields=[Field(name="name", description="Name", type="str")]) for i in range(5)
            ],
        )
        # Each class stores two values: itself and its name.
        with tempfile.TemporaryDirectory() as out, mock.patch.object(generator, "NATIVE_CLASS_OPS_FILE_SIZE", 3):
            self.assertEqual(generate(schema, out, logging.getLogger("test")), 0)
            files = [(Path(out) / f"native_class_ops_{n}.cpp").read_text() for n in range(3)]
            self.assertFalse((Path(out) / "native_class_ops_3.cpp").exists())
        found = sorted(re.findall(r"template struct ClassOps<nt::Pooled<t::(\w+)Tag>>;", "".join(files)))
        self.assertEqual(found, ["Klass0", "Klass1", "Klass2", "Klass4"])
        self.assertTrue(all("template struct" in text for text in files))

    def test_a_schema_with_no_persistent_class_still_gets_a_native_class_ops_file(self):
        fields = [Field(name="name", description="Name", type="str")]
        klass = Klass(name="Note", description="A note", persistent=False, fields=fields)
        schema = Schema(name="t", description="test", namespace="t", version="1.0.0", classes=[klass])
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(generate(schema, out, logging.getLogger("test")), 0)
            self.assertNotIn("template struct ClassOps", (Path(out) / "native_class_ops_0.cpp").read_text())

    def test_a_struct_holding_a_list_of_itself_generates(self):
        node = [Field(name="value", description="Value", type="int"), Field(name="children", description="Children", type="Node", is_list=True)]
        schema = Schema(
            name="t",
            description="test",
            namespace="t",
            version="1.0.0",
            classes=[
                Klass(name="Tree", description="A tree", fields=[Field(name="nodes", description="Nodes", type="Node", is_list=True)]),
                Klass(name="Node", description="A node", has_pool=False, fields=node),
            ],
        )
        with tempfile.TemporaryDirectory() as out:
            self.assertEqual(generate(schema, out, logging.getLogger("test")), 0)
            self.assertIn("t::TreeTag", (Path(out) / "native_class_ops_0.cpp").read_text())

    def test_a_persistent_class_cant_store_a_non_persistent_one(self):
        errors = SchemaRuleSet().validate(_linked(design_refers_to_note=True))
        self.assertIn("Field note in persistent klass Design has type Note, which is not persistent", [e.message for e in errors])
        self.assertEqual(SchemaRuleSet().validate(_linked()), [])


if __name__ == "__main__":
    unittest.main()
