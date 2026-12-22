#include "../saved_value_check.hpp"

#include "views.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <vector>

using namespace le;

// With NDEBUG there is nothing to turn on.
#ifndef NDEBUG

namespace
{
    // Collects what the checks report while it lives.
    struct SavedValueCheck : ::testing::Test
    {
        bool before = saved_values::enabled();
        std::vector<std::string> reports;

        SavedValueCheck()
        {
            saved_values::set_enabled(true);
            saved_values::set_failure_handler([this](const std::string &message) { reports.push_back(message); });
        }
        ~SavedValueCheck() override
        {
            saved_values::set_failure_handler(nullptr);
            saved_values::set_enabled(before);
        }
    };
}

TEST_F(SavedValueCheck, ReportsADifferenceAndNothingElse)
{
    saved_values::check("a value", [] { return std::string(); });
    EXPECT_TRUE(reports.empty());
    saved_values::check("a value", [] { return std::string("1 is now 2"); });
    EXPECT_EQ(reports, std::vector<std::string>{"stale saved value: a value: 1 is now 2"});
}

TEST_F(SavedValueCheck, ComputesNothingWhenOff)
{
    saved_values::set_enabled(false);
    saved_values::check("a value", []
                        {
        ADD_FAILURE() << "computed";
        return std::string("different"); });
    EXPECT_TRUE(reports.empty());
}

TEST(SavedValueCheckDeathTest, AbortsWithoutAHandler)
{
    EXPECT_DEATH(
        {
            saved_values::set_failure_handler(nullptr);
            saved_values::set_enabled(true);
            saved_values::check("a value", [] { return std::string("1 is now 2"); });
        },
        "stale saved value: a value: 1 is now 2");
}

// ctest turns the checks on (cmake/check_saved_values.cmake).
TEST(SavedValueCheckMode, FollowsTheEnvironment)
{
    const char *value = std::getenv("LE_CHECK_SAVED_VALUES");
    EXPECT_EQ(saved_values::enabled(), value && *value && std::string(value) != "0");
}

// Each saved value is checked where it's read: changed behind its back,
// it is reported.
TEST_F(SavedValueCheck, ConnectivityLeftBehindIsReported)
{
    Session session;
    DesignId top;
    PinId pin;
    NetId b;
    {
        WriteView view = session.write();
        const LibraryId library = view.create_library({.name = "lib"}).value();
        const DesignId cell = view.create_design({.library = library, .name = "CELL"}).value();
        top = view.create_design({.library = library, .name = "TOP"}).value();
        const SchematicId schematic = view.create_schematic({.design = top}).value();
        const NetId a = view.create_net({.schematic = schematic, .name = "a"}).value();
        b = view.create_net({.schematic = schematic, .name = "b"}).value();
        const InstanceId u = view.create_instance({.schematic = schematic, .name = "u", .reference_design = cell}).value();
        pin = view.create_pin({.instance = u, .name = "A", .net = a}).value();
    }
    ASSERT_TRUE(session.read().connectivity(top));
    ASSERT_TRUE(session.read().connectivity(top));
    EXPECT_TRUE(reports.empty());

    session.write().unrecorded_root().get_pin(pin)->net = b; // not in the change log
    ASSERT_TRUE(session.read().connectivity(top));
    EXPECT_EQ(reports, std::vector<std::string>{"stale saved value: a Design's connectivity: leaf pin 0 is on another net"});
}

TEST_F(SavedValueCheck, InstancePathsLeftBehindAreReported)
{
    Session session;
    WriteView view = session.write();
    const LibraryId library = view.create_library({.name = "lib"}).value();
    const DesignId mid = view.create_design({.library = library, .name = "MID"}).value();
    const NetId net = view.create_net({.schematic = view.create_schematic({.design = mid}).value(), .name = "n"}).value();
    const DesignId top = view.create_design({.library = library, .name = "TOP"}).value();
    const SchematicId top_s = view.create_schematic({.design = top}).value();
    const InstanceId u = view.create_instance({.schematic = top_s, .name = "u", .reference_design = mid}).value();
    ASSERT_TRUE(view.set_current_schematic(top_s));
    EXPECT_EQ(view.format_token(net), "net:u/n");
    EXPECT_EQ(view.format_token(net), "net:u/n");
    EXPECT_TRUE(reports.empty());

    view.unrecorded_root().get_instance(u)->name = "v"; // the version moves when the view ends
    (void)view.format_token(net);
    ASSERT_EQ(reports.size(), 1u);
    EXPECT_NE(reports[0].find("the Instance path to each Schematic"), std::string::npos);
}

#endif
