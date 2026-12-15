// parallel_ext's Tcl commands' C++ (built into the le_tcl module only).

#include "parallel_ext/parallel.hpp"

int parallel_peak_concurrency_cmd(int items)
{
    return parallel::peak_concurrency(items);
}
