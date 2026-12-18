"""How the native format stores each scalar schema type (native_tables.hpp's
kScalarKinds, which the .led reader decodes a column by)."""

import unittest

from codegen.schema import DBU_TYPES, TYPEMAP, UNIT_TYPES, Schema


class TestScalarKinds(unittest.TestCase):
    def test_every_typemap_type_has_a_kind(self):
        kinds = dict(Schema.scalar_storage_kinds())
        self.assertEqual(set(kinds), set(TYPEMAP))

    def test_physical_quantities_are_floating_point(self):
        kinds = dict(Schema.scalar_storage_kinds())
        for name in UNIT_TYPES:
            self.assertEqual(kinds[name], "Float", name)
        for name in DBU_TYPES:
            self.assertEqual(kinds[name], "Int", name)
        self.assertEqual((kinds["str"], kinds["bool"], kinds["double"]), ("Str", "Bool", "Float"))


if __name__ == "__main__":
    unittest.main()
