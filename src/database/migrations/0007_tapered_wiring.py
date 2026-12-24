"""Migration 0.59.0 -> 0.60.0: which wiring is tapered, and with which rule"""

from codegen.migration import *

migration = Migration(
    from_version='0.59.0',
    to_version='0.60.0',
    description="Wires and a route's shapes keep DEF TAPER and TAPERRULE",
    ops=[
        AddField('Shape', {'name': 'is_taper', 'kind': 'scalar', 'type': 'bool'}),
        AddField('Shape', {'name': 'taper_rule', 'kind': 'ref', 'type': 'NonDefaultRule', 'optional': True}),
        AddField('Wire', {'name': 'is_taper', 'kind': 'scalar', 'type': 'bool'}),
        AddField('Wire', {'name': 'taper_rule', 'kind': 'ref', 'type': 'NonDefaultRule', 'optional': True}),
    ],
)
