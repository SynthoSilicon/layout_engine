# Report tables from Tcl: replace_report_table, delete_report_tables
# -source and write_report_csv's exact text.
#
# argv: <path to le_tcl shared module> <path to le_tcl_procs.tcl>

if {[llength $argv] != 2} {
    puts stderr "usage: report_tables_test.tcl <le_tcl.so> <le_tcl_procs.tcl>"
    exit 2
}
lassign $argv module_path procs_path

proc check {what expected actual} {
    if {$expected ne $actual} {
        puts stderr "FAIL: $what - expected {$expected}, got {$actual}"
        exit 1
    }
    puts "ok: $what = {$actual}"
}

proc read_text {path} {
    set fd [open $path rb]
    set text [read $fd]
    close $fd
    return $text
}

load $module_path le_tcl
source $procs_path

set columns {{pin} {distance REAL um}}
set pins [replace_report_table -name pins -source pin_check -description "Pins without a terminal" \
    -columns $columns -rows {{fail A 1.5} {pass B 0}}]
check "replace_report_table token" report_table:pins $pins

replace_report_table -name pins -source pin_check -columns $columns -rows {{review {B, C} {say "hi"}}}
check "replaced, not added" 1 [llength [get_report_tables]]
replace_report_table -name opens -source connectivity -columns {net} -rows {{fail n1}}

check "short row refused" 1 [catch {replace_report_table -name pins -columns $columns -rows {{fail A}}} message]
check "short row reason" "replace_report_table: report table 'pins': row 1 has 1 cells for 2 columns" $message
check "bad type refused" 1 [catch {replace_report_table -name t -columns {{a FLOAT}}} message]

set dir [file join [pwd] le_report_csv_[pid]]
set written [write_report_csv $dir]
check "every table written" 2 [llength $written]
check "pins.csv" "Status,pin,distance\nreview,\"B, C\",\"say \"\"hi\"\"\"\n" [read_text [file join $dir pins.csv]]
file delete -force $dir
check "one table" [list [file join $dir opens.csv]] [write_report_csv -tables report_table:opens $dir]
check "opens.csv" "Status,net\nfail,n1\n" [read_text [file join $dir opens.csv]]
file delete -force $dir

check "delete_report_tables count" 1 [delete_report_tables -source pin_check]
check "other source kept" report_table:opens [get_report_tables]

# A table whose name has spaces: its token works bare, as a list element
# and inside a list, and its rows read back with their statuses.
set spaced [replace_report_table -name "1. Net Checks" -source spaced -columns {Net {Length REAL um}} \
    -rows {{pass A 1.5} {fail {B C} 2}}]
check "spaced token" "report_table:1. Net Checks" $spaced
check "get_report_tables keeps it one element" 1 [llength [lsearch -all -inline -exact [get_report_tables] $spaced]]
check "bare spaced token" "1. Net Checks" [get_properties $spaced .name]
check "spaced token as a list" "1. Net Checks" [get_properties [list $spaced] .name]
check "spaced token from get_report_tables" "1. Net Checks" [get_properties [lindex [lsearch -all -inline -glob [get_report_tables] "report_table:1.*"] 0] .name]
check "with other tokens" [list opens "1. Net Checks"] [get_properties [list report_table:opens $spaced] .name]
check "rows with statuses and cells" {{pass {A 1.5}} {fail {{B C} 2}}} [get_properties $spaced .rows]
set statuses {}
foreach row [get_properties $spaced .rows] {
    lassign $row status cells
    lappend statuses $status [lindex $cells 0]
}
check "each row's status and first cell" {pass A fail {B C}} $statuses
check "an empty units column keeps its place" {{Net STRING {}} {Length REAL um}} [get_properties $spaced .columns]
check "write_report_csv -tables takes it bare" [list [file join $dir "1. Net Checks.csv"]] [write_report_csv -tables $spaced $dir]
file delete -force $dir
check "update takes it" "Long checks" [get_properties [update_report_table $spaced -description "Long checks"] .description]
check "delete takes it bare" 0 [delete_report_table $spaced]
check "deleted" report_table:opens [get_report_tables]

# -filter reads {} as the empty string, as it does "" and ''.
replace_report_table -name described -description "has one"
foreach empty [list {{}} {""} {''}] {
    check "description != $empty" report_table:described [get_report_tables -filter ".description != $empty"]
    check "description == $empty" report_table:opens [get_report_tables -filter ".description == $empty"]
}
puts "all report table checks passed"
