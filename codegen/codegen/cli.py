import sys
from pathlib import Path

import click
import logging

from codegen import extension_schema, generator, render_generator, tcl_generator
from codegen import migration as schema_migration

"""
CLI for the codegen package (the `codegen` command).

Example usage:

codegen --schema <path to schema file> --output <path to output directory>
codegen --schema <path to schema file> --output <backend src dir> --target tcl
"""


@click.command()
@click.option("-s", "--schema", required=True, help="Path to schema file")
@click.option("-o", "--output", default=None, help="Path to output directory ('database'/'tcl' targets)")
@click.option(
    "-t",
    "--target",
    type=click.Choice(["database", "tcl", "render", "filecounts", "makemigration", "checkmigrations"]),
    default="database",
    help="'database' (default): the object-pool database (structs/pools/root) into --output directly. "
    "'tcl' - the generated TCL/SWIG property-reading surface into {output}/api and {output}/tcl. "
    "'render' - the renderer's purpose registry (view_layer_purpose.hpp) into --output directly. "
    "'filecounts' - write nothing, and print how many numbered files each per-class source takes "
    "(root=8: root_0.cpp to root_7.cpp), which CMake lists at configure time. "
    "'makemigration' - draft the migration to the current schema version (needs --name). "
    "'checkmigrations' - only check the migration chain.",
)
@click.option(
    "--history",
    default=None,
    help="'database' target: schema-history snapshot directory (default: schema_history/ next to the "
    "schema file). A schema change without a version bump fails; a new version gets a snapshot.",
)
@click.option("--no-history", is_flag=True, help="'database' target: skip the schema-history check.")
@click.option(
    "--update-snapshot",
    is_flag=True,
    help="'database' target: overwrite the current version's snapshot - only for a version that has not "
    "been committed or released yet.",
)
@click.option(
    "--migrations",
    default=None,
    help="Migration directory (default: migrations/ next to the schema file).",
)
@click.option("--name", default=None, help="'makemigration' target: what changed, e.g. layer_kind_rename.")
@click.option("--non-interactive", is_flag=True, help="'makemigration' target: leave possible renames as TODOs instead of asking.")
@click.option(
    "--migrate-extension",
    default=None,
    help="'makemigration' target: draft this extension's next migration (one of the --extension directories) instead of core's.",
)
@click.option(
    "--extension",
    "extension_dirs",
    multiple=True,
    help="An extension directory whose le_extension.toml declares a schema; repeat in dependency order. "
    "Its classes are merged into the generated code.",
)
def cli(
    schema: str,
    output: str | None,
    target: str,
    history: str | None,
    no_history: bool,
    update_snapshot: bool,
    migrations: str | None,
    name: str | None,
    non_interactive: bool,
    extension_dirs: tuple,
    migrate_extension: str | None,
):
    """
    Generate code from a schema file.
    """
    logging.basicConfig(
        level=logging.INFO,
        format="%(levelname)s: %(message)s",
    )
    logger: logging.Logger = logging.getLogger("codegen")
    if target != "filecounts":
        logger.info(f"Generating {target} code from schema {schema} to output directory {output}")
    schema_dir = Path(schema).resolve().parent
    history_dir = history or str(schema_dir / "schema_history")
    migrations_dir = migrations or str(schema_dir / "migrations")
    if target in ("database", "tcl", "render") and not output:
        raise click.UsageError(f"--output is required for the '{target}' target")

    def load_schema():
        loaded = generator.schema_loader(schema)
        renames = schema_migration.core_renames_since(schema_migration.load_migrations(Path(migrations_dir)), None) if extensions else {}
        errors = extension_schema.apply(loaded, extensions, renames)
        if errors:
            for error in errors:
                logger.error(error)
            sys.exit(1)
        return loaded

    try:
        extensions = [e for e in (extension_schema.load(d) for d in extension_dirs) if e is not None]
    except extension_schema.ExtensionSchemaError as e:
        logger.error(str(e))
        sys.exit(1)
    if target == "makemigration":
        if not name:
            raise click.UsageError("--name is required for makemigration")
        loaded = load_schema()
        target_extension = None
        if migrate_extension is not None:
            target_extension = next((e for e in extensions if e.name == migrate_extension), None)
            if target_extension is None:
                raise click.UsageError(f"--migrate-extension {migrate_extension}: no --extension directory declares a schema for it")
        exit_code = generator.make_migration(
            loaded, history_dir, migrations_dir, name, logger, interactive=not non_interactive, extension=target_extension
        )
    elif target == "checkmigrations":
        exit_code = generator.check_migrations_only(load_schema(), history_dir, migrations_dir, logger, extensions)
    elif target == "tcl":
        exit_code = tcl_generator.generate(load_schema(), output, logger)
    elif target == "filecounts":
        loaded = load_schema()
        exit_code = 0 if tcl_generator.link_and_check(loaded, logger) else 1
        if exit_code == 0:
            for stem, count in {**generator.file_counts(loaded), **tcl_generator.file_counts(loaded)}.items():
                click.echo(f"{stem}={count}")
    elif target == "render":
        exit_code = render_generator.generate(load_schema(), output, logger)
    else:
        exit_code = generator.generate(
            load_schema(),
            output,
            logger,
            history_dir=None if no_history else history_dir,
            update_snapshot=update_snapshot,
            migrations_dir=migrations_dir,
            extensions=extensions,
        )
    if exit_code != 0:
        logger.error(f"codegen {target} failed.")
    elif target in ("database", "tcl", "render"):
        logger.info("Code generation complete.")

    sys.exit(exit_code)


if __name__ == "__main__":
    cli()
