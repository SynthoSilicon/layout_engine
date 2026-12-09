# demo_ext's commands, sourced by le_shell after Layout Engine's own procs.
#
# Each user-facing command is a proc that parses its arguments, calls a
# SWIG command (the *_cmd functions, tcl/demo_tcl.cpp) and turns a failure
# into a Tcl error, then registers its help with register_command_help:
# that gives it `help`, `man` and tab completion like a core command, and
# makes it all or nothing - if it raises an error, its edits are rolled
# back.

# The directory this extension's files are in: resources (data/) sit at
# the same relative paths as here, in a build tree and in a bundle.
set ::demo_ext_dir [file dirname [file dirname [file normalize [info script]]]]

proc demo_marker_count {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "demo_marker_count \[-help\] - Returns how many markers the current layout has"
    }
    return [demo_marker_count_cmd]
}
register_command_help demo_marker_count \
    "demo_marker_count \[-help\]" \
    "Returns how many markers the current layout has." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc demo_add_marker {name args} {
    if {$name eq "-help" || [lsearch -exact $args "-help"] >= 0} {
        return "demo_add_marker <name> \[-at {x y}\] \[-size um\] \[-help\] - Adds a marker to the current layout"
    }
    set at {0 0}
    set size 1.0
    foreach {flag value} $args {
        switch -- $flag {
            -at { set at $value }
            -size { set size $value }
            default { error "demo_add_marker: unknown option $flag" }
        }
    }
    if {[demo_add_marker_cmd $name [lindex $at 0] [lindex $at 1] $size] != 0} {
        error "demo_add_marker: couldn't add $name (is a layout current, and the name free?)"
    }
    return demo_marker:$name
}
register_command_help demo_add_marker \
    "demo_add_marker <name> \[-at {x y}\] \[-size um\] \[-help\]" \
    "Adds a marker named <name> to the current layout, a square of -size microns at -at, as one undo step. Returns its token." \
    {
        {<name> {type str required 1 description {The marker's name, unique within the layout}}}
        {-at {type str required 0 description {Its lower-left corner in microns (default {0 0})}}}
        {-size {type double required 0 description {Its side in microns (default 1)}}}
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc demo_clear_markers {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "demo_clear_markers \[-help\] - Deletes every marker in the current layout"
    }
    return [demo_clear_markers_cmd]
}
register_command_help demo_clear_markers \
    "demo_clear_markers \[-help\]" \
    "Deletes every marker in the current layout, as one undo step. Returns how many." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

proc demo_marker_changes {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "demo_marker_changes \[-help\] - Returns how many marker changes this session has seen"
    }
    return [demo_marker_changes_cmd]
}
register_command_help demo_marker_changes \
    "demo_marker_changes \[-help\]" \
    "Returns how many marker creates, updates and deletes this session has seen, undo and redo included." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }

# A command written in Tcl alone, reading a resource.
proc demo_about {args} {
    if {[lsearch -exact $args "-help"] >= 0} {
        return "demo_about \[-help\] - Returns what this extension does"
    }
    set file [open [file join $::demo_ext_dir data about.txt]]
    set text [string trim [read $file]]
    close $file
    return $text
}
register_command_help demo_about \
    "demo_about \[-help\]" \
    "Returns what this extension does, from its data/about.txt." \
    {
        {-help {type flag required 0 description {Show this usage message and return immediately}}}
    }
