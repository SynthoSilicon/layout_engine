#pragma once
// Reading Liberty files: the core's streaming parser and its reader of Boolean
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

#include "io/liberty_error.hpp"
#include "io/liberty_function.hpp"
#include "io/liberty_parser.hpp"
#include "io/sha256.hpp"
