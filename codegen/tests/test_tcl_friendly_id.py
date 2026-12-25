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
                    Field(name="scenarios", description="Scenarios", type="Scenario", is_list=True, is_child=True),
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
            # A current-access parent with a PARENT/NAME token of its own.
            Klass(
                name="Scenario",
                description="Scenario",
                has_current_access=True,
                fields=[
                    Field(name="library", description="Library", type="Library", parent="scenarios"),
                    Field(name="name", description="Name", type="str", example="s", index=True, unique_per_parent=True),
                    Field(name="clocks", description="Clocks", type="Clock", is_list=True, is_child=True),
                ],
            ),
            _named("Clock", "Scenario", "clocks"),
            # A unique name under a numerically named parent stays numeric.
            Klass(name="Bag", description="Bag", fields=[Field(name="items", description="Items", type="Item", is_list=True, is_child=True)]),
            _named("Item", "Bag", "items"),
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
            cls.lookup_fields = (Path(out) / "api" / "token_lookup_fields.inc").read_text()
        cls.classes = {k.name: k for k in schema.classes}

    def test_scope_field(self):
        self.assertEqual(self.classes["Marker"].tcl_id_scope_field().name, "layout")
        self.assertEqual(self.classes["Wire"].tcl_id_scope_field().name, "schematic")
        self.assertIsNone(self.classes["Note"].tcl_id_scope_field(), "Library has no current object")
        self.assertIsNone(self.classes["Cell"].tcl_id_scope_field())
        self.assertIsNone(self.classes["Library"].tcl_id_scope_field(), "a global name needs no scope")

    def test_id_is_name(self):
        named = {name for name, klass in self.classes.items() if klass.tcl_id_is_name()}
        self.assertEqual(named, {"Library", "Marker", "Wire", "Cell", "Note", "Scenario", "Clock"})

    def test_name_unique_in_a_layout_resolves_in_the_current_one(self):
        self.assertIn("lk.root.get_marker_by_name(lk.layout, *value)", self.shim)
        self.assertIn("std::string(kMarkerPrefix) + (data ? data->name : \"\")", self.shim)

    def test_name_unique_in_a_schematic_also_resolves_by_instance_path(self):
        self.assertIn("schematic_object_by_token_name<le::WireId>", self.shim)
        self.assertIn("root.get_wire_by_name(schematic, name)", self.shim)
        self.assertIn("schematic_token_name(lk, data->schematic, data->name)", self.shim)

    def test_name_unique_under_a_named_parent_is_parent_slash_name(self):
        self.assertEqual(self.classes["Note"].tcl_id_parent_field().name, "library")
        self.assertIn('const std::string parent = format_library_id(lk, data->library);', self.shim)
        self.assertIn('resolve_library_id(lk, ("library:" + value->substr(0, slash)).c_str())', self.shim)
        self.assertIn("lk.root.get_note_by_name(parent, leaf)", self.shim)
        # Only a name under a Schematic's object is a path segment, escaped.
        self.assertIn('parent.substr(parent_prefix.size()) + "/" + data->name;', self.shim)
        self.assertNotIn("escape_segment", self.shim)
        # A numeric token still resolves.
        self.assertIn("return resolve_numeric_token<le::NoteId>(s, kNotePrefix);", self.shim)
        # Library has no current object, so a bare NAME doesn't resolve.
        self.assertNotIn("lk.library", self.shim)

    def test_name_under_a_current_access_parent_also_resolves_in_the_current_one(self):
        self.assertEqual(self.classes["Clock"].tcl_id_parent_field().name, "scenario")
        self.assertIn("lk.root.get_clock_by_name(lk.scenario, *value)", self.shim)
        self.assertIn('resolve_scenario_id(lk, ("scenario:" + value->substr(0, slash)).c_str())', self.shim)
        self.assertIn("le::ScenarioId scenario{};", self.lookup_fields)
        self.assertIn("scenario = view.current_scenario();", self.lookup_fields)
        self.assertIn("scenario = handle.current_scenario_id;", self.lookup_fields)
        self.assertNotIn("LayoutId layout{}", self.lookup_fields, "Lookup names the Layout itself")

    def test_name_under_a_numerically_named_parent_is_numeric(self):
        self.assertIsNone(self.classes["Item"].tcl_id_parent_field())
        self.assertIn("le::ItemId resolve_item_id(const Lookup &, const char *s) { return resolve_numeric_token", self.shim)

    def test_hand_written_pair_is_not_generated(self):
        self.assertNotIn("kCellPrefix", self.shim)
        self.assertNotIn("le::CellId resolve_cell_id(", self.shim)
        self.assertIn("le::LibraryId resolve_library_id(", self.shim)
        self.assertNotIn("resolve_cell_id(", self.decls)
        self.assertIn("LibraryId resolve_library_id(const Lookup &lk, const char *s);", self.decls)

    def test_kind_table_covers_every_class_in_object_id_order(self):
        kinds = [line.split('"')[1] for line in self.shim.splitlines() if line.startswith('    {"')]
        self.assertEqual(kinds, ["library", "layout", "schematic", "marker", "wire", "note", "cell", "scenario", "clock", "bag", "item"])
        self.assertIn("lk.root.get_cell(id) ? std::optional<ObjectId>(id)", self.shim)
        self.assertIn('{"note", true,', self.shim)
        self.assertIn('{"item", false,', self.shim)
        self.assertIn('{"marker", true,', self.shim)


if __name__ == "__main__":
    unittest.main()
