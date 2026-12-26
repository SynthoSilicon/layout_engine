"""Migration 0.60.0 -> 0.61.0: nets tied to a constant, and what a schematic's source had that it doesn't"""

from codegen.migration import *

migration = Migration(
    from_version='0.60.0',
    to_version='0.61.0',
    description='Net.constant records a net tied to a constant, Schematic.left_out what a Verilog read left out',
    ops=[
        AddClass({'name': 'LogicValue',
         'kind': 'enum',
         'values': [{'name': 'ZERO', 'value': 0},
                    {'name': 'ONE', 'value': 1},
                    {'name': 'X', 'value': 2},
                    {'name': 'Z', 'value': 3}]}),
        AddField('Schematic', {'name': 'left_out', 'kind': 'scalar', 'type': 'str', 'optional': True, 'presence': True}),
        AddField('Net', {'name': 'constant', 'kind': 'enum', 'type': 'LogicValue', 'optional': True, 'presence': True}),
    ],
)
