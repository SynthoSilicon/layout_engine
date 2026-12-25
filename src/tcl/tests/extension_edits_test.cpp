// What an extension's mutation listener keeps, read by commands in the same
// typed line as the edits it follows. It calls the shim's functions, as
// le_tcl_procs.tcl's rollback traces do, so that the test can register an
// extension of its own.

#include "le_tcl_shim.hpp"
#include "views.hpp"

#include <le/extension.hpp>

#include <gtest/gtest.h>

#include <string>

using namespace le;

namespace
{
    constexpr int kCoreCommand = 0, kCoreRead = 1, kExtensionCommand = 2;

    struct Changes
    {
        int64_t count = 0;
        int calls = 0;
    };

    void count_changes(ext::ExtensionContext &ctx, const ext::MutationEvent &event)
    {
        ctx.with_data<Changes>(
            [&](Changes &changes)
            {
                changes.count += static_cast<int64_t>(event.changes.size());
                ++changes.calls;
            });
    }

    class ExtensionEdits : public ::testing::Test
    {
    protected:
        ExtensionEdits() : ctx(session.handle(), "edits_test")
        {
            static const bool registered = []
            {
                ext::Registry &registry = ext::registry();
                registry.add(ext::ExtensionInfo{.name = "edits_test", .version = "1", .prefix = "EditsTest"});
                registry.add_mutation_listener(&count_changes);
                return registry.add_property<LibraryId>({.name = "edits_test_changes", .description = "How many changes it was told of"},
                                                        [](ext::ExtensionContext &ctx, const ReadView &, LibraryId) -> ext::ComputedValue
                                                        { return ctx.with_data<Changes>([](const Changes &changes) { return changes.count; }); });
            }();
            EXPECT_TRUE(registered);
            set_session_handle(reinterpret_cast<uintptr_t>(session.handle()));
        }
        ~ExtensionEdits() override { set_session_handle(0); }

        void create(const char *name)
        {
            const long long scope = command_scope_begin("create_library", kCoreCommand);
            session.write().create_library({.name = name}).value();
            command_scope_end(scope, 1);
        }
        Changes told()
        {
            return ctx.with_data<Changes>([](const Changes &changes) { return changes; });
        }

        Session session;
        ext::ExtensionContext ctx;
    };
}

TEST_F(ExtensionEdits, AComputedPropertyReadInTheSameLineIsUpToDate)
{
    begin_command("create_library a; create_library b; get_properties library:a .edits_test_changes");
    create("a");
    create("b");
    EXPECT_EQ(told().calls, 0) << "a loop of edits is one call";
    const long long scope = command_scope_begin("get_properties", kCoreRead);
    EXPECT_STREQ(library_property_path("library:a", ".edits_test_changes"), "2");
    command_scope_end(scope, 1);
    EXPECT_EQ(told().calls, 1);
    end_command(1);
    EXPECT_EQ(told().calls, 1);
}

TEST_F(ExtensionEdits, AnExtensionsCommandStartsWithItsStateUpToDate)
{
    begin_command("create_library a; edits_command");
    create("a");
    const long long scope = command_scope_begin("edits_command", kExtensionCommand);
    EXPECT_EQ(told().count, 1);
    command_scope_end(scope, 1);
    end_command(1);
}

TEST_F(ExtensionEdits, OutsideATypedLineACommandSeesItsOwnEdits)
{
    const long long scope = command_scope_begin("edits_command", kExtensionCommand);
    session.write().create_library({.name = "a"}).value();
    ctx.read();
    EXPECT_EQ(told().count, 1);
    command_scope_end(scope, 1);
    EXPECT_EQ(told().calls, 1);
}
