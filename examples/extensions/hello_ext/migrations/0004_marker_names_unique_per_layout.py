"""Migration 0.4.0 -> 0.5.0: marker names unique per layout"""

from codegen.migration import *

migration = Migration(
    extension='hello_ext',
    depends_on_core='0.56.0',  # filled in by makemigration
    from_version='0.4.0',
    to_version='0.5.0',
    description='marker names unique per layout',
    ops=[
        AlterField('HelloMarker', {'name': 'name', 'kind': 'scalar', 'type': 'str', 'index': True, 'unique_per_parent': True}),
    ],
)
