# parallel_client_ext's commands, sourced by le_shell after parallel_ext's.

proc parallel_client_within_limit {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "parallel_client_within_limit <items> \[-help\] - Whether parallel_ext's loop over <items> tasks stays within the session's concurrency limit"
    }
    if {[llength $args] != 1 || ![string is integer -strict [lindex $args 0]]} {
        error "usage: parallel_client_within_limit <items>"
    }
    return [parallel_client_within_limit_cmd [lindex $args 0]]
}
register_command_help parallel_client_within_limit \
    "parallel_client_within_limit <items> \[-help\]" \
    "Returns 1 if parallel_ext's loop over <items> tasks stays within the session's concurrency limit, else 0." \
    {
        {<items> {type int required 1 description {How many tasks to run}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
