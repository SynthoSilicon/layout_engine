#include <le/extension.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

TEST(BlankExt, IsRegistered)
{
    le::ext::register_all();
    const auto &extensions = le::ext::registry().extensions();
    EXPECT_NE(std::ranges::find(extensions, std::string("blank_ext"), &le::ext::ExtensionInfo::name), extensions.end());
}
