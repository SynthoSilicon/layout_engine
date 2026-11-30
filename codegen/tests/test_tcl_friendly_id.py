"""The object-token resolve/format pair (object_tokens_defs.inc) for each kind of name."""

import logging
import tempfile
import unittest
from pathlib import Path

from codegen import tcl_generator
from codegen.schema import Field, Klass, Schema


def _named(name, parent, parent_field, **klass_options):
    return Klass(
        name=name,
        description=name,
        fields=[
            Field(name=parent.lower(), description=parent, type=parent, parent=parent_field),
            Field(name="name", description="Name", type="str", example="n", index=True, unique_per_parent=True),
        ],
        **klass_options,
    )


def _schema():
    """A unique-per-parent name under each Lookup scope, under a class with
    no current object, and a hand-written one."""
    return Schema(
        name="t",
        description="",
        namespace="le",
        version="1.0.0",
        classes=[
            Klass(
                name="Library",
                description="Library",
                fields=[
                    Field(name="name", description="Name", type="str", example="l", index=True),
                    Field(name="notes", description="Notes", type="Note", is_list=True, is_child=True),
                    Field(name="cells", description="Cells", type="Cell", is_list=True, is_child=True),
                ],
            ),
            Klass(
                name="Layout",
                description="Layout",
                fields=[Field(name="markers", description="Markers", type="Marker", is_list=True, is_child=True)],
            ),
            Klass(
                name="Schematic",
                description="Schematic",
                fields=[Field(name="wires", description="Wires", type="Wire", is_list=True, is_child=True)],
            ),
            _named("Marker", "Layout", "markers"),
            _named("Wire", "Schematic", "wires"),
            _named("Note", "Library", "notes"),
            _named("Cell", "Library", "cells", tcl_id_hand_written=True),
        ],
    )


class TestTclFriendlyId(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        schema = _schema()
        with tempfile.TemporaryDirectory() as out:
            assert tcl_generator.generate(schema, out, logging.getLogger("test")) == 0
            cls.shim = (Path(out) / "api" / "object_tokens_defs.inc").read_text()
            cls.decls = (Path(out) / "api" / "object_tokens_decls.inc").read_text()
        cls.classes = {k.name: k for k in schema.classes}

    def test_scope_field(self):
        self.assertEqual(self.classes["Marker"].tcl_id_scope_field().name, "layout")
        self.assertEqual(self.classes["Wire"].tcl_id_scope_field().name, "schematic")
        self.assertIsNone(self.classes["Note"].tcl_id_scope_field(), "Library has no current object")
        self.assertIsNone(self.classes["Cell"].tcl_id_scope_field())
        self.assertIsNone(self.classes["Library"].tcl_id_scope_field(), "a global name needs no scope")

    def test_id_is_name(self):
        named = {name for name, klass in self.classes.items() if klass.tcl_id_is_name()}
        self.assertEqual(named, {"Library", "Marker", "Wire", "Cell"})

    def test_name_unique_in_a_layout_resolves_in_the_current_one(self):
        self.assertIn("lk.root.get_marker_by_name(lk.layout, *value)", self.shim)
        self.assertIn("std::string(kMarkerPrefix) + (data ? data->name : \"\")", self.shim)

    def test_name_unique_in_a_schematic_also_resolves_by_instance_path(self):
        self.assertIn("schematic_object_by_token_name<le::WireId>", self.shim)
        self.assertIn("root.get_wire_by_name(schematic, name)", self.shim)
        self.assertIn("schematic_token_name(lk, data->schematic, data->name)", self.shim)

    def test_name_unique_under_an_unscoped_parent_is_numeric(self):
        self.assertIn("resolve_numeric_token<le::NoteId>(s, kNotePrefix)", self.shim)

    def test_hand_written_pair_is_not_generated(self):
        self.assertNotIn("kCellPrefix", self.shim)
        self.assertNotIn("le::CellId resolve_cell_id(", self.shim)
        self.assertIn("le::LibraryId resolve_library_id(", self.shim)
        self.assertNotIn("resolve_cell_id(", self.decls)
        self.assertIn("LibraryId resolve_library_id(const Lookup &lk, const char *s);", self.decls)

    def test_kind_table_covers_every_class_in_object_id_order(self):
        kinds = [line.split('"')[1] for line in self.shim.splitlines() if line.startswith('    {"')]
        self.assertEqual(kinds, ["library", "layout", "schematic", "marker", "wire", "note", "cell"])
        self.assertIn("lk.root.get_cell(id) ? std::optional<ObjectId>(id)", self.shim)
        self.assertIn('{"note", false,', self.shim)
        self.assertIn('{"marker", true,', self.shim)


if __name__ == "__main__":
    unittest.main()
