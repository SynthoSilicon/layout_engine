"""Migration 0.7.0 -> 0.8.0: HelloDelay saved, with its physical quantities"""

from codegen.migration import *

migration = Migration(
    extension='hello_ext',
    depends_on_core='0.57.0',  # filled in by makemigration
    from_version='0.7.0',
    to_version='0.8.0',
    description='HelloDelay saved, with its physical quantities',
    ops=[
        AddClass({'name': 'HelloDelay',
         'kind': 'pooled',
         'fields': [{'name': 'library',
                     'kind': 'parent',
                     'type': 'Library',
                     'parent_field': 'hello_delays'},
                    {'name': 'name', 'kind': 'scalar', 'type': 'str', 'index': True},
                    {'name': 'delay', 'kind': 'scalar', 'type': 'time'},
                    {'name': 'load',
                     'kind': 'scalar',
                     'type': 'capacitance',
                     'optional': True,
                     'presence': True},
                    {'name': 'slews', 'kind': 'scalar', 'type': 'time', 'list': True},
                    {'name': 'loads', 'kind': 'scalar', 'type': 'capacitance', 'list': True}]}),
    ],
)
