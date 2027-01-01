"""Migration 0.63.0 -> 0.64.0: instances that optimization must keep"""

from codegen.migration import *

migration = Migration(
    from_version='0.63.0',
    to_version='0.64.0',
    description="Instance.dont_touch and Instance.size_only say what optimization may do with an instance; neither holds for a saved one",
    ops=[
        AddField('Instance', {'name': 'dont_touch', 'kind': 'scalar', 'type': 'bool', 'default': False}),
        AddField('Instance', {'name': 'size_only', 'kind': 'scalar', 'type': 'bool', 'default': False}),
    ],
)
