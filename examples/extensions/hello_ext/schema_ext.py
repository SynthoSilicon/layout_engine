"""hello_ext's database classes, merged into Layout Engine's schema at build time."""

from codegen.schema import Field, Klass, Purpose, Render

# The schema's own version: bump it with any change below, and add a
# migration (`le makemigration hello_ext --name what_changed`).
VERSION = "0.8.0"


def extend(schema):
    schema.classes.append(
        Klass(
            name="HelloPin",
            description="A pin in a layout, drawn by its shapes, from the hello_ext example extension - there can be many",
            # Many per layout, so tiled: an edit redraws only the pins near it.
            # Per layer: a pin's shapes draw in its layer's row, shown and
            # selected per layer as well as per purpose.
            render=Render(
                purpose=Purpose(
                    name="HELLO_PIN",
                    label="helloPin",
                    description="hello_ext's pins",
                    has_selectable_objects=True,
                ),
                tiled=True,
                per_layer=True,
            ),
            fields=[
                Field(
                    name="layout",
                    description="The layout the pin is in",
                    type="Layout",
                    parent="hello_pins",
                ),
                Field(
                    name="shapes",
                    description="The pin's geometry",
                    type="Shape",
                    is_list=True,
                    is_child=True,
                    owner=True,
                ),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloMarker",
            description="A named marker in a layout, drawn by its shapes, from the hello_ext example extension",
            # Drawn in the Layout view on its own row, selectable, labelled
            # with its name, in amber.
            render=Render(
                purpose=Purpose(
                    name="HELLO_MARKER",
                    label="helloMarker",
                    description="hello_ext's markers",
                    has_selectable_objects=True,
                ),
                label_field="name",
                outline_color=(255, 170, 0),
            ),
            fields=[
                Field(
                    name="layout",
                    description="The layout the marker is in",
                    type="Layout",
                    parent="hello_markers",
                ),
                # Unique within its layout: create_hello_marker refuses a
                # duplicate, and `hello_marker:NAME` names it in the
                # current layout.
                Field(
                    name="name",
                    description="The marker's name, unique within its layout",
                    type="str",
                    example="clock_root",
                    index=True,
                    unique_per_parent=True,
                ),
                Field(
                    name="shapes",
                    description="The marker's geometry",
                    type="Shape",
                    is_list=True,
                    is_child=True,
                    owner=True,
                ),
            ],
        )
    )
    # Shared numeric arrays: immutable and reference-counted, so a table
    # many objects use lives once and a copy outlives an update.
    # Session-only (persistent=False), so it needs no VERSION bump.
    schema.classes.append(
        Klass(
            name="HelloTable",
            description="A lookup table, from the hello_ext example extension",
            persistent=False,
            fields=[
                Field(
                    name="library",
                    description="The library the table belongs to",
                    type="Library",
                    parent="hello_tables",
                ),
                Field(
                    name="name",
                    description="The table's name",
                    type="str",
                    example="t1",
                    index=True,
                ),
                Field(
                    name="values",
                    description="The table's values",
                    type="double",
                    is_list=True,
                    shared_array=True,
                    example=0.5,
                ),
                Field(
                    name="indices",
                    description="The table's indices",
                    type="unsigned int",
                    is_list=True,
                    shared_array=True,
                    example=3,
                ),
            ],
        )
    )
    # Physical quantities: stored (and saved) in SI, read and set in the
    # session's user units (set_user_units).
    schema.classes.append(
        Klass(
            name="HelloDelay",
            description="A delay and the load it drives, from the hello_ext example extension",
            fields=[
                Field(
                    name="library",
                    description="The library the delay belongs to",
                    type="Library",
                    parent="hello_delays",
                ),
                Field(
                    name="name",
                    description="The delay's name",
                    type="str",
                    example="d1",
                    index=True,
                ),
                Field(
                    name="delay",
                    description="The delay",
                    type="time",
                    example=1.5e-9,
                ),
                Field(
                    name="load",
                    description="The load it drives",
                    type="capacitance",
                    example=2e-15,
                    is_optional=True,
                ),
                Field(
                    name="slews",
                    description="The input slews it was measured at",
                    type="time",
                    is_list=True,
                    shared_array=True,
                    example=5e-11,
                ),
                Field(
                    name="loads",
                    description="The loads it was measured at",
                    type="capacitance",
                    is_list=True,
                    example=1e-15,
                ),
            ],
        )
    )
    # References that keep the occurrence they were named in
    # (occurrence=True: `pin:u_mid2/u_leaf/A` reads back as that token), and
    # lists of references, all saved in .led files.
    schema.classes.append(
        Klass(
            name="HelloProbe",
            description="A probe on nets and pins, from the hello_ext example extension",
            fields=[
                Field(
                    name="library",
                    description="The library the probe belongs to",
                    type="Library",
                    parent="hello_probes",
                ),
                Field(
                    name="name",
                    description="The probe's name",
                    type="str",
                    example="p1",
                    index=True,
                ),
                Field(
                    name="net",
                    description="The net it probes, in one placement",
                    type="Net",
                    occurrence=True,
                    is_optional=True,
                ),
                Field(
                    name="pins",
                    description="The pins it probes, each in one placement",
                    type="Pin",
                    is_list=True,
                    occurrence=True,
                ),
                Field(
                    name="notes",
                    description="Notes about it",
                    type="HelloNote",
                    is_list=True,
                ),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloNote",
            description="A note attached to a library, from the hello_ext example extension",
            fields=[
                Field(
                    name="library",
                    description="The library the note is attached to",
                    type="Library",
                    parent="hello_notes",
                ),
                Field(
                    name="body",
                    description="The note's text",
                    type="str",
                    example="remember to route the clock first",
                ),
            ],
        )
    )
    # Session-managed results (persistent=False: never saved, so no
    # VERSION bump; undoable=False: never in undo history). A run is
    # created by hand but not edited; a result's slack is read-only in Tcl,
    # and hello_ext checks results as they're made, changed and deleted.
    schema.classes.append(
        Klass(
            name="HelloRun",
            description="An analysis run, from the hello_ext example extension",
            persistent=False,
            undoable=False,
            tcl_update=False,
            fields=[
                Field(
                    name="name",
                    description="The run's name",
                    type="str",
                    example="run1",
                    index=True,
                ),
                Field(
                    name="results",
                    description="The run's results",
                    type="HelloResult",
                    is_list=True,
                    is_child=True,
                ),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloResult",
            description="One result of an analysis run, from the hello_ext example extension",
            persistent=False,
            undoable=False,
            fields=[
                Field(
                    name="run",
                    description="The run the result belongs to",
                    type="HelloRun",
                    parent="results",
                ),
                Field(
                    name="slack",
                    description="The result's slack",
                    type="double",
                    example=0.25,
                    read_only=True,
                ),
                Field(
                    name="note",
                    description="A note on the result",
                    type="str",
                    example="met",
                ),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloNetNote",
            description="A note on a net, or on one of its routes, from the hello_ext example extension",
            # Exactly one of its two parents is set; deleting that parent
            # deletes the note.
            fields=[
                Field(
                    name="net",
                    description="The net the note is on",
                    type="Net",
                    parent="hello_net_notes",
                ),
                Field(
                    name="route",
                    description="The route the note is on",
                    type="Route",
                    parent="hello_net_notes",
                ),
                Field(
                    name="body",
                    description="The note's text",
                    type="str",
                    example="keep this net short",
                ),
            ],
        )
    )
    # Session-only (persistent=False: never saved, so no VERSION bump):
    # names scoped by a parent of the extension's own. A scenario is
    # `hello_scenario:LIB/NAME`; a clock `hello_clock:LIB/SCENARIO/NAME`,
    # or `hello_clock:NAME` within current_hello_scenario.
    schema.classes.append(
        Klass(
            name="HelloScenario",
            description="An analysis scenario in a library, from the hello_ext example extension",
            persistent=False,
            has_current_access=True,
            fields=[
                Field(
                    name="library",
                    description="The library the scenario is in",
                    type="Library",
                    parent="hello_scenarios",
                ),
                Field(
                    name="name",
                    description="The scenario's name, unique within its library",
                    type="str",
                    example="func",
                    index=True,
                    unique_per_parent=True,
                ),
                Field(
                    name="clocks",
                    description="The scenario's clocks",
                    type="HelloClock",
                    is_list=True,
                    is_child=True,
                ),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloClock",
            description="A clock in a scenario, from the hello_ext example extension",
            persistent=False,
            fields=[
                Field(
                    name="scenario",
                    description="The scenario the clock is in",
                    type="HelloScenario",
                    parent="clocks",
                ),
                Field(
                    name="name",
                    description="The clock's name, unique within its scenario",
                    type="str",
                    example="CLK",
                    index=True,
                    unique_per_parent=True,
                ),
            ],
        )
    )
    # Session-only (persistent=False: no VERSION bump). Less common types: a
    # 32-bit length, a list of bools, and a struct with text beside its
    # points, which has no Tcl flag: C++ sets it when it creates the object.
    schema.classes.append(
        Klass(
            name="HelloTrace",
            description="A labelled outline, from the hello_ext example extension",
            has_pool=False,
            persistent=False,
            fields=[
                Field(name="polygon", description="Its outline", type="Polygon", example={"points": [{"x": 1000, "y": 2000}]}),
                Field(name="label", description="Its label", type="str", example="t1"),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloSwitch",
            description="Whether an outline is filled, from the hello_ext example extension",
            has_pool=False,
            persistent=False,
            fields=[
                Field(name="outline", description="The outline's index", type="int", example=1),
                Field(name="filled", description="Whether it's filled", type="bool", example=True),
            ],
        )
    )
    schema.classes.append(
        Klass(
            name="HelloSketch",
            description="Labelled outlines in a library, from the hello_ext example extension",
            tcl_plural="hello_sketches",
            persistent=False,
            fields=[
                Field(name="library", description="The library the sketch is in", type="Library", parent="hello_sketches"),
                Field(name="margin", description="The space around it, in database units", type="dbu32", example=1000),
                Field(name="gap", description="The space between its outlines, in database units", type="dbu32", example=500, is_optional=True),
                Field(name="visible", description="Whether each outline is shown", type="bool", is_list=True, example=True),
                Field(name="traces", description="Its outlines", type="HelloTrace", is_list=True),
                Field(name="switches", description="Which outlines are filled", type="HelloSwitch", is_list=True, example={"outline": 1, "filled": True}),
            ],
        )
    )
    # Session-only (persistent=False: no VERSION bump). Defaults: a field
    # with `default` takes it when its create flag is left out, and the
    # flag is optional. An is_optional field without one is left unset.
    # Root-level with has_current_access: current_hello_corner names one,
    # and get_hello_corners still lists them all.
    schema.classes.append(
        Klass(
            name="HelloCorner",
            description="An analysis corner, from the hello_ext example extension",
            persistent=False,
            has_current_access=True,
            fields=[
                Field(
                    name="name",
                    description="The corner's name",
                    type="str",
                    example="c1",
                    index=True,
                ),
                Field(
                    name="enabled",
                    description="Whether the corner is analysed",
                    type="bool",
                    example=False,
                    default=True,
                ),
                Field(
                    name="temperature",
                    description="The temperature, in degrees Celsius",
                    type="double",
                    example=125.0,
                    default=25.0,
                ),
                Field(
                    name="supply",
                    description="The supply voltage",
                    type="voltage",
                    example=1.1,
                    default=0.9,
                ),
                Field(
                    name="paths",
                    description="How many paths to report",
                    type="int",
                    example=5,
                    default=10,
                ),
                Field(
                    name="process",
                    description="The process corner",
                    type="str",
                    example="slow",
                    default="typical",
                ),
                Field(
                    name="direction",
                    description="The signal direction it checks",
                    type="SignalDirection",
                    example="INOUT",
                    default="OUTPUT",
                ),
                Field(
                    name="derate",
                    description="The timing derate",
                    type="double",
                    example=1.05,
                    default=1.0,
                    is_optional=True,
                ),
                Field(
                    name="signoff",
                    description="Whether the corner is a signoff corner",
                    type="bool",
                    example=True,
                    is_optional=True,
                ),
            ],
        )
    )
