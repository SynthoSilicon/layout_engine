#pragma once
// What the schematic view shows (ReadView::schematic_contents,
// WriteView::set_schematic_contents), and filling it: a path, such as a timing
// path, or a clock network.
//
//     le::ext::WriteView view = context.write();
//     le::schematic::Contents contents(view.current_schematic());
//     le::schematic::show_path(view.root(), contents, points);
//     view.set_schematic_contents(std::move(contents));

#include "schematic/cell_logic.hpp"
#include "schematic/collapse.hpp"
#include "schematic/contents.hpp"
#include "schematic/routes.hpp"
