"""demo_ext's database classes, merged into Layout Engine's schema at build time.

Each class gets a pool, an id type (DemoMarkerId), undoable
create_/update_/delete_ functions on WriteView, generated Tcl commands
(create_demo_marker, get_demo_markers, ...) with help, and a place in .led
files.
"""

from codegen.schema import Field, Klass, Purpose, Render

# This schema's own version. Once a version has been released, any change
# below needs a new VERSION and a migration: `le makemigration demo_ext --name
# what_changed` drafts one into migrations/ for you to check.
VERSION = "0.1.0"


def extend(schema):
    schema.classes.append(
        Klass(
            # Start every class name with your prefix.
            name="DemoMarker",
            description="A named marker in a layout, drawn by its shapes",
            # render= draws the class in the Layout view, on a row of its own
            # in the Layers panel, and makes it selectable. Also available:
            # tiled=True for classes with many objects per layout (an edit
            # redraws only the nearby ones), and per_layer=True to draw shapes
            # in their layer's row.
            render=Render(
                purpose=Purpose(
                    name="DEMO_MARKER",
                    label="demoMarker",
                    description="demo_ext's markers",
                    has_selectable_objects=True,
                ),
                label_field="name",
                outline_color=(0, 200, 255),
            ),
            fields=[
                # The parent: a marker belongs to a Layout, which gets a
                # demo_markers child list. Deleting the layout deletes them.
                Field(
                    name="layout",
                    description="The layout the marker is in",
                    type="Layout",
                    parent="demo_markers",
                ),
                # index=True gives a lookup by name; unique_per_parent refuses
                # a second marker of the same name in one layout, and lets
                # Tcl name one as demo_marker:NAME in the current layout.
                # `example` feeds the generated tests: a value that differs
                # from the default.
                Field(
                    name="name",
                    description="The marker's name, unique within its layout",
                    type="str",
                    example="clock_root",
                    index=True,
                    unique_per_parent=True,
                ),
                # The marker owns Shapes: Shape gets a demo_marker owner, and
                # the shapes are deleted, undone and saved with the marker.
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
