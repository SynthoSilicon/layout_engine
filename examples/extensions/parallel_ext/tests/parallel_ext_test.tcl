# parallel_ext's Tcl test: set_max_concurrency caps an extension's oneTBB
# loop. Any error fails it.

set_max_concurrency 2
set peak [parallel_peak_concurrency 200]
if {$peak < 1 || $peak > 2} {
    error "with set_max_concurrency 2, the loop ran $peak tasks at once"
}
puts "parallel_ext Tcl test passed (peak $peak)"
