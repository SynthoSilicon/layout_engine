"""Migration 0.58.0 -> 0.59.0: a net's non-default rule and shield nets, and a Route's as read"""

from codegen.migration import *

migration = Migration(
    from_version='0.58.0',
    to_version='0.59.0',
    description='A net keeps the non-default rule and shield nets it is routed with',
    ops=[
        AddField('Net', {'name': 'non_default_rule', 'kind': 'ref', 'type': 'NonDefaultRule', 'optional': True}),
        AddField('Net', {'name': 'shield_nets', 'kind': 'scalar', 'type': 'str', 'list': True}),
        AddField('Route', {'name': 'non_default_rule', 'kind': 'ref', 'type': 'NonDefaultRule', 'optional': True}),
        AddField('Route', {'name': 'shielded_by', 'kind': 'scalar', 'type': 'str', 'list': True}),
    ],
)
