"""Migration 0.62.0 -> 0.63.0: blockages without a placed instance"""

from codegen.migration import *

migration = Migration(
    from_version='0.62.0',
    to_version='0.63.0',
    description="Blockage.placement may be missing, as it is for a blockage that isn't scoped to an instance",
    ops=[
        AlterField('Blockage', {'name': 'placement', 'kind': 'ref', 'type': 'Placement', 'optional': True}),
    ],
)
