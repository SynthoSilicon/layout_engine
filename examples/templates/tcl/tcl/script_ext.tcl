# script_ext's commands, sourced by le_shell after Layout Engine's own procs.
# Start every command's name with the extension's name.

proc script_ext_greet {name args} {
    if {$name eq "-help" || [lsearch -exact $args "-help"] >= 0} {
        return "script_ext_greet <name> \[-help\] - Returns a greeting"
    }
    return "Hello, $name!"
}
# register_command_help gives the command `help`, `man` and tab completion,
# like a core command, and makes it all or nothing: if it raises an error,
# the database edits it made are rolled back.
register_command_help script_ext_greet \
    "script_ext_greet <name> \[-help\]" \
    "Returns a greeting for <name>." \
    {
        {<name> {type str required 1 description {Who to greet}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
