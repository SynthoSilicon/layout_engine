#include <le/extension.hpp>

static_assert(LE_EXTENSION_API_VERSION == 1, "blank_ext targets extension API v1");

void le_ext_blank_ext_register(le::ext::Registry &registry)
{
    (void)registry;
}
