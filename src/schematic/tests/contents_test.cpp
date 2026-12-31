#include "../contents.hpp"
#include "netlist.hpp"

#include <gtest/gtest.h>

using namespace le;
using namespace le::schematic;
using le::schematic::test::TwoLevels;

TEST(SchematicContents, AddAllShowsTheTopLevelOnly)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add_all(design.root);
    EXPECT_EQ(contents.instances({}).size(), 2u);
    EXPECT_EQ(contents.ports().size(), 2u);
    EXPECT_FALSE(contents.is_open({design.block, {}}));
}

TEST(SchematicContents, AddingSomethingInsideABlockOpensIt)
{
    TwoLevels design;
    Contents contents(design.top);
    contents.add({design.second, {{design.block}}});
    EXPECT_TRUE(contents.shows({design.block, {}}));
    EXPECT_TRUE(contents.is_open({design.block, {}}));
    EXPECT_TRUE(contents.shows({design.second, {{design.block}}}));
    EXPECT_FALSE(contents.shows({design.first, {{design.block}}}));
}

TEST(SchematicContents, OpenShowsAllAndReopenWhatWasShown)
{
    TwoLevels design;
    Contents contents(design.top);
    const OccurrenceOf<InstanceId> block{design.block, {}};
    ASSERT_TRUE(contents.open(design.root, block));
    EXPECT_EQ(contents.instances({{design.block}}).size(), 2u);
    contents.remove(OccurrenceOf<InstanceId>{design.first, {{design.block}}});
    contents.close(block);
    EXPECT_TRUE(contents.shows(block));
    EXPECT_FALSE(contents.shows({design.second, {{design.block}}}));
    ASSERT_TRUE(contents.open(design.root, block));
    EXPECT_TRUE(contents.shows({design.second, {{design.block}}}));
    EXPECT_FALSE(contents.shows({design.first, {{design.block}}}));
}

TEST(SchematicContents, ACellDoesNotOpen)
{
    TwoLevels design;
    Contents contents(design.top);
    EXPECT_FALSE(contents.open(design.root, {design.last, {}}));
    EXPECT_FALSE(contents.open(design.root, {InstanceId{}, {}}));
    EXPECT_EQ(contents, Contents(design.top));
}

TEST(SchematicContents, RemovingABlockForgetsItsInsideAndNoOther)
{
    TwoLevels design;
    const InstanceId other = design.place(design.top, design.pair, "other", {});
    Contents contents(design.top);
    contents.open(design.root, {design.block, {}});
    contents.open(design.root, {other, {}});
    contents.remove(OccurrenceOf<InstanceId>{design.block, {}});
    EXPECT_FALSE(contents.shows({design.block, {}}));
    EXPECT_FALSE(contents.is_open({design.block, {}}));
    EXPECT_TRUE(contents.instances({{design.block}}).empty());
    EXPECT_TRUE(contents.is_open({other, {}}));
    EXPECT_EQ(contents.instances({{other}}).size(), 2u);
    contents.remove(OccurrenceOf<InstanceId>{other, {}});
    EXPECT_EQ(contents, Contents(design.top));
}
