# Report tables demo: builds a few check-result tables from the gcd
# Nangate45 design and opens the GUI. Run from the repo root inside
# le_shell (`source tcl/reports.tcl`), then open Window > Reports.
#
# The "checks" are illustrations only. They show the three column types,
# the status counts and filters, paging (timing_paths has more than 500
# rows), replacing a table by name and deleting by source.

read_lef -library tech test_data/Nangate45/Nangate45_tech.lef
read_lef -library stdcells test_data/Nangate45/Nangate45_stdcell.lef
read_def -library gcd test_data/gcd_nangate45.def
open_design gcd -view layout

proc strip_kind {token} { return [lindex [split $token :] end] }

# --- 1. Keep-out check: one row per placement -------------------------------
# A placement whose origin is within 10um of the die's lower-left corner
# fails, within 20um needs review, anything else passes.
proc keep_out_check {fail_um review_um} {
    set placements [get_placements]
    set rows {}
    foreach p $placements props [get_properties $placements {.name .reference_design .location .orientation}] {
        lassign $props name cell location orientation
        lassign [join $location] x y
        set distance [expr {hypot($x, $y)}]
        if {$distance < $fail_um} {
            set status fail
        } elseif {$distance < $review_um} {
            set status review
        } else {
            set status pass
        }
        lappend rows [list $status $name [strip_kind $cell] $x $y $orientation [format %.3f $distance]]
    }
    replace_report_table -name keep_out -source placement_checks \
        -description "Placements near the lower-left corner: fail under ${fail_um}um, review under ${review_um}um from the origin." \
        -columns {{instance} {cell} {x REAL um} {y REAL um} {orientation} {distance REAL um}} \
        -rows $rows
}
keep_out_check 10 20

# --- 2. Cell usage: one row per standard cell used ---------------------------
# Counts per cell; fillers are flagged for review just to show a second
# status in a small table.
set usage [dict create]
foreach cell [get_properties [get_placements] .reference_design] {
    dict incr usage [strip_kind $cell]
}
set rows {}
dict for {cell count} $usage {
    lappend rows [list [expr {[string match FILL* $cell] ? "review" : "pass"}] $cell $count]
}
replace_report_table -name cell_usage -source placement_checks \
    -description "Placements per standard cell (filler cells marked for review)." \
    -columns {{cell} {count INTEGER}} -rows $rows

# --- 3. Routes: one row per route, an error when it has no geometry ----------
set routes [get_routes]
set rows {}
foreach props [get_properties $routes {.name .use .wires_count .shapes_count}] {
    lassign $props name use wires shapes
    set status [expr {$wires + $shapes == 0 ? "error" : "pass"}]
    lappend rows [list $status $name $use $wires $shapes]
}
replace_report_table -name routes -source route_checks \
    -description "Routes and their stored geometry; a route with neither wires nor shapes is an error." \
    -columns {{route} {use} {wires INTEGER} {shapes INTEGER}} -rows $rows

# --- 4. Timing paths: 1500 made-up paths, so the panel pages -----------------
# Slack in ns; negative fails, under 0.05 needs review. A few paths are
# "unconstrained", which sorts after every number in the slack column.
expr {srand(344)}
set rows {}
for {set i 0} {$i < 1500} {incr i} {
    set slack [format %.3f [expr {rand() * 0.6 - 0.1}]]
    if {$i % 97 == 0} {
        set status review
        set slack unconstrained
    } elseif {$slack < 0} {
        set status fail
    } elseif {$slack < 0.05} {
        set status review
    } else {
        set status pass
    }
    lappend rows [list $status path_$i reg_[expr {$i % 64}]/CK reg_[expr {($i * 7) % 64}]/D $slack]
}
replace_report_table -name timing_paths -source timing \
    -description "Made-up setup paths (not from real timing), enough rows to show the panel's paging." \
    -columns {{path} {startpoint} {endpoint} {slack REAL ns}} -rows $rows

# --- Replacing and deleting --------------------------------------------------
# Rerunning a check replaces its table by name: the keep-out table now
# uses tighter limits, and there's still only one table called keep_out.
keep_out_check 5 15

# Deleting by source removes only that source's tables.
replace_report_table -name scratch -source scratch_check -columns {{note}} -rows {{pass {deleted below}}}
puts "deleted [delete_report_tables -source scratch_check] scratch table(s)"
puts "report tables: [get_report_tables]"

# --- CSV ---------------------------------------------------------------------
set csv_dir [file join [pwd] reports_demo_csv]
foreach path [write_report_csv $csv_dir] {
    puts "wrote $path"
}

show_gui
puts "Open Window > Reports to see the tables."
