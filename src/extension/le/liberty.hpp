#pragma once
// Liberty libraries. What the session has loaded, compiled into what timing
// reads:
//
//     le::ext::ReadView view = context.read();
//     std::shared_ptr<const le::liberty::CompiledLibraries> libraries = view.liberty_libraries();
//     const le::liberty::CompiledLibrary *slow = libraries->library("slow");
//     const le::liberty::CompiledCell *inverter = slow ? slow->cell("INV_X1") : nullptr;
//
// Loading some, as Tcl's read_liberty does (docs/LIBERTY.md has the objects):
//
//     auto builds = le::liberty::build_files(paths); // no view open: it takes seconds
//     le::ext::WriteView view = context.write();
//     auto loaded = le::liberty::load_libraries(view, std::move(builds), paths);
//
// Reading files for anything else: the streaming parser and the reader of Boolean
// expressions (`function`, `when`, ...). They keep nothing: a Visitor sees each
// group and attribute as it is read, and takes what it needs.
//
//     struct Functions : le::liberty::NullVisitor
//     {
//         void simple(std::string_view name, const le::liberty::Value &value, const le::liberty::Location &) override
//         {
//             if (name == "function")
//                 if (auto function = le::liberty::Function::parse(value.text))
//                     use(*function);
//         }
//     };
//     Functions visitor;
//     auto read = le::liberty::parse_file("cells.lib", visitor);
//
// Errors are values: `id` (LIB-001, ...) and `text`, which starts with the
// file and line for a syntax error.

#include "api/liberty_ops.hpp"
#include "io/liberty_error.hpp"
#include "io/liberty_function.hpp"
#include "io/liberty_parser.hpp"
#include "io/sha256.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"
#include "liberty/report.hpp"
