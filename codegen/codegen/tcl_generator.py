"""Generates the session's per-class surface - the C++ views' and edit
ops' fragments for src/api, and the SWIG/shim/procs files for src/tcl -
from a schema: a separate generation target from generator.py's database
codegen, invoked via `codegen --target tcl`.
"""

from logging import Logger
from pathlib import Path
import shutil

import jinja2

from codegen import emitters

from codegen.templates.tcl import (
    api_edit_ops_decls_inc_j2,
    api_edit_ops_cpp_j2,
    api_edit_types_hpp_j2,
    api_view_edit_decls_inc_j2,
    api_view_edit_defs_inc_j2,
    api_view_current_decls_inc_j2,
    api_view_current_defs_inc_j2,
    api_search_decls_inc_j2,
    api_search_cpp_j2,
    api_view_search_decls_inc_j2,
    api_view_search_defs_inc_j2,
    api_extension_current_defs_inc_j2,
    api_filter_tables_inc_j2,
    api_handle_fields_inc_j2,
    api_object_dispatch_inc_j2,
    api_object_tokens_decls_inc_j2,
    api_object_tokens_defs_inc_j2,
    api_token_lookup_fields_inc_j2,
    api_property_accessors_internal_inc_j2,
    api_snapshot_appliers_hpp_j2,
    le_api_generated_i_j2,
    le_tcl_procs_generated_tcl_j2,
    le_tcl_shim_generated_hpp_j2,
    le_tcl_shim_generated_inc_j2,
)
from codegen.schema import TCL_CATEGORIES, Schema
from codegen.tcl_scope import (
    compute_search_scope,
    render_default_scope_cpp,
    render_of_check_cpp,
    render_of_check_cpp_query,
)
from codegen import edit_op_tests
from codegen.split import split_by_size
from codegen.validation import SchemaRuleSet


def get_generated_classes(schema: Schema):
    """
    Every class the TCL generator owns: pool-backed and tcl_readable
    (defaults to has_pool - see Klass.is_tcl_readable()). Property-reading
    and search are generated uniformly for all of them.
    """
    return [
        klass
        for klass in schema.classes
        if not klass.is_enum and klass.has_pool and klass.is_tcl_readable()
    ]


def get_current_access_classes(schema: Schema):
    return [klass for klass in schema.classes if klass.has_current_access]


def get_search_scopes(classes, current_access_classes) -> dict:
    """Klass.name -> SearchScope, computed once and reused across every
    template that needs it (api_search, le_tcl_shim search wrappers,
    le_tcl_procs search wrappers)."""
    return {
        klass.name: compute_search_scope(klass, current_access_classes)
        for klass in classes
    }


# How many edit_ops_<n>.cpp, search_<n>.cpp and edit_ops_generated_test_<n>.cpp
# files the classes' le::edit ops, searches and generated tests are each
# spread across (--split). Each includes le_handle.hpp, which alone costs
# about as much to compile as one file's share of the classes does.
DEFAULT_SPLIT = 4


def generate(schema: Schema, output_dir: str, logger: Logger, split: int = DEFAULT_SPLIT) -> int:
    """Generate the per-class surface into `output_dir`'s api/ (C++ view
    and edit-op fragments) and tcl/ (SWIG, shim and procs) subdirectories,
    each recreated from scratch."""

    logger.info("Validating schema ...")
    errors = SchemaRuleSet().validate(schema)
    if len(errors) > 0:
        for error in errors:
            logger.error(error.message)
        return 1

    schema.link()

    classes = get_generated_classes(schema)
    unknown = [k for k in classes if k.tcl_category is not None and k.tcl_category not in TCL_CATEGORIES]
    for klass in unknown:
        logger.error(f"{klass.name}: tcl_category {klass.tcl_category!r} must be one of {', '.join(TCL_CATEGORIES)}")
    if unknown:
        return 1
    missing_examples = edit_op_tests.example_errors(classes)
    for error in missing_examples:
        logger.error(error)
    if missing_examples:
        return 1
    current_access_classes = get_current_access_classes(schema)
    search_scopes = get_search_scopes(classes, current_access_classes)
    logger.info(
        f"Generating TCL property-reading/search surface for {len(classes)} classes "
        f"({len(current_access_classes)} with current-instance access): "
        f"{', '.join(k.name for k in classes)}"
    )

    api_dir = Path(output_dir) / "api"
    tcl_dir = Path(output_dir) / "tcl"
    shutil.rmtree(api_dir, ignore_errors=True)
    shutil.rmtree(tcl_dir, ignore_errors=True)
    api_dir.mkdir(parents=True, exist_ok=True)
    tcl_dir.mkdir(parents=True, exist_ok=True)

    files = [
        (api_dir / "view_current_decls.inc", api_view_current_decls_inc_j2.TEMPLATE, True),
        (api_dir / "view_current_defs.inc", api_view_current_defs_inc_j2.TEMPLATE, True),
        (api_dir / "extension_current_defs.inc", api_extension_current_defs_inc_j2.TEMPLATE, True),
        (api_dir / "edit_types.hpp", api_edit_types_hpp_j2.TEMPLATE, True),
        (api_dir / "edit_ops_decls.inc", api_edit_ops_decls_inc_j2.TEMPLATE, True),
        (api_dir / "view_edit_decls.inc", api_view_edit_decls_inc_j2.TEMPLATE, True),
        (api_dir / "view_edit_defs.inc", api_view_edit_defs_inc_j2.TEMPLATE, True),
        (api_dir / "handle_fields.inc", api_handle_fields_inc_j2.TEMPLATE, True),
        (
            api_dir / "property_accessors_internal.inc",
            api_property_accessors_internal_inc_j2.TEMPLATE,
        ),
        (api_dir / "filter_tables.inc", api_filter_tables_inc_j2.TEMPLATE),
        (api_dir / "search_decls.inc", api_search_decls_inc_j2.TEMPLATE, True),
        (api_dir / "view_search_decls.inc", api_view_search_decls_inc_j2.TEMPLATE, True),
        (api_dir / "view_search_defs.inc", api_view_search_defs_inc_j2.TEMPLATE, True),
        (api_dir / "snapshot_appliers.hpp", api_snapshot_appliers_hpp_j2.TEMPLATE),
        (api_dir / "object_dispatch.inc", api_object_dispatch_inc_j2.TEMPLATE, True),
        (api_dir / "object_tokens_decls.inc", api_object_tokens_decls_inc_j2.TEMPLATE, True),
        (api_dir / "object_tokens_defs.inc", api_object_tokens_defs_inc_j2.TEMPLATE),
        (api_dir / "token_lookup_fields.inc", api_token_lookup_fields_inc_j2.TEMPLATE, True),
        (tcl_dir / "le_tcl_shim_generated.hpp", le_tcl_shim_generated_hpp_j2.TEMPLATE),
        (tcl_dir / "le_tcl_shim_generated.inc", le_tcl_shim_generated_inc_j2.TEMPLATE),
        (tcl_dir / "le_api_generated.i", le_api_generated_i_j2.TEMPLATE),
        (
            tcl_dir / "le_tcl_procs_generated.tcl",
            le_tcl_procs_generated_tcl_j2.TEMPLATE,
        ),
    ]
    by_name = {k.name: k for k in classes}
    # Each class's parent fields paired with the parent class, for the
    # generic parent dispatch - only parents that are TCL-readable have a kind.
    parent_fields = {
        k.name: [(f, by_name[f.type]) for f in k.get_parent_fields() if f.type in by_name] for k in classes
    }
    context = dict(
        parent_fields=parent_fields,
        schema=schema,
        classes=classes,
        readable_classes=classes,
        current_access_classes=current_access_classes,
        search_scopes=search_scopes,
        render_of_check_cpp=render_of_check_cpp,
        render_of_check_cpp_query=render_of_check_cpp_query,
        render_default_scope_cpp=render_default_scope_cpp,
        emit=emitters,
    )
    for path, template_str, *trim in files:
        # The newer templates are written for trim_blocks/lstrip_blocks.
        trimmed = bool(trim and trim[0])
        content = jinja2.Template(template_str, trim_blocks=trimmed, lstrip_blocks=trimmed).render(**context)
        with open(path, "w") as f:
            f.write(content)

    # Per-class definitions spread across `split` files each, rather than
    # one file every class's are compiled in.
    for stem, template_str in (("edit_ops", api_edit_ops_cpp_j2.TEMPLATE), ("search", api_search_cpp_j2.TEMPLATE)):
        template = jinja2.Template(template_str, trim_blocks=True, lstrip_blocks=True)
        sizes = [len(template.render(**{**context, "classes": [klass]})) for klass in classes]
        for n, group in enumerate(split_by_size(classes, sizes, split)):
            (api_dir / f"{stem}_{n}.cpp").write_text(template.render(**{**context, "classes": group}))

    for name, source in edit_op_tests.test_files(classes, search_scopes, split).items():
        (api_dir / name).write_text(source)

    return 0
