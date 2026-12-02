"""Migration 0.5.0 -> 0.6.0: HelloNetNote added, on a Net or a Route"""

from codegen.migration import *

migration = Migration(
    extension='hello_ext',
    depends_on_core='0.56.0',  # filled in by makemigration
    from_version='0.5.0',
    to_version='0.6.0',
    description='HelloNetNote added, on a Net or a Route',
    ops=[
        AddClass({'name': 'HelloNetNote',
         'kind': 'pooled',
         'fields': [{'name': 'net', 'kind': 'parent', 'type': 'Net', 'parent_field': 'hello_net_notes'},
                    {'name': 'route', 'kind': 'parent', 'type': 'Route', 'parent_field': 'hello_net_notes'},
                    {'name': 'body', 'kind': 'scalar', 'type': 'str'}]}),
    ],
)
