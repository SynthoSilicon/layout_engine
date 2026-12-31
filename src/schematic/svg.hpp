#pragma once

#include "scene.hpp"

#include <string>

namespace le::schematic
{
    /// @brief A picture of a Scene, on white. The path is red, a net with
    /// pins that aren't shown is orange with their number at its driver, and
    /// the others are blue.
    std::string svg(const Root &root, const Scene &scene);
}
