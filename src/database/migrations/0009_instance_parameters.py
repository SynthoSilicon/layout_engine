"""Migration 0.61.0 -> 0.62.0: the parameter values instances are given"""

from codegen.migration import *

migration = Migration(
    from_version='0.61.0',
    to_version='0.62.0',
    description='Instance.parameters keeps the parameter values an instance is given',
    ops=[
        AddField('Instance', {'name': 'parameters', 'kind': 'scalar', 'type': 'str', 'list': True}),
    ],
)
