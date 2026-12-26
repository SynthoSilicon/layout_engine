"""docs/SCHEMA.md lists every type and option of Klass and Field, and its
examples generate."""

import ast
import dataclasses
import logging
import re
import tempfile
import unittest
from pathlib import Path

from codegen import generator, tcl_generator
from codegen.schema import LIST_FIELD_TYPES, TCL_CATEGORIES, Field, Klass, Schema

DOC = Path(__file__).resolve().parents[2] / "docs" / "SCHEMA.md"


def _core():
    def named(name, *fields):
        return Klass(name=name, description=name, fields=[Field(name="name", description="Name", type="str", example="a", index=True), *fields])

    return [named("Library"), named("Net")]


class TestSchemaDoc(unittest.TestCase):
    def setUp(self):
        self.text = DOC.read_text()

    def section(self, title):
        return re.search(rf"^## {title}\n(.*?)(?=^## |\Z)", self.text, re.M | re.S).group(1)

    def test_every_option_is_listed(self):
        for cls, title in ((Field, "Field options"), (Klass, "Class options")):
            listed = {name for row in re.findall(r"^\| (`.*?) \|", self.section(title), re.M) for name in re.findall(r"`(\w+)`", row)}
            self.assertEqual(listed, {f.name for f in dataclasses.fields(cls) if f.init}, title)

    def test_every_type_is_listed(self):
        types = self.section("Field types")
        for name in LIST_FIELD_TYPES:
            self.assertIn(f"`{name}`", types)
        for category in TCL_CATEGORIES:
            self.assertIn(f"`{category}`", self.section("Class options"))

    def test_the_examples_generate(self):
        schema = Schema(name="t", description="", namespace="t", version="1.0.0", classes=_core())
        loose = []
        for block in re.findall(r"^ *```python\n(.*?)^ *```$", self.text, re.M | re.S):
            indent = len(block) - len(block.lstrip(" "))
            source = "".join(line[indent:] for line in block.splitlines(keepends=True))
            scope = {"Field": Field, "Klass": Klass}
            tree = ast.parse(source)
            exec(compile(tree, str(DOC), "exec"), scope)
            if "extend" in scope:
                scope["extend"](schema)
            for node in tree.body:
                if isinstance(node, ast.Expr):
                    value = eval(compile(ast.Expression(node.value), str(DOC), "eval"), scope)
                    (schema.classes if isinstance(value, Klass) else loose).append(value)
        self.assertGreater(len(loose), 2)
        # The one parent on its own repeats the first class's.
        schema.classes.append(Klass(name="MyExtLoose", description="The fields shown alone", fields=[f for f in loose if f.parent is None]))
        # What extension_schema adds to a class the extension doesn't own.
        schema.classes[0].fields.append(Field(name="my_ext_notes", description="Notes", type="MyExtNote", is_list=True, is_child=True))
        for target in (generator, tcl_generator):
            with tempfile.TemporaryDirectory() as out, self.assertLogs("test", level="INFO") as logs:
                self.assertEqual(target.generate(schema, out, logging.getLogger("test")), 0, logs.output)


if __name__ == "__main__":
    unittest.main()
