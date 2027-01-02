#include "../database.hpp"
#include "../library_helpers.hpp"
#include <algorithm>
#include <gtest/gtest.h>

using namespace le;

TEST(Database, CreateAndGetTechnology)
{
    Root root;
    TechnologyId id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});

    const TechnologyData *data = root.get_technology(id);
    ASSERT_NE(data, nullptr);
    EXPECT_DOUBLE_EQ(data->database_units_microns, 2000.0);
}

TEST(Database, LayerIndexedByParentAndName)
{
    Root root;
    TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{
        .technology = technology_id,
        .name = "M1",
        .type = "ROUTING",
    });

    EXPECT_EQ(root.get_technology_layers(technology_id), std::vector<LayerId>{layer_id});
    EXPECT_EQ(root.get_layer_by_name("M1"), layer_id);
    EXPECT_EQ(root.get_layer_by_name("does-not-exist"), LayerId{});
}

TEST(Database, UpdateLibraryRenameMovesTheGlobalNameIndex)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "lib"});

    ASSERT_TRUE(root.update_library(library, std::string("renamed")));

    EXPECT_EQ(root.get_library_by_name("renamed"), library);
    EXPECT_EQ(root.get_library_by_name("lib"), LibraryId{});
}

TEST(Database, GloballyIndexedNamesAreUnique)
{
    Root root;
    const LibraryId first = root.create_library(LibraryData{.name = "lib"});
    const LibraryId other = root.create_library(LibraryData{.name = "other"});

    EXPECT_FALSE(root.create_library(LibraryData{.name = "lib"}).valid());
    EXPECT_FALSE(root.update_library(other, std::string("lib")));
    EXPECT_EQ(root.get_library(other)->name, "other");
    EXPECT_EQ(root.get_library_by_name("lib"), first);
    EXPECT_EQ(root.get_library_by_name("other"), other);
    EXPECT_EQ(root.get_library_size(), 2u);

    // Renaming to its own name is a no-op, not a clash.
    EXPECT_TRUE(root.update_library(first, std::string("lib")));
}

TEST(Database, DesignNamesAreUniquePerLibrary)
{
    Root root;
    const LibraryId lib_a = root.create_library(LibraryData{.name = "a"});
    const LibraryId lib_b = root.create_library(LibraryData{.name = "b"});
    const DesignId inv_a = root.create_design(DesignData{.library = lib_a, .name = "INV"});
    const DesignId inv_b = root.create_design(DesignData{.library = lib_b, .name = "INV"});

    ASSERT_TRUE(inv_a.valid());
    ASSERT_TRUE(inv_b.valid());
    EXPECT_FALSE(root.create_design(DesignData{.library = lib_a, .name = "INV"}).valid());
    EXPECT_EQ(root.get_design_by_name(lib_a, "INV"), inv_a);
    EXPECT_EQ(root.get_design_by_name(lib_b, "INV"), inv_b);

    // Deleting one leaves the other findable.
    ASSERT_TRUE(root.delete_design(inv_a));
    EXPECT_EQ(root.get_design_by_name(lib_b, "INV"), inv_b);
}

TEST(Database, RebuildIndexesReportsADuplicateGlobalName)
{
    Root root;
    root.create_library(LibraryData{.name = "lib"});
    const LibraryId other = root.create_library(LibraryData{.name = "other"});
    root.get_library(other)->name = "lib"; // what an older file could hold

    const std::vector<std::string> problems = root.rebuild_indexes();
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_NE(problems.front().find("duplicate name"), std::string::npos) << problems.front();
}

TEST(Database, UpdateOnADeletedIdReturnsFalse)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "lib"});
    ASSERT_TRUE(root.delete_library(library));

    EXPECT_FALSE(root.update_library(library, std::string("renamed")));
    EXPECT_FALSE(root.get_library_by_name("renamed").valid());
}

// Two Libraries, each with a Design: reparent and rename checks.
struct TwoLibraries : ::testing::Test
{
    Root root;
    LibraryId a = root.create_library(LibraryData{.name = "a"});
    LibraryId b = root.create_library(LibraryData{.name = "b"});
    DesignId p = root.create_design(DesignData{.library = a, .name = "p"});
    DesignId q = root.create_design(DesignData{.library = b, .name = "q"});

    void expect_unchanged()
    {
        EXPECT_EQ(root.get_design(p)->library, a);
        EXPECT_EQ(root.get_design(p)->name, "p");
        EXPECT_EQ(root.get_library_designs(a), std::vector<DesignId>{p});
        EXPECT_EQ(root.get_library_designs(b), std::vector<DesignId>{q});
        EXPECT_EQ(root.get_design_by_name(a, "p"), p);
        EXPECT_EQ(root.get_design_by_name(b, "q"), q);
        EXPECT_FALSE(root.get_design_by_name(b, "p").valid());
    }
};

TEST_F(TwoLibraries, AReparentOntoATakenNameChangesNothing)
{
    const uint64_t log_end = root.change_log().end_sequence();
    EXPECT_FALSE(root.update_design(p, b, std::nullopt, std::string("q")));
    expect_unchanged();
    EXPECT_EQ(root.change_log().end_sequence(), log_end);
}

TEST_F(TwoLibraries, AReparentWhoseOldNameIsTakenThereButNewNameIsFreeSucceeds)
{
    root.update_design(q, LibraryId{}, std::nullopt, std::string("p")); // b now holds a "p"
    const DesignId other = root.get_design_by_name(b, "p");

    ASSERT_TRUE(root.update_design(p, b, std::nullopt, std::string("fresh")));
    EXPECT_EQ(root.get_design(p)->library, b);
    EXPECT_TRUE(root.get_library_designs(a).empty());
    EXPECT_EQ(root.get_library_designs(b), (std::vector<DesignId>{other, p}));
    EXPECT_EQ(root.get_design_by_name(b, "fresh"), p);
    EXPECT_EQ(root.get_design_by_name(b, "p"), other);
    EXPECT_FALSE(root.get_design_by_name(a, "p").valid());
}

TEST_F(TwoLibraries, ARenameOntoASiblingsNameChangesNothing)
{
    const DesignId sibling = root.create_design(DesignData{.library = a, .name = "s"});
    EXPECT_FALSE(root.update_design(p, LibraryId{}, std::nullopt, std::string("s")));
    EXPECT_EQ(root.get_design(p)->name, "p");
    EXPECT_EQ(root.get_design_by_name(a, "p"), p);
    EXPECT_EQ(root.get_design_by_name(a, "s"), sibling);
}

TEST_F(TwoLibraries, AReparentKeepingTheNameMovesItsNameIndex)
{
    ASSERT_TRUE(root.update_design(p, b, std::nullopt, std::nullopt));
    EXPECT_EQ(root.get_design_by_name(b, "p"), p);
    EXPECT_FALSE(root.get_design_by_name(a, "p").valid());
    EXPECT_EQ(root.get_library_designs(b), (std::vector<DesignId>{q, p}));
}

TEST(Database, AGlobalRenameClashLeavesEveryOtherFieldUnchanged)
{
    // A clash found after other fields were written would leave them changed.
    Root root;
    const TechnologyId technology = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
    root.create_layer(LayerData{.technology = technology, .name = "M1", .type = "ROUTING"});
    const LayerId m2 = root.create_layer(LayerData{.technology = technology, .name = "M2", .type = "ROUTING"});
    LayerData changed = *root.get_layer(m2);
    changed.name = "M1";
    changed.type = "CUT";
    EXPECT_FALSE(root.update_layer(m2, TechnologyId{}, changed.name, changed.type, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt));
    EXPECT_EQ(root.get_layer(m2)->type, "ROUTING");
    EXPECT_EQ(root.get_layer_by_name("M2"), m2);
}

TEST(Database, DeleteLayerRemovesItFromEveryIndex)
{
    Root root;
    TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = technology_id, .name = "M1", .type = "ROUTING"});

    ASSERT_TRUE(root.delete_layer(layer_id));

    EXPECT_EQ(root.get_layer(layer_id), nullptr);
    EXPECT_EQ(root.get_layer_by_name("M1"), LayerId{});
    EXPECT_TRUE(root.get_technology_layers(technology_id).empty());
    // Already deleted - a second delete (and deleting a never-created id) is a no-op, not a crash.
    EXPECT_FALSE(root.delete_layer(layer_id));
    EXPECT_FALSE(root.delete_layer(LayerId{}));
}

TEST(Database, UpdateTerminalRenameKeepsByNameIndexInSyncScopedToItsParentAbstract)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TerminalId terminal_id = root.create_terminal(TerminalData{.abstract = abstract_id, .name = "IN0", .direction = SignalDirection::INPUT});

    ASSERT_TRUE(root.update_terminal(terminal_id, AbstractId{}, std::string("IN0_RENAMED"), std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt, std::nullopt));

    EXPECT_EQ(root.get_terminal_by_name(abstract_id, "IN0"), TerminalId{});
    EXPECT_EQ(root.get_terminal_by_name(abstract_id, "IN0_RENAMED"), terminal_id);
    EXPECT_EQ(root.get_terminal(terminal_id)->name, "IN0_RENAMED");
    EXPECT_EQ(root.get_terminal(terminal_id)->direction, SignalDirection::INPUT); // untouched
}

TEST(Database, UpdateTerminalReparentMovesItBetweenAbstractsAndKeepsNameIndexInSync)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_a = root.create_design(DesignData{.library = library_id, .name = "CELL_A"});
    DesignId design_b = root.create_design(DesignData{.library = library_id, .name = "CELL_B"});
    AbstractId abstract_a = root.create_abstract(AbstractData{.design = design_a});
    AbstractId abstract_b = root.create_abstract(AbstractData{.design = design_b});
    TerminalId terminal_id = root.create_terminal(TerminalData{.abstract = abstract_a, .name = "IN0", .direction = SignalDirection::INPUT});

    ASSERT_TRUE(root.update_terminal(terminal_id, abstract_b, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt));

    EXPECT_EQ(root.get_terminal(terminal_id)->abstract, abstract_b);
    EXPECT_TRUE(root.get_abstract_terminals(abstract_a).empty());
    EXPECT_EQ(root.get_abstract_terminals(abstract_b), std::vector<TerminalId>{terminal_id});
    // The by-name index moved with it.
    EXPECT_EQ(root.get_terminal_by_name(abstract_a, "IN0"), TerminalId{});
    EXPECT_EQ(root.get_terminal_by_name(abstract_b, "IN0"), terminal_id);
}

TEST(Database, UpdateTerminalReparentCollisionLeavesTerminalUnderOriginalAbstractUnmodified)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_a = root.create_design(DesignData{.library = library_id, .name = "CELL_A"});
    DesignId design_b = root.create_design(DesignData{.library = library_id, .name = "CELL_B"});
    AbstractId abstract_a = root.create_abstract(AbstractData{.design = design_a});
    AbstractId abstract_b = root.create_abstract(AbstractData{.design = design_b});
    TerminalId moving = root.create_terminal(TerminalData{.abstract = abstract_a, .name = "IN0", .direction = SignalDirection::INPUT});
    TerminalId already_there = root.create_terminal(TerminalData{.abstract = abstract_b, .name = "IN0", .direction = SignalDirection::OUTPUT});

    // abstract_b already has an "IN0": nothing about `moving` changes.
    EXPECT_FALSE(root.update_terminal(moving, abstract_b, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                       std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                       std::nullopt, std::nullopt, std::nullopt));

    EXPECT_EQ(root.get_terminal(moving)->abstract, abstract_a);
    EXPECT_EQ(root.get_terminal_by_name(abstract_a, "IN0"), moving);
    EXPECT_EQ(root.get_abstract_terminals(abstract_a), std::vector<TerminalId>{moving});
    EXPECT_EQ(root.get_abstract_terminals(abstract_b), std::vector<TerminalId>{already_there});
    EXPECT_EQ(root.get_terminal_by_name(abstract_b, "IN0"), already_there);
}

TEST(Database, UpdateTerminalReparentOntoItsOwnCurrentAbstractIsANoOpThatStillSucceeds)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TerminalId terminal_id = root.create_terminal(TerminalData{.abstract = abstract_id, .name = "IN0", .direction = SignalDirection::INPUT});

    // Reparenting onto the Terminal's own current Abstract must not be
    // treated as a self-collision against its own existing by-name entry.
    EXPECT_TRUE(root.update_terminal(terminal_id, abstract_id, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                      std::nullopt, std::nullopt));

    EXPECT_EQ(root.get_terminal(terminal_id)->abstract, abstract_id);
    EXPECT_EQ(root.get_terminal_by_name(abstract_id, "IN0"), terminal_id);
}

TEST(Database, UpdateTerminalOnNonExistentIdReturnsFalse)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TerminalId terminal_id = root.create_terminal(TerminalData{.abstract = abstract_id, .name = "IN0", .direction = SignalDirection::INPUT});
    ASSERT_TRUE(root.delete_terminal(terminal_id));

    EXPECT_FALSE(root.update_terminal(terminal_id, AbstractId{}, std::string("X"), std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                       std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt,
                                       std::nullopt, std::nullopt));
}

// get_field()/match_hop() (codegen's generic filter-expression metadata)
// are Jinja-templated C++ function templates,
// overloaded once per generated class so a generic caller can invoke
// get_field(data, name)/match_hop(root, id, data, hop, matcher) without
// knowing which concrete class `data` is - they parse cleanly whether or
// not their branches are actually correct, since an uninstantiated
// template body isn't fully type-checked. These tests force real
// instantiation of every branch shape the codegen emits, not just a
// successful build.

TEST(FilterMetadata, GetLayerFieldReturnsNamedScalarLeafOrNullopt)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);
    ASSERT_NE(data, nullptr);

    auto name_value = get_field(*data, "name");
    ASSERT_TRUE(name_value.has_value());
    EXPECT_EQ(name_value->type, PropertyValue::Type::STRING);
    EXPECT_EQ(name_value->string_value, "M1");

    // A parent back-reference is structural (a hop target), not a leaf.
    EXPECT_FALSE(get_field(*data, "technology").has_value());
    EXPECT_FALSE(get_field(*data, "does_not_exist").has_value());
}

// match_hop() runtime-dispatches on `hop` with a single string comparison
// per branch, not `if constexpr` - so every branch's body is instantiated
// together for a given Matcher type, not just the one actually taken at
// runtime (unlike a compile-time-selected branch). A class with several
// hop fields (Layer has over a dozen) therefore requires its Matcher to
// compile against *every* one of those target types simultaneously, not
// just the one under test - exactly what the real filter-expression
// evaluator's matcher will look like (a fully generic, name-dispatching
// callable). These helpers use `if constexpr (requires {...})` so a given
// matcher instance compiles against, and safely no-ops on, any type that
// doesn't have the member being checked.
//
// match_hop() also calls a pooled hop target's matcher with (id, data) -
// two args - but a non-pooled one with just (data) - one arg (see
// match_hop()'s own doc comment) - so a matcher usable across every hop a
// class might have needs both call shapes. DualArity below adapts a
// single (data)-only predicate into both.
template <typename Predicate>
struct DualArity
{
    Predicate predicate;

    template <typename T>
    bool operator()(const T &target) const { return predicate(target); }

    template <typename IdT, typename T>
    bool operator()(IdT, const T &target) const { return predicate(target); }
};

template <typename Predicate>
DualArity<Predicate> dual_arity(Predicate predicate) { return DualArity<Predicate>{std::move(predicate)}; }

// The reverse adapter: a predicate that only cares about pooled targets
// (needs the id, e.g. to chain a further match_hop call) - never matches
// a non-pooled (id-less) target.
template <typename Predicate>
struct PooledOnly
{
    Predicate predicate;

    template <typename T>
    bool operator()(const T &) const { return false; }

    template <typename IdT, typename T>
    bool operator()(IdT id, const T &target) const { return predicate(id, target); }
};

template <typename Predicate>
PooledOnly<Predicate> pooled_only(Predicate predicate) { return PooledOnly<Predicate>{std::move(predicate)}; }

auto double_field_equals(double expected)
{
    return dual_arity([expected](const auto &target) -> bool
                       {
        if constexpr (requires { target.database_units_microns; })
        {
            return target.database_units_microns == expected;
        }
        else
        {
            return false;
        } });
}

auto name_equals(std::string_view expected)
{
    return dual_arity([expected](const auto &target) -> bool
                       {
        if constexpr (requires { target.name; })
        {
            return target.name == expected;
        }
        else
        {
            return false;
        } });
}

TEST(FilterMetadata, MatchLayerHopWalksParentScalar)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId layer_id = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    const LayerData *data = root.get_layer(layer_id);
    ASSERT_NE(data, nullptr);

    EXPECT_TRUE(match_hop(root, layer_id, *data, "technology", double_field_equals(2000.0)));
    EXPECT_FALSE(match_hop(root, layer_id, *data, "technology", double_field_equals(9999.0)));
    EXPECT_FALSE(match_hop(root, layer_id, *data, "does_not_exist", double_field_equals(2000.0)));
}

TEST(FilterMetadata, MatchTechnologyHopIteratesChildLayersExistentially)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    root.create_layer(LayerData{.technology = tech_id, .name = "M2", .type = "ROUTING"});
    const TechnologyData *data = root.get_technology(tech_id);
    ASSERT_NE(data, nullptr);

    EXPECT_TRUE(match_hop(root, tech_id, *data, "layers", name_equals("M2")));
    EXPECT_FALSE(match_hop(root, tech_id, *data, "layers", name_equals("M3")));
}

TEST(FilterMetadata, GetShapeFieldReturnsExceptPgNetLeafNotListFields)
{
    // Shape.layer is a reference-to-Layer field, which
    // get_filterable_scalar_fields() deliberately excludes (only reachable
    // via a hop, e.g. ".layer.name"), so except_pg_net (bool) stands in
    // for "a plain scalar leaf" here.
    ShapeData shape;
    shape.except_pg_net = true;

    auto value = get_field(shape, "except_pg_net");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(value->type, PropertyValue::Type::BOOL);
    EXPECT_EQ(value->int_value, 1);
    EXPECT_EQ(format_property_text(*value), "true");
    EXPECT_FALSE(get_field(shape, "rects").has_value());
}

auto rect_ur_y_equals(int64_t expected)
{
    return dual_arity([expected](const auto &target) -> bool
                       {
        if constexpr (requires { target.ur.y; })
        {
            return target.ur.y == expected;
        }
        else
        {
            return false;
        } });
}

auto layer_equals(LayerId expected)
{
    return dual_arity([expected](const auto &target) -> bool
                       {
        if constexpr (requires { target.layer; })
        {
            return target.layer == expected;
        }
        else
        {
            return false;
        } });
}

auto design_id_equals(DesignId expected)
{
    return dual_arity([expected](const auto &target) -> bool
                       {
        if constexpr (requires { target.design; })
        {
            return target.design == expected;
        }
        else
        {
            return false;
        } });
}

TEST(FilterMetadata, MatchShapeHopIteratesEmbeddedRects)
{
    // Shape has several other hop fields too (paths, polygons, texts, ...) -
    // rect_ur_y_equals must (and does) compile against all of them. Shape
    // is pooled, so this is the (root, id,
    // data, ...) form - see MatchRectHopWalksScalarPointsWithoutRootOrId
    // below for a genuinely non-pooled example of the other form.
    Root root;
    ShapeData shape;
    shape.rects.push_back(Rect{.ll = Point{.x = 0, .y = 0}, .ur = Point{.x = 100, .y = 200}});
    ShapeId shape_id = root.create_shape(shape);
    const ShapeData *data = root.get_shape(shape_id);
    ASSERT_NE(data, nullptr);

    EXPECT_TRUE(match_hop(root, shape_id, *data, "rects", rect_ur_y_equals(200)));
    EXPECT_FALSE(match_hop(root, shape_id, *data, "rects", rect_ur_y_equals(999)));
    EXPECT_FALSE(match_hop(root, shape_id, *data, "polygons", rect_ur_y_equals(200)));
}

TEST(FilterMetadata, MatchRectHopWalksScalarPointsWithoutRootOrId)
{
    // Rect (has_pool=False) is the "no root/id needed" match_hop() form -
    // Shape itself no longer demonstrates this now that it's pooled (see
    // MatchShapeHopIteratesEmbeddedRects above).
    Rect rect{.ll = Point{.x = 0, .y = 0}, .ur = Point{.x = 100, .y = 200}};

    EXPECT_TRUE(match_hop(rect, "ur", [](const Point &point) -> bool
                           { return point.y == 200; }));
    EXPECT_FALSE(match_hop(rect, "does_not_exist", [](const Point &) -> bool
                            { return true; }));
}

TEST(FilterMetadata, MatchObstructionHopCoversParentWalkAndEmbeddedListExistentially)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    TechnologyId technology_id = root.create_technology(TechnologyData{.database_units_microns = 1000.0});
    LayerId m4 = root.create_layer(LayerData{.technology = technology_id, .name = "M4", .type = "ROUTING"});
    LayerId m9 = root.create_layer(LayerData{.technology = technology_id, .name = "M9", .type = "ROUTING"});

    ObstructionId obstruction_id = root.create_obstruction(ObstructionData{.abstract = abstract_id});
    root.create_shape(ShapeData{.owner = le::ShapeOwner::obstruction(obstruction_id), .layer = m4});
    const ObstructionData *data = root.get_obstruction(obstruction_id);
    ASSERT_NE(data, nullptr);

    // Parent-scalar hop (Obstruction.abstract -> Abstract).
    EXPECT_TRUE(match_hop(root, obstruction_id, *data, "abstract", design_id_equals(design_id)));

    // Child-list hop (Obstruction.shapes -> Shape, pooled).
    EXPECT_TRUE(match_hop(root, obstruction_id, *data, "shapes", layer_equals(m4)));
    EXPECT_FALSE(match_hop(root, obstruction_id, *data, "shapes", layer_equals(m9)));
    EXPECT_FALSE(match_hop(root, obstruction_id, *data, "does_not_exist", layer_equals(m4)));
}

TEST(FilterMetadata, MatchHopChainsTwoLevelsDeepUsingTheIdPassedToTheFirstHopsMatcher)
{
    // This is the actual point of match_hop() passing (id, data) rather
    // than just data for pooled targets: a matcher resolving the first
    // hop (Obstruction.abstract -> Abstract) can use the AbstractId it's
    // handed to resolve a *second* hop (Abstract.design -> Design) itself
    // - impossible if match_hop only ever exposed data, since nothing
    // downstream would have an id to call match_hop with again. Mirrors
    // what a filter path like `.abstract.design.name` needs to do.
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    AbstractId abstract_id = root.create_abstract(AbstractData{.design = design_id});
    ObstructionId obstruction_id = root.create_obstruction(ObstructionData{.abstract = abstract_id});
    const ObstructionData *data = root.get_obstruction(obstruction_id);
    ASSERT_NE(data, nullptr);

    // Generic (not concretely AbstractId/AbstractData) because Obstruction
    // now has two pooled hop fields ("abstract" and, since Shape is
    // pooled too, "shapes") - both get matcher(id, data) calls, so this
    // predicate must compile against ShapeId/ShapeData as well. match_hop
    // itself stays valid to call either way (Shape's own match_hop simply
    // has no "design" branch, so it returns false at runtime).
    auto second_hop_matches_cell = pooled_only([&](auto hop1_id, const auto &hop1_data) -> bool
                                                {
        return match_hop(root, hop1_id, hop1_data, "design", dual_arity([](const auto &hop2_data) -> bool
                                                                          {
            if constexpr (requires { hop2_data.name; })
            {
                return hop2_data.name == "CELL";
            }
            else
            {
                return false;
            } })); });
    EXPECT_TRUE(match_hop(root, obstruction_id, *data, "abstract", second_hop_matches_cell));

    auto second_hop_matches_wrong_name = pooled_only([&](auto hop1_id, const auto &hop1_data) -> bool
                                                       {
        return match_hop(root, hop1_id, hop1_data, "design", dual_arity([](const auto &hop2_data) -> bool
                                                                          {
            if constexpr (requires { hop2_data.name; })
            {
                return hop2_data.name == "NOT_CELL";
            }
            else
            {
                return false;
            } })); });
    EXPECT_FALSE(match_hop(root, obstruction_id, *data, "abstract", second_hop_matches_wrong_name));
}

TEST(FilterMetadata, MatchDesignHopWalksSingleNonListChild)
{
    // Design.abstract/Design.schematic are is_child but not is_list - the
    // one hop shape (single, not existential-over-a-list child) none of
    // the other FilterMetadata tests above exercise.
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "CELL"});
    root.create_abstract(AbstractData{.design = design_id});
    const DesignData *data = root.get_design(design_id);
    ASSERT_NE(data, nullptr);

    EXPECT_TRUE(match_hop(root, design_id, *data, "abstract", design_id_equals(design_id)));
    EXPECT_FALSE(match_hop(root, design_id, *data, "does_not_exist", design_id_equals(design_id)));
}

TEST(FilterMetadata, SearchLayerCollectsIdsMatchingAGenericPredicate)
{
    Root root;
    TechnologyId tech_id = root.create_technology(TechnologyData{.database_units_microns = 2000.0});
    LayerId m1 = root.create_layer(LayerData{.technology = tech_id, .name = "M1", .type = "ROUTING"});
    LayerId m2 = root.create_layer(LayerData{.technology = tech_id, .name = "M2", .type = "ROUTING"});
    root.create_layer(LayerData{.technology = tech_id, .name = "V1", .type = "CUT"});

    // A stand-in for the filter-expression evaluator (filter.hpp): a
    // predicate over (root, id, data).
    auto is_routing = [](const Root &, LayerId, const LayerData &d)
    { return d.type == "ROUTING"; };

    std::vector<LayerId> routing_layers = root.search_layer(is_routing);
    EXPECT_EQ(routing_layers.size(), 2u);
    EXPECT_NE(std::find(routing_layers.begin(), routing_layers.end(), m1), routing_layers.end());
    EXPECT_NE(std::find(routing_layers.begin(), routing_layers.end(), m2), routing_layers.end());

    auto matches_nothing = [](const Root &, LayerId, const LayerData &)
    { return false; };
    EXPECT_TRUE(root.search_layer(matches_nothing).empty());
}

TEST(Pool, ErasedIdIsNotReused)
{
    Pool<TechnologyData, TechnologyId> pool;
    TechnologyId first = pool.create(TechnologyData{.database_units_microns = 1.0});
    pool.erase(first);
    TechnologyId second = pool.create(TechnologyData{.database_units_microns = 2.0});

    // Same slot index is reused, but the generation is bumped, so the old id
    // must not resolve into the new slot's data.
    EXPECT_EQ(first.index, second.index);
    EXPECT_NE(first.generation, second.generation);
    EXPECT_EQ(pool.get(first), nullptr);
    ASSERT_NE(pool.get(second), nullptr);
    EXPECT_DOUBLE_EQ(pool.get(second)->database_units_microns, 2.0);
}

TEST(Pool, IsEmptyCountsOnlyLiveObjects)
{
    Pool<TechnologyData, TechnologyId> pool;
    EXPECT_TRUE(pool.is_empty());
    const TechnologyId id = pool.create(TechnologyData{});
    EXPECT_FALSE(pool.is_empty());
    pool.erase(id);
    EXPECT_TRUE(pool.is_empty()); // the slot stays, but nothing lives in it
}

// size() is the live count: a deleted object's slot stays but isn't counted.
TEST(Pool, SizeCountsOnlyLiveObjects)
{
    Root root;
    const LibraryId kept = root.create_library(LibraryData{.name = "KEPT"});
    const LibraryId gone = root.create_library(LibraryData{.name = "GONE"});
    ASSERT_TRUE(root.delete_library(gone));
    EXPECT_EQ(root.get_library_size(), 1u);
    EXPECT_EQ(root.get_library_ids(), std::vector<LibraryId>{kept});
}

TEST(Database, PortNetInstancePinRelationshipsRoundTrip)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "TOP"});
    SchematicId schematic_id = root.create_schematic(SchematicData{.design = design_id});

    NetId net_id = root.create_net(NetData{.schematic = schematic_id, .name = "clk"});
    PortId port_id = root.create_port(PortData{.schematic = schematic_id, .name = "clk", .direction = SignalDirection::INPUT, .net = net_id});
    InstanceId instance_id = root.create_instance(InstanceData{.schematic = schematic_id, .name = "U1", .reference_name = "BUFX1"});
    PinId pin_id = root.create_pin(PinData{.instance = instance_id, .name = "A", .net = net_id});

    EXPECT_EQ(root.get_schematic_ports(schematic_id), std::vector<PortId>{port_id});
    EXPECT_EQ(root.get_schematic_nets(schematic_id), std::vector<NetId>{net_id});
    EXPECT_EQ(root.get_schematic_instances(schematic_id), std::vector<InstanceId>{instance_id});
    EXPECT_EQ(root.get_instance_pins(instance_id), std::vector<PinId>{pin_id});

    ASSERT_NE(root.get_port(port_id), nullptr);
    EXPECT_EQ(root.get_port(port_id)->net, net_id);
    ASSERT_NE(root.get_pin(pin_id), nullptr);
    EXPECT_EQ(root.get_pin(pin_id)->net, net_id);
    EXPECT_EQ(root.get_pin(pin_id)->instance, instance_id);
}

TEST(Database, InstanceStandingInForUnreadableSourceHasNoReferenceDesignButCanStillHavePins)
{
    Root root;
    LibraryId library_id = root.create_library(LibraryData{.name = "LIB"});
    DesignId design_id = root.create_design(DesignData{.library = library_id, .name = "TOP"});
    SchematicId schematic_id = root.create_schematic(SchematicData{.design = design_id});

    InstanceId instance_id = root.create_instance(InstanceData{
        .schematic = schematic_id,
        .name = "always_ff_1",
        .rtl_text = "always_ff @(posedge clk) begin ... end",
    });
    PinId pin_id = root.create_pin(PinData{.instance = instance_id, .name = "clk", .raw_expression = "clk"});

    const InstanceData *instance = root.get_instance(instance_id);
    ASSERT_NE(instance, nullptr);
    EXPECT_FALSE(instance->reference_design.valid());
    EXPECT_FALSE(instance->reference_name.has_value());
    ASSERT_TRUE(instance->rtl_text.has_value());
    EXPECT_EQ(*instance->rtl_text, "always_ff @(posedge clk) begin ... end");

    EXPECT_EQ(root.get_instance_pins(instance_id), std::vector<PinId>{pin_id});
    const PinData *pin = root.get_pin(pin_id);
    ASSERT_NE(pin, nullptr);
    EXPECT_FALSE(pin->net.valid());
    ASSERT_TRUE(pin->raw_expression.has_value());
    EXPECT_EQ(*pin->raw_expression, "clk");
}

// Root's change log - every generated mutation records what it touched and
// its owner, so a consumer can update incrementally.
namespace
{
    std::vector<ChangeLogEntry> entries_since(const Root &root, uint64_t since)
    {
        std::vector<ChangeLogEntry> entries;
        root.change_log().for_each_since(since, [&](const ChangeLogEntry &entry)
                                         { entries.push_back(entry); });
        return entries;
    }
}

TEST(DatabaseChangeLog, CreateUpdateDeleteRecordTheObjectAndItsOwner)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "L"});
    const DesignId design = root.create_design(DesignData{.library = library, .name = "D"});
    const LayoutId layout = root.create_layout(LayoutData{.design = design});
    const uint64_t since = root.change_log().end_sequence();

    const RouteId route = root.create_route(RouteData{.layout = layout});
    const ShapeId shape = root.create_shape(ShapeData{.owner = le::ShapeOwner::route(route), .rects = {Rect{.ll = Point{0, 0}, .ur = Point{1, 1}}}});
    ASSERT_TRUE(root.update_shape(shape, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::vector<Rect>{Rect{.ll = Point{0, 0}, .ur = Point{2, 2}}}, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt));
    ASSERT_TRUE(root.delete_shape(shape));

    ASSERT_TRUE(root.change_log().covers(since));
    const std::vector<ChangeLogEntry> entries = entries_since(root, since);
    ASSERT_EQ(entries.size(), 4u);
    EXPECT_EQ(entries[0].klass, ChangeKlass::Route);
    EXPECT_EQ(entries[0].op, ChangeOp::CREATE);
    EXPECT_EQ(entries[0].parent.klass, ChangeKlass::Layout);
    EXPECT_EQ(entries[0].parent.index, layout.index);
    for (int i = 1; i < 4; ++i)
    {
        EXPECT_EQ(entries[i].klass, ChangeKlass::Shape);
        EXPECT_EQ(entries[i].index, shape.index);
        EXPECT_EQ(entries[i].parent.klass, ChangeKlass::Route);
        EXPECT_EQ(Root::change_parent_field_name(ChangeKlass::Shape, entries[i].parent.slot), "route");
    }
    EXPECT_EQ(entries[1].op, ChangeOp::CREATE);
    EXPECT_EQ(entries[2].op, ChangeOp::UPDATE);
    EXPECT_EQ(entries[3].op, ChangeOp::DELETE);
}

TEST(DatabaseChangeLog, AReparentingUpdateRecordsTheOldAndTheNewOwner)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "L"});
    const DesignId design = root.create_design(DesignData{.library = library, .name = "D"});
    const LayoutId layout_a = root.create_layout(LayoutData{.design = design});
    const DesignId design_b = root.create_design(DesignData{.library = library, .name = "E"});
    const LayoutId layout_b = root.create_layout(LayoutData{.design = design_b});
    const RouteId route = root.create_route(RouteData{.layout = layout_a});
    const uint64_t since = root.change_log().end_sequence();

    ASSERT_TRUE(root.update_route(route, layout_b, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt, std::nullopt));

    const std::vector<ChangeLogEntry> entries = entries_since(root, since);
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].parent.index, layout_a.index);
    EXPECT_EQ(entries[1].parent.index, layout_b.index);
}

TEST(DatabaseChangeLog, NoteChangedRecordsAPointerEditAndChangeParentOfReadsTheLiveOwner)
{
    Root root;
    const LibraryId library = root.create_library(LibraryData{.name = "L"});
    const DesignId design = root.create_design(DesignData{.library = library, .name = "D"});
    const LayoutId layout = root.create_layout(LayoutData{.design = design});
    const RouteId route = root.create_route(RouteData{.layout = layout});
    const uint64_t since = root.change_log().end_sequence();

    root.note_route_changed(route);
    const std::vector<ChangeLogEntry> entries = entries_since(root, since);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0].op, ChangeOp::NOTE);

    const ChangeParent parent = root.change_parent_of(ChangeKlass::Route, route.index, route.generation);
    EXPECT_EQ(parent.klass, ChangeKlass::Layout);
    EXPECT_EQ(parent.index, layout.index);
    EXPECT_EQ(root.change_parent_of(ChangeKlass::Route, route.index + 1, 0).klass, ChangeKlass::None);
}

TEST(DatabaseChangeLog, SaturatingOrWrappingStopsCoveringEarlierSequences)
{
    Root root;
    const uint64_t start = root.change_log().end_sequence();
    root.saturate_change_log();
    EXPECT_FALSE(root.change_log().covers(start));
    const uint64_t after = root.change_log().end_sequence();
    EXPECT_TRUE(root.change_log().covers(after));

    // More entries than the ring holds: `after` falls out of it.
    const LibraryId library = root.create_library(LibraryData{.name = "L"});
    for (uint64_t i = 0; i < ChangeLog::kCapacity; ++i)
        root.create_design(DesignData{.library = library, .name = "D" + std::to_string(i)});
    EXPECT_FALSE(root.change_log().covers(after));
    EXPECT_TRUE(root.change_log().covers(root.change_log().end_sequence() - 10));
}

TEST(DatabaseChangeLog, AClasssLatestChangeIsKnownAfterTheLogWraps)
{
    Root root;
    const uint64_t start = root.change_log().end_sequence();
    EXPECT_FALSE(root.change_log().changed_since(ChangeKlass::Library, start));
    const LibraryId library = root.create_library({.name = "lib"});
    const uint64_t made = root.change_log().end_sequence();
    EXPECT_TRUE(root.change_log().changed_since(ChangeKlass::Library, start));
    EXPECT_FALSE(root.change_log().changed_since(ChangeKlass::Library, made));
    EXPECT_FALSE(root.change_log().changed_since(ChangeKlass::Design, start));
    for (uint64_t i = 0; i <= ChangeLog::kCapacity; ++i)
        root.log_bulk_change(ChangeKlass::Design);
    ASSERT_FALSE(root.change_log().covers(made));
    EXPECT_TRUE(root.change_log().changed_since(ChangeKlass::Library, start));
    EXPECT_FALSE(root.change_log().changed_since(ChangeKlass::Library, made));
    EXPECT_TRUE(root.change_log().changed_since(ChangeKlass::Design, made));
    root.note_library_changed(library);
    EXPECT_TRUE(root.change_log().changed_since(ChangeKlass::Library, made));

    // After saturate() any class may have changed.
    const uint64_t before = root.change_log().end_sequence();
    root.saturate_change_log();
    EXPECT_TRUE(root.change_log().changed_since(ChangeKlass::Library, before));
    EXPECT_FALSE(root.change_log().changed_since(ChangeKlass::Library, root.change_log().end_sequence()));
}

TEST(DatabaseChangeLog, ClearingAPoolSaturates)
{
    Root root;
    root.create_library(LibraryData{.name = "L"});
    const uint64_t since = root.change_log().end_sequence();
    root.clear_library();
    EXPECT_FALSE(root.change_log().covers(since));
}

namespace
{
    struct SingularSlotFixture : ::testing::Test
    {
        Root root;
        DesignId design = root.create_design(DesignData{.library = root.create_library(LibraryData{.name = "lib"}), .name = "top"});
        LayoutId layout = root.create_layout(LayoutData{.design = design});
        ShapeId diearea = root.create_shape(ShapeData{.owner = ShapeOwner::layout(layout), .rects = {Rect{{0, 0}, {10, 10}}}});
    };
}

TEST_F(SingularSlotFixture, ASecondDieareaForOneLayoutIsRejected)
{
    ASSERT_TRUE(diearea.valid());
    const ShapeId second = root.create_shape(ShapeData{.owner = ShapeOwner::layout(layout), .rects = {Rect{{0, 0}, {5, 5}}}});

    EXPECT_FALSE(second.valid());
    EXPECT_EQ(root.get_layout_diearea(layout), diearea);
    EXPECT_EQ(root.get_shape_size(), 1u);
}

TEST_F(SingularSlotFixture, MovingAShapeOntoATakenDieareaIsRejected)
{
    const ShapeId free_shape = root.create_shape(ShapeData{.owner = ShapeOwner::in_layout(layout)});

    EXPECT_FALSE(root.set_shape_owner(free_shape, ShapeOwner::layout(layout)));
    EXPECT_EQ(root.get_shape(free_shape)->in_layout(), layout);
    EXPECT_EQ(root.get_layout_diearea(layout), diearea);
}

TEST_F(SingularSlotFixture, MovingTheDieareaToAnotherLayoutFreesTheSlot)
{
    const LayoutId other = root.create_layout(LayoutData{.design = root.create_design(DesignData{.library = root.get_design(design)->library, .name = "other"})});

    ASSERT_TRUE(root.set_shape_owner(diearea, ShapeOwner::layout(other)));
    EXPECT_FALSE(root.get_layout_diearea(layout).valid());
    EXPECT_EQ(root.get_layout_diearea(other), diearea);

    // The freed slot takes a new diearea; deleting the moved one leaves it.
    const ShapeId replacement = root.create_shape(ShapeData{.owner = ShapeOwner::layout(layout)});
    ASSERT_TRUE(replacement.valid());
    ASSERT_TRUE(root.delete_shape(diearea));
    EXPECT_EQ(root.get_layout_diearea(layout), replacement);
    EXPECT_FALSE(root.get_layout_diearea(other).valid());
}

TEST_F(SingularSlotFixture, ASecondLayoutForOneDesignIsRejected)
{
    EXPECT_FALSE(root.create_layout(LayoutData{.design = design}).valid());
    EXPECT_EQ(root.get_design_layout(design), layout);

    // Reparenting another Design's Layout onto this one is refused too.
    const DesignId other_design = root.create_design(DesignData{.library = root.get_design(design)->library, .name = "other"});
    const LayoutId other_layout = root.create_layout(LayoutData{.design = other_design});
    EXPECT_FALSE(root.update_layout(other_layout, design));
    EXPECT_EQ(root.get_layout(other_layout)->design, other_design);
    EXPECT_EQ(root.get_design_layout(design), layout);
    EXPECT_EQ(root.get_design_layout(other_design), other_layout);
}

namespace
{
    // INV in two libraries; BUF only in `a`.
    struct DesignLookupFixture : ::testing::Test
    {
        Root root;
        LibraryId lib_a = root.create_library(LibraryData{.name = "a"});
        LibraryId lib_b = root.create_library(LibraryData{.name = "b"});
        DesignId inv_a = root.create_design(DesignData{.library = lib_a, .name = "INV"});
        DesignId inv_b = root.create_design(DesignData{.library = lib_b, .name = "INV"});
        DesignId buf = root.create_design(DesignData{.library = lib_a, .name = "BUF"});
    };
}

TEST_F(DesignLookupFixture, FindByNamePrefersItsLibraryThenAnUnambiguousName)
{
    EXPECT_EQ(find_design_by_name(root, "BUF"), buf);
    EXPECT_EQ(find_design_by_name(root, "BUF", lib_b), buf);
    EXPECT_EQ(find_design_by_name(root, "INV", lib_b), inv_b);

    std::vector<DesignId> matches;
    EXPECT_FALSE(find_design_by_name(root, "INV", LibraryId{}, &matches).valid());
    EXPECT_EQ(matches, (std::vector<DesignId>{inv_a, inv_b}));
    EXPECT_EQ(library_names_of(root, matches), "a, b");
    EXPECT_FALSE(find_design_by_name(root, "NAND").valid());
}

TEST_F(DesignLookupFixture, ReferencesAreQualifiedOnlyWhenAmbiguous)
{
    EXPECT_EQ(design_reference(root, buf), "BUF");
    EXPECT_EQ(design_reference(root, inv_a), "a/INV");
    EXPECT_EQ(design_reference(root, inv_b), "b/INV");

    EXPECT_EQ(resolve_design_reference(root, "BUF"), buf);
    EXPECT_EQ(resolve_design_reference(root, "a/BUF"), buf);
    EXPECT_EQ(resolve_design_reference(root, "b/INV"), inv_b);
    EXPECT_FALSE(resolve_design_reference(root, "INV").valid());
    EXPECT_FALSE(resolve_design_reference(root, "b/BUF").valid());
}

TEST_F(DesignLookupFixture, ReferencesSplitAtWhicheverSlashNamesALibrary)
{
    const LibraryId slashed = root.create_library(LibraryData{.name = "x/y"});
    const DesignId odd = root.create_design(DesignData{.library = slashed, .name = "INV"});
    const DesignId named_with_slash = root.create_design(DesignData{.library = lib_b, .name = "p/q"});

    EXPECT_EQ(resolve_design_reference(root, "x/y/INV"), odd);
    EXPECT_EQ(resolve_design_reference(root, "p/q"), named_with_slash);
    EXPECT_EQ(resolve_design_reference(root, design_reference(root, odd)), odd);
}

TEST_F(DesignLookupFixture, GetOrCreateReusesAnotherLibrarysDesignOnlyIfItLacksTheView)
{
    // BUF (library a) has no Abstract: a LEF read into library c gives it one.
    const LibraryId lib_c = root.create_library(LibraryData{.name = "c"});
    EXPECT_EQ(get_or_create_design(root, lib_c, "BUF", DesignView::Abstract, ""), buf);
    root.create_abstract(AbstractData{.design = buf});

    // Now it has one, so a second library's BUF gets its own Design.
    const DesignId buf_c = get_or_create_design(root, lib_c, "BUF", DesignView::Abstract, "");
    EXPECT_NE(buf_c, buf);
    EXPECT_EQ(root.get_design(buf_c)->library, lib_c);

    // The target library's own Design always wins.
    EXPECT_EQ(get_or_create_design(root, lib_b, "INV", DesignView::Abstract, ""), inv_b);
    // Several elsewhere and none here: a new one.
    const DesignId inv_c = get_or_create_design(root, lib_c, "INV", DesignView::Schematic, "");
    EXPECT_EQ(root.get_design(inv_c)->library, lib_c);
}

TEST(Database, SerialNamesOneDatabase)
{
    Root a;
    Root b;
    EXPECT_NE(a.serial(), 0u);
    EXPECT_NE(a.serial(), b.serial());
    const uint64_t before = a.serial();
    a.bump_mutation_version();
    EXPECT_EQ(a.serial(), before) << "an edit keeps it";

    const Root copy(a);
    EXPECT_NE(copy.serial(), a.serial());
    EXPECT_EQ(a.serial(), before);
    b = a;
    EXPECT_NE(b.serial(), a.serial());
    const Root moved(std::move(a));
    EXPECT_NE(moved.serial(), before);
    EXPECT_NE(a.serial(), before) << "moved from, its content is gone";
}
