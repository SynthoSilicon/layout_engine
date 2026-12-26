#include "../database.hpp"
#include "../filter.hpp"
#include <gtest/gtest.h>

using namespace le;

namespace
{
    template <typename RootT, typename IdT, typename DataT>
    bool matches(std::string_view text, const RootT &root, IdT id, const DataT &data)
    {
        auto expr = parse_filter_expression(text);
        if (!expr)
            ADD_FAILURE() << "parse_filter_expression(\"" << text << "\") failed: " << expr.error();
        return evaluate_filter(*expr, root, id, data);
    }
}

TEST(FilterExpression, ParsesAndEvaluatesEqualityOnAStringLeaf)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".name == M1", root, layer_id, *data));
    EXPECT_FALSE(matches(".name == M2", root, layer_id, *data));
    EXPECT_TRUE(matches(".name != M2", root, layer_id, *data));
}

TEST(FilterExpression, GlobOperatorMatchesTclStyleWildcards)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".name =~ M*", root, layer_id, *data));
    EXPECT_TRUE(matches(".name =~ M?", root, layer_id, *data));
    EXPECT_FALSE(matches(".name =~ V*", root, layer_id, *data));
}

TEST(FilterExpression, NumericComparisonOperatorsWorkOnADoubleLeaf)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    const TechnologyData *data = root.get_technology(tech_id);

    EXPECT_TRUE(matches(".database_units_microns == 2000", root, tech_id, *data));
    EXPECT_TRUE(matches(".database_units_microns >= 2000", root, tech_id, *data));
    EXPECT_TRUE(matches(".database_units_microns > 1000", root, tech_id, *data));
    EXPECT_FALSE(matches(".database_units_microns > 2000", root, tech_id, *data));
    EXPECT_TRUE(matches(".database_units_microns <= 2000", root, tech_id, *data));
    // A non-numeric literal against a numeric field never matches, rather than erroring.
    EXPECT_FALSE(matches(".database_units_microns == abc", root, tech_id, *data));
}

TEST(FilterExpression, AndRequiresBothSidesOrRequiresEitherSide)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".name == M1 && .type == ROUTING", root, layer_id, *data));
    EXPECT_FALSE(matches(".name == M1 && .type == CUT", root, layer_id, *data));
    EXPECT_TRUE(matches(".name == M9 || .type == ROUTING", root, layer_id, *data));
    EXPECT_FALSE(matches(".name == M9 || .type == CUT", root, layer_id, *data));
}

TEST(FilterExpression, ParenthesesOverrideDefaultAndBeforeOrPrecedence)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    // Without parens, && binds tighter than ||: M9==false OR (M1==true AND
    // CUT==false) -> OR(false, false) -> false.
    EXPECT_FALSE(matches(".name == M9 || .name == M1 && .type == CUT", root, layer_id, *data));
    // Parens force the OR to be evaluated first instead: (M9 || M1)==true
    // AND ROUTING==true -> true.
    EXPECT_TRUE(matches("(.name == M9 || .name == M1) && .type == ROUTING", root, layer_id, *data));
}

TEST(FilterExpression, SingleHopResolvesParentField)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".technology.database_units_microns == 2000", root, layer_id, *data));
    EXPECT_FALSE(matches(".technology.database_units_microns == 1000", root, layer_id, *data));
}

TEST(FilterExpression, SingleHopResolvesExistentialListField)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
    LayerId m4 = root.create_layer(LayerData{.technology = technology_id, .name = "M4", .type = "ROUTING"});

    ObstructionId obstruction_id = root.create_obstruction(ObstructionData{.abstract = abstract_id});
    root.create_shape(ShapeData{.owner = le::ShapeOwner::obstruction(obstruction_id), .layer = m4});
    const ObstructionData *data = root.get_obstruction(obstruction_id);

    EXPECT_TRUE(matches(".shapes.layer.name == M4", root, obstruction_id, *data));
    EXPECT_FALSE(matches(".shapes.layer.name == M9", root, obstruction_id, *data));
}

TEST(FilterExpression, TwoHopChainResolvesAcrossTwoParentLinks)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    ObstructionId obstruction_id = root.create_obstruction(ObstructionData{.abstract = abstract_id});
    const ObstructionData *data = root.get_obstruction(obstruction_id);

    EXPECT_TRUE(matches(".abstract.design.name == CELL", root, obstruction_id, *data));
    EXPECT_FALSE(matches(".abstract.design.name == NOT_CELL", root, obstruction_id, *data));
}

TEST(FilterExpression, MatchesUpdatesMdItem15SExampleShape)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TerminalId terminal_id = root.create_terminal(TerminalData{.abstract = abstract_id, .name = "IN0"});
    TerminalPortId port_id = root.create_terminal_port(TerminalPortData{.terminal = terminal_id});
    TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
    LayerId m4 = root.create_layer(LayerData{.technology = technology_id, .name = "M4", .type = "ROUTING"});
    root.create_shape(ShapeData{.owner = le::ShapeOwner::terminal_port(port_id), .layer = m4});
    const TerminalPortData *data = root.get_terminal_port(port_id);

    EXPECT_TRUE(matches(".terminal.name =~ IN* && .shapes.layer.name == M4", root, port_id, *data));
    EXPECT_FALSE(matches(".terminal.name =~ OUT* && .shapes.layer.name == M4", root, port_id, *data));
}

TEST(FilterExpression, SearchIntegratesWithRootSearchX)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId m1 = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    LayerId m2 = root.create_layer(LayerData{.technology = tech_id, .name = "M2", .type = "ROUTING"});
    root.create_layer(LayerData{.technology = tech_id, .name = "V1", .type = "CUT"});

    auto expr = parse_filter_expression(".type == ROUTING");
    ASSERT_TRUE(expr.has_value());

    std::vector<LayerId> results = root.search_layer([&](const Root &r, LayerId id, const LayerData &d)
                                                       { return evaluate_filter(*expr, r, id, d); });

    EXPECT_EQ(results.size(), 2u);
    EXPECT_NE(std::find(results.begin(), results.end(), m1), results.end());
    EXPECT_NE(std::find(results.begin(), results.end(), m2), results.end());
}

TEST(FilterExpression, ParseErrorsAreReportedNotThrown)
{
    EXPECT_FALSE(parse_filter_expression("").has_value());
    EXPECT_FALSE(parse_filter_expression(".name ==").has_value());
    EXPECT_FALSE(parse_filter_expression("name == M1").has_value());
    EXPECT_FALSE(parse_filter_expression(".name @@ M1").has_value());
    EXPECT_FALSE(parse_filter_expression(".name == M1 &&").has_value());
    EXPECT_FALSE(parse_filter_expression("(.name == M1").has_value());
    EXPECT_FALSE(parse_filter_expression(".name == \"unterminated").has_value());
    EXPECT_FALSE(parse_filter_expression(".name == {unterminated").has_value());
}

TEST(FilterExpression, QuotedLiteralsAllowValuesContainingSpaces)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M 1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".name == \"M 1\"", root, layer_id, *data));
    EXPECT_TRUE(matches(".name == 'M 1'", root, layer_id, *data));
    EXPECT_TRUE(matches(".name == {M 1}", root, layer_id, *data));
}

TEST(FilterExpression, EmptyBracesAreTheEmptyStringLikeEmptyQuotes)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId typed = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    LayerId untyped = root.create_layer(LayerData{.technology = tech_id, .name = "M2"});

    for (std::string_view empty : {R"({})", R"("")", R"('')"})
    {
        const std::string eq = ".type == " + std::string(empty);
        const std::string ne = ".type != " + std::string(empty);
        EXPECT_FALSE(matches(eq, root, typed, *root.get_layer(typed))) << eq;
        EXPECT_TRUE(matches(ne, root, typed, *root.get_layer(typed))) << ne;
        EXPECT_TRUE(matches(eq, root, untyped, *root.get_layer(untyped))) << eq;
        EXPECT_FALSE(matches(ne, root, untyped, *root.get_layer(untyped))) << ne;
    }
}

TEST(FilterExpression, BracedLiteralsNestLikeTclWords)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "a{b}c", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_TRUE(matches(".name == {a{b}c} && .type == ROUTING", root, layer_id, *data));
    EXPECT_FALSE(parse_filter_expression(".name == {a{b}").has_value());
}

TEST(FilterExpression, UnknownFieldOrHopNeverMatchesRatherThanErroring)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_FALSE(matches(".does_not_exist == M1", root, layer_id, *data));
    EXPECT_FALSE(matches(".bogus_hop.name == M1", root, layer_id, *data));
}

TEST(FilterExpression, ALexerErrorAfterAValidTermFailsTheWholeExpression)
{
    // Each of these is a valid term followed by text the lexer rejects.
    const auto unterminated = parse_filter_expression(R"((.name == M1) "oops)");
    ASSERT_FALSE(unterminated.has_value());
    EXPECT_NE(unterminated.error().find("unterminated"), std::string::npos) << unterminated.error();

    const auto single_and = parse_filter_expression("(.name == M1) & .type == ROUTING");
    ASSERT_FALSE(single_and.has_value());
    EXPECT_EQ(single_and.error(), "single '&' - use '&&'");

    const auto single_or = parse_filter_expression(".name == M1 | .name == M2");
    ASSERT_FALSE(single_or.has_value());
    EXPECT_EQ(single_or.error(), "single '|' - use '||'");

    EXPECT_TRUE(parse_filter_expression("(.name == M1) && .type == ROUTING").has_value());
}

// A physical quantity (an SI double tagged with its unit) compares in the
// user units -filter is given.
TEST(FilterUnits, ComparesAPhysicalQuantityInUserUnits)
{
    const PropertyValue delay = PropertyValue::make_double("delay", 1.5e-9, PropertyValue::Unit::TIME);
    EXPECT_TRUE(filter_detail::compare_property_value(delay, FilterOp::Lt, "2", FilterUnits{}));
    UserUnits ps;
    ps.time = 1e-12;
    EXPECT_FALSE(filter_detail::compare_property_value(delay, FilterOp::Lt, "2", FilterUnits(0.0, ps)));
    EXPECT_TRUE(filter_detail::compare_property_value(delay, FilterOp::Eq, "1500", FilterUnits(1000.0, ps)));
}

TEST(FilterExpression, NotNegatesTheUnaryAfterIt)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);

    EXPECT_FALSE(matches("!.name == M1", root, layer_id, *data));
    EXPECT_TRUE(matches("!.name == M2", root, layer_id, *data));
    EXPECT_TRUE(matches("! (.name == M2 || .type == CUT)", root, layer_id, *data));
    EXPECT_TRUE(matches("!!.name == M1", root, layer_id, *data));
    EXPECT_TRUE(matches("!.name == M2 && .type == ROUTING", root, layer_id, *data));
    // Before anything but '.', '(' or '!', a '!' starts a bareword literal.
    EXPECT_TRUE(matches(".name != !M1", root, layer_id, *data));
    EXPECT_FALSE(parse_filter_expression("!").has_value());
    EXPECT_FALSE(parse_filter_expression("!M1").has_value());
}

TEST(FilterExpression, ABarePathIsAComparisonWithTrue)
{
    auto bare = parse_filter_expression(".is_special");
    ASSERT_TRUE(bare.has_value()) << bare.error();
    EXPECT_EQ(bare->kind, FilterExpr::Kind::Comparison);
    EXPECT_TRUE(bare->bare);
    EXPECT_EQ(bare->op, FilterOp::Eq);
    EXPECT_EQ(bare->literal, "true");

    auto combined = parse_filter_expression("(.a.b && !.c) || .d == x");
    ASSERT_TRUE(combined.has_value()) << combined.error();
    ASSERT_EQ(combined->kind, FilterExpr::Kind::Or);
    const FilterExpr &group = combined->children[0];
    ASSERT_EQ(group.kind, FilterExpr::Kind::And);
    EXPECT_EQ(group.children[0].path, (std::vector<std::string>{"a", "b"}));
    EXPECT_TRUE(group.children[0].bare);
    ASSERT_EQ(group.children[1].kind, FilterExpr::Kind::Not);
    EXPECT_TRUE(group.children[1].children[0].bare);
    EXPECT_FALSE(combined->children[1].bare);

    EXPECT_FALSE(parse_filter_expression(".is_special M1").has_value());
}

TEST(FilterExpression, AnUnsetOptionalFieldEqualsOnlyTheEmptyLiteral)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
    const TechnologyData *data = root.get_technology(tech_id);

    EXPECT_FALSE(matches(".manufacturing_grid == 0", root, tech_id, *data));
    EXPECT_TRUE(matches(".manufacturing_grid == {}", root, tech_id, *data));
    EXPECT_TRUE(matches(".manufacturing_grid != 0", root, tech_id, *data));
    EXPECT_FALSE(matches(".manufacturing_grid != {}", root, tech_id, *data));
    EXPECT_FALSE(matches(".manufacturing_grid < 1", root, tech_id, *data));
    EXPECT_FALSE(matches(".manufacturing_grid >= 0", root, tech_id, *data));

    const TechnologyId zero_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0, .manufacturing_grid = 0.0});
    const TechnologyData *zero = root.get_technology(zero_id);
    EXPECT_TRUE(matches(".manufacturing_grid == 0", root, zero_id, *zero));
    EXPECT_FALSE(matches(".manufacturing_grid == {}", root, zero_id, *zero));
}

TEST(FilterUnits, AnUnsetValueIsEmpty)
{
    const PropertyValue unset = PropertyValue::make_none("load");
    EXPECT_FALSE(unset.has_value());
    EXPECT_EQ(format_property_text(unset), "");
    EXPECT_TRUE(filter_detail::compare_property_value(unset, FilterOp::Eq, "", FilterUnits{}));
    EXPECT_FALSE(filter_detail::compare_property_value(unset, FilterOp::Eq, "0", FilterUnits{}));
    EXPECT_TRUE(filter_detail::compare_property_value(unset, FilterOp::Glob, "*", FilterUnits{}));
    EXPECT_FALSE(filter_detail::compare_property_value(unset, FilterOp::Gt, "-1", FilterUnits{}));
}

TEST(FilterUnits, ABoolComparesWithTrueFalseOneAndZero)
{
    const auto compares = [](bool actual, FilterOp op, const char *literal)
    { return filter_detail::compare_property_value(PropertyValue::make_bool("flag", actual), op, literal, FilterUnits{}); };
    for (const char *literal : {"true", "TRUE", "1"})
    {
        EXPECT_TRUE(compares(true, FilterOp::Eq, literal)) << literal;
        EXPECT_FALSE(compares(false, FilterOp::Eq, literal)) << literal;
        EXPECT_TRUE(compares(false, FilterOp::Ne, literal)) << literal;
    }
    for (const char *literal : {"false", "False", "0"})
    {
        EXPECT_TRUE(compares(false, FilterOp::Eq, literal)) << literal;
        EXPECT_FALSE(compares(true, FilterOp::Eq, literal)) << literal;
        EXPECT_FALSE(compares(false, FilterOp::Ne, literal)) << literal;
    }
    EXPECT_FALSE(compares(true, FilterOp::Eq, "yes"));
    EXPECT_FALSE(compares(true, FilterOp::Ne, "yes"));
    EXPECT_FALSE(compares(false, FilterOp::Eq, ""));
    EXPECT_FALSE(compares(false, FilterOp::Lt, "true"));
}
