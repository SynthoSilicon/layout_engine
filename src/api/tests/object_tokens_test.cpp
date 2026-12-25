#include "object_tokens.hpp"
#include "views.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

// Resolving the object tokens Tcl commands take, through ReadView and
// WriteView::resolve_token.

namespace
{
    // Libraries lib (LEAF, MID, TOP) and other (TOP again). TOP's
    // Schematic is current, holding Net VDD and Instance u_mid of MID,
    // whose Schematic holds Net n3 and Instance u_leaf. TOP's Layout is
    // current, with Placement u_mid and Route VDD. Technology with
    // Layer M1.
    struct TokenFixture : public ::testing::Test
    {
        void SetUp() override
        {
            le::WriteView view = session.write();
            le::Root &root = view.unrecorded_root();
            const le::TechnologyId technology = root.create_technology({});
            m1 = root.create_layer({.technology = technology, .name = "M1", .type = "ROUTING"});
            const le::LibraryId lib = root.create_library({.name = "lib"});
            const le::LibraryId other = root.create_library({.name = "other"});
            const le::DesignId leaf = root.create_design({.library = lib, .name = "LEAF"});
            const le::DesignId mid = root.create_design({.library = lib, .name = "MID"});
            top = root.create_design({.library = lib, .name = "TOP"});
            other_top = root.create_design({.library = other, .name = "TOP"});
            mid_design = mid;
            top_schematic = root.create_schematic({.design = top});
            const le::SchematicId mid_schematic = root.create_schematic({.design = mid});
            vdd = root.create_net({.schematic = top_schematic, .name = "VDD"});
            u_mid = root.create_instance({.schematic = top_schematic, .name = "u_mid", .reference_design = mid});
            n3 = root.create_net({.schematic = mid_schematic, .name = "n3"});
            u_leaf = root.create_instance({.schematic = mid_schematic, .name = "u_leaf", .reference_design = leaf});
            pin = root.create_pin({.instance = u_leaf, .name = "A", .net = n3});
            layout = root.create_layout({.design = top});
            placement = root.create_placement({.layout = layout, .name = "u_mid", .instance = u_mid});
            route = root.create_route({.layout = layout, .name = "VDD", .net = vdd});
            ASSERT_TRUE(view.set_current_schematic(top_schematic));
            ASSERT_TRUE(view.set_current_layout(layout));
        }

        // `id`'s token, as the Tcl commands format it.
        std::string token(const le::ObjectId &id)
        {
            const le::ReadView view = session.read();
            return le::tokens::format_token(le::tokens::lookup(view), id);
        }

        le::Session session;
        le::LayerId m1;
        le::DesignId top, other_top, mid_design;
        le::SchematicId top_schematic;
        le::NetId vdd, n3;
        le::InstanceId u_mid, u_leaf;
        le::PinId pin;
        le::LayoutId layout;
        le::PlacementId placement;
        le::RouteId route;
    };
}

TEST_F(TokenFixture, ANameWithASlashResolvesPlainOrEscapedInTheCurrentSchematic)
{
    le::InstanceId slash;
    {
        le::WriteView view = session.write();
        slash = view.unrecorded_root().create_instance({.schematic = top_schematic, .name = "u/slash"});
    }
    EXPECT_EQ(token(slash), "instance:u\\/slash");
    const le::ReadView view = session.read();
    EXPECT_EQ(view.resolve_token("instance:u/slash"), le::ObjectId(slash));
    EXPECT_EQ(view.resolve_token("instance:u\\/slash"), le::ObjectId(slash));
    EXPECT_FALSE(view.resolve_token("instance:u\\/nope"));
    EXPECT_FALSE(view.resolve_token("instance:"));
}

// A flattened netlist's names hold "/", so one can read the same as the
// path to another object.
TEST_F(TokenFixture, AFlatNameAndAPathThatReadTheSameHaveTheirOwnTokens)
{
    le::InstanceId flat;
    le::NetId flat_net, backslash_net;
    le::PinId nested_pin, flat_pin, slash_pin;
    {
        le::WriteView view = session.write();
        le::Root &root = view.unrecorded_root();
        flat = root.create_instance({.schematic = top_schematic, .name = "u_mid/u_leaf"});
        flat_net = root.create_net({.schematic = top_schematic, .name = "u_mid/n3"});
        backslash_net = root.create_net({.schematic = top_schematic, .name = "a\\b"});
        nested_pin = root.create_pin({.instance = u_leaf, .name = "Z"});
        flat_pin = root.create_pin({.instance = flat, .name = "Z"});
        slash_pin = root.create_pin({.instance = u_mid, .name = "u_leaf/Z"});
    }
    const std::vector<std::pair<le::ObjectId, std::string>> expected = {
        {u_leaf, "instance:u_mid/u_leaf"},   {flat, "instance:u_mid\\/u_leaf"},     {n3, "net:u_mid/n3"},
        {flat_net, "net:u_mid\\/n3"},        {backslash_net, "net:a\\\\b"},         {nested_pin, "pin:u_mid/u_leaf/Z"},
        {flat_pin, "pin:u_mid\\/u_leaf/Z"}, {slash_pin, "pin:u_mid/u_leaf\\/Z"},
    };
    for (const auto &[id, text] : expected)
    {
        EXPECT_EQ(token(id), text);
        EXPECT_EQ(session.read().resolve_token(text), id) << text;
    }
    EXPECT_EQ(session.read().resolve_token("net:a\\b"), le::ObjectId(backslash_net)) << "typed as it is, with no `ab` to name";
}

TEST_F(TokenFixture, FriendlyNamesResolveAsTheCommandsResolveThem)
{
    const le::ReadView view = session.read();
    EXPECT_EQ(view.resolve_token("layer:M1"), le::ObjectId(m1));
    EXPECT_EQ(view.resolve_token("net:VDD"), le::ObjectId(vdd));          // in the current Schematic
    EXPECT_EQ(view.resolve_token("net:u_mid/n3"), le::ObjectId(n3));      // by Instance path from it
    EXPECT_EQ(view.resolve_token("instance:u_mid/u_leaf"), le::ObjectId(u_leaf));
    EXPECT_EQ(view.resolve_token("placement:u_mid"), le::ObjectId(placement)); // in the current Layout
    EXPECT_EQ(view.resolve_token("design:MID"), le::ObjectId(mid_design));
    EXPECT_EQ(view.resolve_token("design:other/TOP"), le::ObjectId(other_top)); // library-qualified
    EXPECT_EQ(view.resolve_token("design:lib/TOP"), le::ObjectId(top));
}

TEST_F(TokenFixture, EveryFormattedTokenResolvesBackToItsObject)
{
    const std::vector<le::ObjectId> objects = {m1, top, other_top, mid_design, top_schematic, vdd, n3,
                                               u_mid, u_leaf, pin, layout, placement, route};
    for (const le::ObjectId &id : objects)
    {
        const std::string text = token(id);
        EXPECT_EQ(session.read().resolve_token(text), id) << text;
        EXPECT_EQ(session.write().resolve_token(text), id) << text;
    }
    EXPECT_EQ(token(n3), "net:u_mid/n3");
    EXPECT_EQ(token(other_top), "design:other/TOP");
    EXPECT_TRUE(token(pin).starts_with("pin:")) << "an unnamed class's token is numeric";
}

TEST_F(TokenFixture, ATypedResolveGivesTheTypedId)
{
    const std::string pin_token = token(pin);
    const le::ReadView view = session.read();
    EXPECT_EQ(view.resolve_token<le::NetId>("net:u_mid/n3"), n3);
    EXPECT_EQ(view.resolve_token<le::PinId>(pin_token), pin);
}

TEST_F(TokenFixture, ATypedResolveOfAnotherKindNamesBothKinds)
{
    const le::ReadView view = session.read();
    const auto wrong = view.resolve_token<le::NetId>("layer:M1");
    ASSERT_FALSE(wrong);
    EXPECT_EQ(wrong.error(), "expected a net token, got a layer token \"layer:M1\"");
    // The kind is checked before the name, so a missing layer gives the same answer.
    EXPECT_EQ(view.resolve_token<le::NetId>("layer:nope").error(), "expected a net token, got a layer token \"layer:nope\"");
    EXPECT_EQ(view.resolve_token<le::NetId>("VDD").error(), "expected a net token, got \"VDD\"");
}

TEST_F(TokenFixture, AnUnknownTokenFailsWithTheCommandsMessage)
{
    const le::ReadView view = session.read();
    EXPECT_EQ(view.resolve_token("net:GND").error(), "unknown net \"net:GND\" - expected a net:<name> token");
    EXPECT_EQ(view.resolve_token<le::NetId>("net:GND").error(), "unknown net \"net:GND\" - expected a net:<name> token");
    EXPECT_EQ(view.resolve_token("layout:12x").error(), "unknown layout \"layout:12x\" - expected a layout:<N> token");
    EXPECT_EQ(view.resolve_token("layout:").error(), "unknown layout \"layout:\" - expected a layout:<N> token");
    EXPECT_EQ(view.resolve_token("pin:u_mid/u_leaf/Z").error(), "unknown pin \"pin:u_mid/u_leaf/Z\" - expected a pin:<name> token");
    EXPECT_EQ(view.resolve_token("design:nowhere/TOP").error(), "unknown design \"design:nowhere/TOP\" - expected a design:<name> token");
    EXPECT_EQ(view.resolve_token("bogus:1").error(), "unknown object token \"bogus:1\" - expected <kind>:<name> or <kind>:<N>");
    EXPECT_EQ(view.resolve_token("").error(), "unknown object token \"\" - expected <kind>:<name> or <kind>:<N>");
}

TEST_F(TokenFixture, ANumericTokenOfADeletedObjectIsUnknown)
{
    const std::string text = token(layout);
    session.write().delete_layout(layout).value();
    EXPECT_EQ(session.read().resolve_token(text).error(), "unknown layout \"" + text + "\" - expected a layout:<N> token");
}

TEST_F(TokenFixture, NamesFollowTheCurrentSchematic)
{
    {
        le::WriteView view = session.write();
        const le::SchematicId mid = view.root().get_net(n3)->schematic;
        ASSERT_TRUE(view.set_current_schematic(mid));
    }
    const le::ReadView view = session.read();
    EXPECT_EQ(view.resolve_token("net:n3"), le::ObjectId(n3));
    EXPECT_FALSE(view.resolve_token("net:VDD")) << "VDD is in TOP, above the current Schematic";
}

// MID placed twice: a token keeps the placement its path names, and what
// its object references is named in that occurrence.
TEST_F(TokenFixture, ATokensOccurrenceNamesWhatItsObjectReferences)
{
    le::InstanceId u_mid2;
    {
        le::WriteView view = session.write();
        u_mid2 = view.unrecorded_root().create_instance({.schematic = top_schematic, .name = "u_mid2", .reference_design = mid_design});
    }
    EXPECT_EQ(token(pin), "pin:u_mid/u_leaf/A") << "with no occurrence, the shortest path";

    const le::ReadView view = session.read();
    const auto second = view.resolve_occurrence_token("pin:u_mid2/u_leaf/A");
    ASSERT_TRUE(second.has_value()) << second.error();
    EXPECT_EQ(second->id, le::ObjectId(pin));
    EXPECT_EQ(second->occurrence.path, std::vector<le::InstanceId>{u_mid2});
    EXPECT_EQ(view.format_token(n3, second->occurrence), "net:u_mid2/n3");
    EXPECT_EQ(view.format_token(vdd, second->occurrence), "net:VDD") << "an object above the occurrence";
    EXPECT_EQ(view.property(pin, ".net", second->occurrence).value()->string_value, "net:u_mid2/n3");
    EXPECT_EQ(view.property(pin, ".full_name", second->occurrence).value()->string_value, "u_mid2/u_leaf/A");
    EXPECT_EQ(view.property(pin, ".full_name").value()->string_value, "u_mid/u_leaf/A");

    const auto top_level = view.resolve_occurrence_token("net:VDD");
    ASSERT_TRUE(top_level.has_value());
    EXPECT_TRUE(top_level->occurrence.empty());

    const auto found = view.get_net_occurrences_by_path({}, "*/n3");
    ASSERT_TRUE(found.has_value()) << found.error();
    const std::vector<le::OccurrenceOf<le::NetId>> expected{{n3, {{u_mid}}}, {n3, {{u_mid2}}}};
    EXPECT_EQ(*found, expected);
    EXPECT_EQ(view.get_nets_by_path({}, "*/n3").value(), std::vector<le::NetId>{n3}) << "the definition search finds it once";

    // A .full_name filter sees each candidate's own occurrence.
    const auto filtered = view.get_net_occurrences_by_path({}, "*/n3", ".full_name =~ u_mid2/*");
    ASSERT_TRUE(filtered.has_value()) << filtered.error();
    EXPECT_EQ(*filtered, (std::vector<le::OccurrenceOf<le::NetId>>{{n3, {{u_mid2}}}}));
    le::PinQuery query{.of_instance = u_leaf, .filter = ".full_name == u_mid2/u_leaf/A", .occurrence = second->occurrence};
    EXPECT_EQ(view.get_pins(query).value(), std::vector<le::PinId>{pin});
    query.occurrence = {};
    EXPECT_TRUE(view.get_pins(query).value().empty()) << "without the occurrence its full_name is u_mid/u_leaf/A";
}

// A new database at a closed one's address, with as many edits, isn't
// mistaken for it.
TEST(ObjectTokens, InstancePathsAreNotKeptForAnotherDatabaseAtTheSameAddress)
{
    std::optional<le::Root> root;
    const auto net_token = [&](const std::string &instance)
    {
        root.emplace();
        const le::LibraryId lib = root->create_library({.name = "lib"});
        const le::DesignId mid = root->create_design({.library = lib, .name = "MID"});
        const le::SchematicId top = root->create_schematic({.design = root->create_design({.library = lib, .name = "TOP"})});
        const le::SchematicId inside = root->create_schematic({.design = mid});
        root->create_instance({.schematic = top, .name = instance, .reference_design = mid});
        const le::NetId net = root->create_net({.schematic = inside, .name = "n"});
        return le::tokens::format_token(le::tokens::Lookup{*root, {}, {}, top}, net);
    };
    EXPECT_EQ(net_token("u0"), "net:u0/n");
    EXPECT_EQ(net_token("u1"), "net:u1/n");
}
