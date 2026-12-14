# parallel_client_ext's Tcl test: its command calls parallel_ext's C++.
# Any error fails it.

set_max_concurrency 2
if {[parallel_client_within_limit 100] != 1} {
    error "parallel_ext's loop exceeded set_max_concurrency 2"
}
puts "parallel_client_ext Tcl test passed"
