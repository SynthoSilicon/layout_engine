"""Migration 0.56.0 -> 0.57.0: a Pin's name is unique within its Instance"""

from codegen.migration import *

migration = Migration(
    from_version='0.56.0',
    to_version='0.57.0',
    description="a Pin's name is unique within its Instance",
    ops=[
        RunCode('rename_duplicate_pins', "rename a Pin whose name repeats an earlier one on its Instance"),
        AlterField('Pin', {'name': 'name', 'kind': 'scalar', 'type': 'str', 'index': True, 'unique_per_parent': True}),
    ],
)
