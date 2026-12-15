# parallel_ext's commands, sourced by le_shell after Layout Engine's own procs.

proc parallel_peak_concurrency {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "parallel_peak_concurrency <items> \[-help\] - Runs <items> short tasks in parallel and returns the most that ran at once"
    }
    if {[llength $args] != 1 || ![string is integer -strict [lindex $args 0]]} {
        error "usage: parallel_peak_concurrency <items>"
    }
    return [parallel_peak_concurrency_cmd [lindex $args 0]]
}
register_command_help parallel_peak_concurrency \
    "parallel_peak_concurrency <items> \[-help\]" \
    "Runs <items> short tasks with tbb::parallel_for and returns the most that ran at once." \
    {
        {<items> {type int required 1 description {How many tasks to run}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
