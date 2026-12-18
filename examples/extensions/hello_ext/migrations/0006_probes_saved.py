"""Migration 0.6.0 -> 0.7.0: HelloProbe saved, with its occurrence references"""

from codegen.migration import *

migration = Migration(
    extension='hello_ext',
    depends_on_core='0.57.0',  # filled in by makemigration
    from_version='0.6.0',
    to_version='0.7.0',
    description='HelloProbe saved, with its occurrence references',
    ops=[
        AddClass({'name': 'HelloProbe',
         'kind': 'pooled',
         'fields': [{'name': 'library',
                     'kind': 'parent',
                     'type': 'Library',
                     'parent_field': 'hello_probes'},
                    {'name': 'name', 'kind': 'scalar', 'type': 'str', 'index': True},
                    {'name': 'net', 'kind': 'occurrence', 'type': 'Net', 'optional': True},
                    {'name': 'pins', 'kind': 'occurrence', 'type': 'Pin', 'list': True},
                    {'name': 'notes', 'kind': 'ref', 'type': 'HelloNote', 'list': True}]}),
    ],
)
