"""Migration 0.57.0 -> 0.58.0: Net.joined_to records two Nets that are one signal"""

from codegen.migration import *

migration = Migration(
    from_version='0.57.0',
    to_version='0.58.0',
    description='Net.joined_to records two Nets that are one signal',
    ops=[
        AddField('Net', {'name': 'joined_to', 'kind': 'ref', 'type': 'Net', 'optional': True}),
    ],
)
