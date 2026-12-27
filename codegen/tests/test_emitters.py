import copy
import unittest

from codegen.emitters import edit_ops, root, tcl_procs, tcl_shim
from codegen.schema import Field, Klass, Schema
from examples import eda


class TestUpdateCheck(unittest.TestCase):
    """Klass.create_check/update_check: the generated edit op asks a hand-written
    function before changing anything."""

    def test_update_op_calls_the_check_before_updating(self):
        klass = Klass(name="Marker", description="", update_check="check_marker_update",
                      fields=[Field(name="size", description="", type="int")])
        Schema(name="t", description="", namespace="t", classes=[klass], version="1.0.0").link()
        body = edit_ops.update_op_body(klass)
        check = body.index("if (const std::optional<std::string> refused = check_marker_update(root, before, changes))")
        self.assertIn("return std::unexpected(*refused);", body)
        self.assertLess(check, body.index("root.update_marker("))

    def test_create_op_calls_the_check_before_creating(self):
        klass = Klass(name="Marker", description="", create_check="check_marker_create",
                      fields=[Field(name="size", description="", type="int")])
        Schema(name="t", description="", namespace="t", classes=[klass], version="1.0.0").link()
        body = edit_ops.create_op_body(klass)
        check = body.index("if (const std::optional<std::string> refused = check_marker_create(root, data))")
        self.assertLess(check, body.index("root.create_marker("))

    def test_no_check_by_default(self):
        klass = Klass(name="Marker", description="", fields=[Field(name="size", description="", type="int")])
        Schema(name="t", description="", namespace="t", classes=[klass], version="1.0.0").link()
        self.assertNotIn("refused", edit_ops.update_op_body(klass))
        self.assertNotIn("refused", edit_ops.create_op_body(klass))


class TestEmittersOverAHierarchy(unittest.TestCase):
    """The emitters over the example EDA schema: Top owns Designs, which own
    Modules, which own Instances."""

    def setUp(self):
        self.schema = copy.deepcopy(eda.schema)
        self.schema.link()
        self.klass = {k.name: k for k in self.schema.classes}

    def test_delete_op_cascades_deepest_first(self):
        body = edit_ops.delete_op_body(self.klass["Design"])
        instances = body.index("delete_object(handle.root, txn, *child);")
        modules = body.index("for (auto child = casc0_modules_ids.rbegin()")
        design = body.index("delete_object(handle.root, txn, design_id);")
        self.assertLess(instances, modules)
        self.assertLess(modules, design)
        self.assertIn('return std::unexpected("unknown id");', body)

    def test_delete_batch_op_retires_each_class_as_one_batch(self):
        body = edit_ops.delete_batch_op_body(self.klass["Design"])
        self.assertIn("std::span<const le::InstanceId>(casc1_instances_ids)", body)
        self.assertIn("std::span<const le::ModuleId>(casc0_modules_ids)", body)
        self.assertLess(body.index("casc1_instances_ids));"), body.index("casc0_modules_ids));"))
        self.assertIn("delete_objects(handle.root, txn, ids)", body)

    def test_a_delete_takes_single_children_and_what_they_own(self):
        def field(name, type, **kwargs):
            return Field(name=name, description="", type=type, **kwargs)
        schema = Schema(name="t", description="", namespace="t", version="1.0.0", classes=[
            Klass(name="Cell", description="", fields=[field("view", "View", is_child=True, is_optional=True)]),
            Klass(name="View", description="", fields=[field("cell", "Cell", parent="view"), field("outline", "Outline", is_child=True, is_optional=True)]),
            Klass(name="Outline", description="", fields=[field("view", "View", parent="outline")]),
        ])
        schema.link()
        cell = schema.classes[0]
        for body in (edit_ops.delete_op_body(cell), edit_ops.delete_batch_op_body(cell)):
            self.assertIn("child_id = handle.root.get_cell_view(", body)
            self.assertIn("child_id = handle.root.get_view_outline(owner_id); child_id.valid())", body)
            # Deepest first.
            self.assertLess(body.rindex("casc1_outline_ids"), body.rindex("casc0_view_ids"))
        self.assertIn("Also deletes every View it owns", tcl_procs.delete_tcl_usage(cell))

    def test_a_leaf_class_deletes_without_a_cascade(self):
        self.assertNotIn("casc", edit_ops.delete_op_body(self.klass["Instance"]))

    def test_update_root_reparents_through_the_child_lists(self):
        body = root.update_root_body(self.klass["Instance"])
        self.assertIn("const bool reparent = module.valid() && module != existing->module;", body)
        self.assertIn("index_.module_instances[module].push_back(id);", body)
        self.assertIn("if (reference) existing->reference = std::move(*reference);", body)
        self.assertIn("if (name) existing->name = std::move(*name);", body)

    def test_update_op_clears_an_optional_reference_given_an_invalid_id(self):
        body = edit_ops.update_op_body(self.klass["Instance"])
        self.assertIn("if (changes.reference && le::edit::reference_set(*changes.reference) && !le::edit::reference_exists(root, *changes.reference, [&](le::ModuleId ref) { return root.get_module(ref) != nullptr; }))", body)

    def test_update_op_refuses_a_required_reference_given_an_invalid_id(self):
        klass = copy.deepcopy(self.klass["Instance"])
        reference = next(f for f in klass.fields if f.name == "reference")
        reference.is_optional = False
        self.assertIn("if (changes.reference && !le::edit::reference_exists(root, *changes.reference, [&](le::ModuleId ref) { return root.get_module(ref) != nullptr; }))", edit_ops.update_op_body(klass))

    def test_apply_snapshot_passes_every_field(self):
        self.assertEqual(
            edit_ops.apply_snapshot_body(self.klass["Instance"]).strip(),
            "return root.update_instance(id, data.module, std::optional<ModuleId>(data.reference), std::optional<std::string>(data.name));",
        )


class TestTclProcEmitters(unittest.TestCase):
    """The generated create_/update_/delete_<type> procs' text, for the
    example EDA schema's Instance: a required parent, a required name and an
    optional plain reference to a Module."""

    def setUp(self):
        self.schema = copy.deepcopy(eda.schema)
        self.schema.link()
        self.instance = self.schema.get_klass("Instance")

    def test_usage_marks_optional_flags(self):
        self.assertEqual(tcl_procs.create_tcl_usage(self.instance),
                         "create_instance -module <token> \\[-reference <token>\\] -name <str> \\[-help\\] - An instance")
        self.assertEqual(tcl_procs.update_tcl_usage(self.instance),
                         "update_instance <id> \\[-module <token>\\] \\[-reference <token>\\] \\[-name <str>\\] \\[-help\\] - An instance")
        self.assertEqual(tcl_procs.delete_tcl_usage(self.instance), "delete_instance <ids> \\[-help\\] - An instance.")

    def test_flags_defaults_and_required(self):
        self.assertEqual(tcl_procs.create_tcl_flag_defaults(self.instance), "-module {} -reference {} -name {}")
        self.assertEqual(tcl_procs.update_tcl_flag_defaults(self.instance), "-module {} -reference {} -name {}")
        self.assertEqual(tcl_procs.create_tcl_required_flags(self.instance), "-module -name")

    def test_update_passes_a_has_flag_for_each_optional_reference(self):
        self.assertEqual(tcl_procs.create_tcl_call_args(self.instance), "$opts(-module) $opts(-reference) $opts(-name)")
        self.assertEqual(
            tcl_procs.update_tcl_call_args(self.instance),
            "[expr {$opts(-module) ne {} ? 1 : 0}] $opts(-module) [_flag_given $args -reference] $opts(-reference) $opts(-name)",
        )

    def test_update_help_says_an_empty_optional_reference_clears_it(self):
        self.assertIn("an empty value clears it", tcl_procs.update_tcl_help_options(self.instance))
        self.assertNotIn("clears it", tcl_procs.create_tcl_help_options(self.instance))

    def test_a_reference_token_is_checked_before_the_call(self):
        checks = tcl_procs.tcl_reference_token_checks(self.instance, "create_instance")
        self.assertIn("![module_token_resolves $opts(-reference)]", checks)
        self.assertIn('error "create_instance: unknown module', checks)


class TestTheModelHoldsNoEmitters(unittest.TestCase):
    def test_klass_has_no_body_emitters(self):
        for name in ("create_native_body", "update_native_body", "apply_snapshot_body", "create_op_body",
                     "update_op_body", "delete_op_body", "delete_batch_op_body", "update_root_body"):
            self.assertFalse(hasattr(Klass, name), name)

    def test_neither_class_has_the_tcl_proc_emitters(self):
        for name in ("cmd_tcl_preamble", "create_tcl_usage", "update_tcl_usage", "delete_tcl_usage", "create_tcl_help_options",
                     "update_tcl_help_options", "delete_tcl_help_options", "create_tcl_flag_defaults", "update_tcl_flag_defaults",
                     "create_tcl_required_flags", "create_tcl_call_args", "update_tcl_call_args", "create_tcl_aliases",
                     "create_tcl_current_defaults", "tcl_help_attributes", "tcl_reference_token_checks"):
            self.assertFalse(hasattr(Klass, name), name)
        for name in ("cmd_tcl_preamble", "_list_compound_tcl_preamble", "cmd_tcl_call_args", "tcl_help_type_label"):
            self.assertFalse(hasattr(Field, name), name)


if __name__ == "__main__":
    unittest.main()


class TestScalarListFields(unittest.TestCase):
    """A list of plain values gets a create/update flag taking a Tcl list,
    a <Type>Changes member and a Tcl-list property."""

    def setUp(self):
        self.color = Klass(name="Color", description="", is_enum=True,
                           fields=[Field(name="RED", description="", type="int", value=0),
                                   Field(name="BLUE", description="", type="int", value=1)])
        self.klass = Klass(name="Marker", description="", fields=[
            Field(name="tags", description="", type="str", is_list=True, example="a"),
            Field(name="widths", description="", type="dbu", is_list=True, example=10),
            Field(name="counts", description="", type="int", is_list=True, example=1),
            Field(name="colors", description="", type="Color", is_list=True, example="RED"),
            Field(name="hidden", description="", type="int", is_list=True, create_excluded=True),
        ])
        Schema(name="t", description="", namespace="t", classes=[self.color, self.klass], version="1.0.0").link()
        self.fields = {f.name: f for f in self.klass.fields}

    def test_kinds(self):
        self.assertEqual(self.fields["tags"].scalar_list_kind(), "str")
        self.assertEqual(self.fields["colors"].scalar_list_kind(), "str")
        self.assertEqual(self.fields["widths"].scalar_list_kind(), "number")
        self.assertIsNone(self.fields["hidden"].scalar_list_kind())
        self.assertEqual([f.name for f in self.klass.get_create_fields()], ["tags", "widths", "counts", "colors"])

    def test_slots_and_changes(self):
        self.assertEqual(self.fields["tags"].cmd_param_slots("update"),
                         [("int32_t", "has_tags"), ("const std::vector<std::string> &", "tags_list")])
        self.assertEqual(self.fields["widths"].cmd_param_slots("create"),
                         [("int32_t", "has_widths"), ("const double *", "widths_values"), ("int32_t", "widths_value_count")])
        self.assertIn(("std::vector<int64_t>", "widths"), self.klass.edit_changes_members())
        self.assertIn(("std::vector<Color>", "colors"), self.klass.edit_changes_members())
        self.assertIn("const std::vector<std::string> &tags_list", self.klass.update_shim_params())

    def test_swig_applies(self):
        applies = self.klass.list_compound_swig_applies()
        self.assertIn("&STRING_LIST { const std::vector<std::string> &tags_list }", applies)
        self.assertIn("{ (const double *widths_values, int32_t widths_value_count) }", applies)

    def test_parsing(self):
        from codegen.emitters import tcl_shim
        create = tcl_shim.create_native_body(self.klass)
        self.assertIn("tags_value = std::vector<std::string>(tags_list.begin(), tags_list.end());", create)
        self.assertIn("widths_value.push_back(to_dbu(item, *dbu_per_um));", create)
        self.assertIn("if (item != std::floor(item) || item < -2147483648.0 || item > 2147483647.0)", create)
        self.assertIn("le::color_from_string(item.c_str())", create)
        self.assertIn(".tags = std::move(tags_value)", create)
        update = tcl_shim.update_native_body(self.klass)
        self.assertIn("if (has_tags)", update)
        self.assertIn("changes.tags = has_tags ? std::optional<std::vector<std::string>>(std::move(tags_value)) : std::nullopt;", update)

    def test_tcl_call_passes_the_list(self):
        self.assertEqual(tcl_procs.cmd_tcl_call_args(self.fields["tags"], "update"),
                         ["[_flag_given $args -tags]", "$opts(-tags)"])

    def test_property_is_a_tcl_list(self):
        prop = self.fields["tags"].wrap_with_to_display_property("value.tags", "t")
        self.assertIn('make_string("tags", t::to_tcl_list(value.tags', prop)
        prop = self.fields["widths"].wrap_with_to_display_property("value.widths", "t")
        self.assertIn("t::format_coordinate_um(t::to_um(item, dbu_per_um))", prop)

    def test_property_row_names(self):
        # Every list of plain values is a row under its own name.
        self.assertEqual(self.klass.property_row_names(), ["tags", "widths", "counts", "colors", "hidden"])

    def test_nested_property_string_is_one_list_element(self):
        # Inside an embedded struct's property string a list of plain values
        # is one braced element holding every value, not its count.
        nested = self.fields["tags"].wrap_with_to_property_string("value.tags", "t")
        self.assertEqual(nested, "t::tcl_list_element(t::to_tcl_list(value.tags, [&](const auto &item) { return std::string(item); }))")
        self.assertIn("t::format_coordinate_um", self.fields["widths"].wrap_with_to_property_string("value.widths", "t"))
        self.assertEqual(self.fields["hidden"].wrap_with_to_property_string("value.hidden", "t"),
                         "t::tcl_list_element(t::to_tcl_list(value.hidden, [&](const auto &item) { return std::to_string(static_cast<int64_t>(item)); }))")

    def test_bools_are_true_and_false(self):
        flags = Field(name="flags", description="", type="bool", is_list=True, example=True)
        flag = Field(name="flag", description="", type="bool", example=True)
        klass = Klass(name="Note", description="", fields=[flags, flag])
        Schema(name="t", description="", namespace="t", version="1.0.0", classes=[klass]).link()
        self.assertEqual(flag.wrap_with_to_property("value.flag", "t"), 't::PropertyValue::make_bool("flag", value.flag)')
        self.assertEqual(flag.wrap_with_to_property_string("value.flag", "t"), "t::bool_text(value.flag)")
        self.assertIn("return t::bool_text(item);", flags.wrap_with_to_display_property("value.flags", "t"))
        self.assertIn("return t::bool_text(item);", flags.wrap_with_to_property_string("value.flags", "t"))
        self.assertEqual(tcl_procs.cmd_tcl_call_args(flags, "update"),
                         ["[_flag_given $args -flags]", "[lmap item $opts(-flags) {expr {$item ? 1 : 0}}]"])

    def test_bools_in_structs_cross_as_numbers(self):
        point = Klass(name="Point", description="", has_pool=False, fields=[
            Field(name="x", description="", type="dbu", example=1), Field(name="y", description="", type="dbu", example=1)])
        polygon = Klass(name="Polygon", description="", has_pool=False, fields=[Field(name="points", description="", type="Point", is_list=True)])
        track = Klass(name="Track", description="", has_pool=False, fields=[
            Field(name="closed", description="", type="bool", example=True), Field(name="polygon", description="", type="Polygon")])
        switch = Klass(name="Switch", description="", has_pool=False, fields=[
            Field(name="index", description="", type="int", example=1), Field(name="on", description="", type="bool", example=True)])
        tracks = Field(name="tracks", description="", type="Track", is_list=True)
        switches = Field(name="switches", description="", type="Switch", is_list=True)
        Schema(name="t", description="", namespace="t", version="1.0.0",
               classes=[point, polygon, track, switch, Klass(name="Note", description="", fields=[tracks, switches])]).link()
        self.assertIn("lappend tracks_flat [expr {$closed ? 1 : 0}]", tcl_procs.list_compound_tcl_preamble(tracks, "create_note"))
        self.assertIn("lappend switches_flat [lindex $entry 0] [expr {[lindex $entry 1] ? 1 : 0}]",
                      tcl_procs.list_compound_tcl_preamble(switches, "create_note"))
        # They reach the shim in an array of doubles.
        parse = "\n".join(switches.list_compound_parse_lines("create", tcl_shim._fail))
        self.assertIn("if (switches_flat_um[i] != std::floor(switches_flat_um[i])", parse)
        self.assertIn(".index = static_cast<int>(switches_flat_um[i])", parse)

    def test_nested_string_is_quoted(self):
        # A string with spaces, or an empty one, stays one element.
        name = Field(name="name", description="", type="str")
        Schema(name="t", description="", namespace="t", version="1.0.0",
               classes=[Klass(name="Note", description="", fields=[name])]).link()
        self.assertEqual(name.wrap_with_to_property_string("value.name", "t"), "t::tcl_list_element(value.name)")
