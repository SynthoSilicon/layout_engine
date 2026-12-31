#include "../grid_layout.hpp"
#include "layout_checks.hpp"

#include <gtest/gtest.h>

#include <random>
#include <set>
#include <tuple>

using namespace le::schematic;
using le::schematic::test::check_layout;

namespace
{
    // A gate of `inputs` inputs on rows 0, 1, ... and one output on row 0.
    GridNode gate(int inputs = 1) { return {.width = 4, .rows = inputs}; }
    GridPin out(std::uint32_t node, int row = 0) { return {node, Side::RIGHT, row}; }
    GridPin in(std::uint32_t node, int row = 0) { return {node, Side::LEFT, row}; }

    bool same(const GridLayout &a, const GridLayout &b)
    {
        if (a.nodes != b.nodes || a.width != b.width || a.height != b.height || a.nets.size() != b.nets.size())
            return false;
        for (std::size_t n = 0; n < a.nets.size(); ++n)
        {
            if (a.nets[n].junctions != b.nets[n].junctions || a.nets[n].lines.size() != b.nets[n].lines.size())
                return false;
            for (std::size_t i = 0; i < a.nets[n].lines.size(); ++i)
                if (a.nets[n].lines[i].a != b.nets[n].lines[i].a || a.nets[n].lines[i].b != b.nets[n].lines[i].b)
                    return false;
        }
        return true;
    }

    GridGraph random_graph(unsigned seed, int nodes)
    {
        std::mt19937 random(seed);
        const auto below = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
        GridGraph graph;
        for (int i = 0; i < nodes; ++i)
            graph.nodes.push_back({.width = 1 + below(8), .rows = 1 + below(4), .column = below(8) == 0 ? Column::FIRST : below(8) == 0 ? Column::LAST : Column::ANY});
        graph.nets.resize(1 + nodes);
        for (std::uint32_t i = 0; i < graph.nodes.size(); ++i)
            for (int row = 0; row < graph.nodes[i].rows; ++row)
                for (const Side side : {Side::LEFT, Side::RIGHT})
                    if (below(4) != 0)
                        graph.nets[below(static_cast<int>(graph.nets.size()))].pins.push_back({i, side, row});
        return graph;
    }
}

TEST(GridLayout, NothingToLayOut)
{
    const GridLayout layout = lay_out({});
    EXPECT_EQ(layout.width, 0);
    EXPECT_EQ(layout.height, 0);
}

TEST(GridLayout, AChainIsOneStraightLine)
{
    GridGraph graph{.nodes = {gate(), gate(), gate()}, .nets = {{{out(0), in(1)}}, {{in(2), out(1)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    EXPECT_LT(layout.nodes[0].x, layout.nodes[1].x);
    EXPECT_LT(layout.nodes[1].x, layout.nodes[2].x);
    EXPECT_EQ(layout.nodes[0].y, layout.nodes[1].y);
    EXPECT_EQ(layout.nodes[1].y, layout.nodes[2].y);
    EXPECT_EQ(layout.nets[0].lines.size(), 1u);
}

TEST(GridLayout, PortsAreInTheOuterColumns)
{
    // a -> g0 -> y, and b straight into the last gate of a chain.
    GridGraph graph;
    graph.nodes = {gate(), gate(), gate(2), {.width = 3, .column = Column::LAST}, {.width = 3, .column = Column::FIRST}, {.width = 5, .column = Column::FIRST}};
    graph.nets = {{{out(4), in(0)}}, {{out(0), in(1)}}, {{out(1), in(2, 0)}}, {{out(5), in(2, 1)}}, {{out(2), in(3)}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    // Inputs end, and outputs start, at the same x.
    EXPECT_EQ(layout.nodes[4].x + 3, layout.nodes[5].x + 5);
    for (int node : {0, 1, 2})
    {
        EXPECT_GT(layout.nodes[node].x, layout.nodes[5].x);
        EXPECT_LT(layout.nodes[node].x, layout.nodes[3].x);
    }
}

TEST(GridLayout, AGateStandsNextToWhatItDrives)
{
    // Node 3 has no inputs and drives the end of the chain 0, 1, 2.
    GridGraph graph{.nodes = {gate(), gate(), gate(2), gate()}, .nets = {{{out(0), in(1)}}, {{out(1), in(2)}}, {{out(3), in(2, 1)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    EXPECT_EQ(layout.nodes[3].x, layout.nodes[1].x);
}

TEST(GridLayout, UntanglesWhatCanBe)
{
    // Eight pairs, connected in reverse order.
    GridGraph graph;
    GridNet joining;
    for (int i = 0; i < 16; ++i)
        graph.nodes.push_back(gate(2));
    for (std::uint32_t i = 0; i < 8; ++i)
        graph.nets.push_back({{out(i), in(15 - i)}});
    // One group, by a net all of the second column loads.
    graph.nodes.push_back(gate());
    joining.pins.push_back(out(16));
    for (std::uint32_t i = 8; i < 16; ++i)
        joining.pins.push_back(in(i, 1));
    graph.nets.push_back(joining);
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    // Only the shared net's trunk crosses the pairs' lines, once each at most.
    EXPECT_LE(count_crossings(layout), 8u);
}

TEST(GridLayout, RegistersLineUpAndLongNetsStayClear)
{
    // A two-bit adder of two boxes, the first's carry into the second, each
    // sum and the last carry into a register.
    enum : std::uint32_t { F0, F1, R0, R1, R2, A0, B0, A1, B1, CK, Q0, Q1, QC };
    const GridNode input{.width = 4, .column = Column::FIRST};
    const GridNode output{.width = 4, .column = Column::LAST};
    GridGraph graph{.nodes = {gate(3), gate(3), gate(2), gate(2), gate(2), input, input, input, input, input, output, output, output},
                    .nets = {{{out(A0), in(F0, 0)}},
                             {{out(B0), in(F0, 1)}},
                             {{out(A1), in(F1, 0)}},
                             {{out(B1), in(F1, 1)}},
                             {{out(F0, 0), in(F1, 2)}},
                             {{out(F0, 1), in(R0)}},
                             {{out(F1, 1), in(R1)}},
                             {{out(F1, 0), in(R2)}},
                             {{out(CK), in(R0, 1), in(R1, 1), in(R2, 1)}},
                             {{out(R0), in(Q0)}},
                             {{out(R1), in(Q1)}},
                             {{out(R2), in(QC)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    // The clock reaches the last register anyway, so the first one, which
    // could stand further left, stands under the others.
    EXPECT_EQ(layout.nodes[R0].x, layout.nodes[R1].x);
    EXPECT_EQ(layout.nodes[R0].x, layout.nodes[R2].x);
    // Only the clock crosses anything, two registers' data: the second
    // adder's inputs pass the first one on the side they go to.
    EXPECT_EQ(count_crossings(layout), 2u);
}

TEST(GridLayout, ReachesTheFewestCrossingsFromAnyOrder)
{
    // Eight gates in a chain, each also loading an input port: no crossings
    // are needed, in whatever order the ports come.
    std::mt19937 random(1);
    for (int trial = 0; trial < 20; ++trial)
    {
        SCOPED_TRACE(testing::Message() << "trial " << trial);
        std::vector<std::uint32_t> ports(8);
        for (std::uint32_t i = 0; i < 8; ++i)
            ports[i] = 8 + i;
        for (std::size_t i = 8; i > 1; --i)
            std::swap(ports[i - 1], ports[random() % i]);
        GridGraph graph;
        graph.nodes.assign(8, gate(2));
        graph.nodes.resize(16, {.width = 4, .column = Column::FIRST});
        for (std::uint32_t i = 0; i < 8; ++i)
        {
            graph.nets.push_back({{out(ports[i]), in(i, 1)}});
            if (i > 0)
                graph.nets.push_back({{out(i - 1), in(i)}});
        }
        const GridLayout layout = lay_out(graph);
        check_layout(graph, layout);
        EXPECT_EQ(count_crossings(layout), 0u);
    }
}

TEST(GridLayout, AGateStaysWhereMovingItWouldLengthenMoreNets)
{
    // Node 3 loads two ports' nets that go nowhere else, and drives the end
    // of the chain 0, 1, 2: next to it, two nets would be longer for one
    // shorter.
    GridGraph graph{.nodes = {gate(), gate(), gate(2), gate(2), {.width = 3, .column = Column::FIRST}, {.width = 3, .column = Column::FIRST}},
                    .nets = {{{out(0), in(1)}}, {{out(1), in(2)}}, {{out(3), in(2, 1)}}, {{out(4), in(3, 0)}}, {{out(5), in(3, 1)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    EXPECT_EQ(layout.nodes[3].x, layout.nodes[0].x);
}

TEST(GridLayout, FeedbackGoesRoundTheGates)
{
    // A ring of three, and a gate that drives itself.
    GridGraph graph{.nodes = {gate(), gate(), gate(2), gate()},
                    .nets = {{{out(0), in(1)}}, {{out(1), in(2)}}, {{out(2), in(0)}}, {{out(3), in(3), in(2, 1)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
}

TEST(GridLayout, NetsThatWantToPassEachOtherAreSplit)
{
    // Two pins each side in the same two rows, swapped: one of the two nets
    // has to change track half way.
    GridGraph graph{.nodes = {gate(2), gate(2)}, .nets = {{{out(0, 0), in(1, 1)}}, {{out(0, 1), in(1, 0)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    // A ring of three.
    GridGraph three{.nodes = {gate(3), gate(3)}, .nets = {{{out(0, 0), in(1, 1)}}, {{out(0, 1), in(1, 2)}}, {{out(0, 2), in(1, 0)}}}};
    check_layout(three, lay_out(three));
}

TEST(GridLayout, AForkHasAJunctionAndACornerNone)
{
    GridGraph graph{.nodes = {gate(), gate(), gate(), gate()}, .nets = {{{out(0), in(1), in(2), in(3)}}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    // In line with the middle one: a single point where all meet.
    EXPECT_EQ(layout.nets[0].junctions.size(), 1u);
}

TEST(GridLayout, APinAloneGetsAStub)
{
    GridGraph graph{.nodes = {gate(), gate()}, .nets = {{{out(0)}}, {{in(0)}}, {{out(1)}}, {}}};
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    EXPECT_EQ(layout.nets[0].lines.size(), 1u);
    EXPECT_EQ(layout.nets[1].lines.size(), 1u);
    EXPECT_TRUE(layout.nets[3].lines.empty());
}

TEST(GridLayout, UnconnectedNodesFillRows)
{
    GridGraph graph;
    graph.nodes.assign(100, gate());
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
    EXPECT_LT(layout.height, 4 * layout.width);
    EXPECT_LT(layout.width, 4 * layout.height);
}

TEST(GridLayout, KeepsTheGapsAskedFor)
{
    GridGraph graph{.nodes = {gate(), gate(), gate()}, .nets = {{{out(0), in(1), in(2)}}}};
    const GridLayout layout = lay_out(graph, {.node_gap = 4});
    check_layout(graph, layout);
    EXPECT_GE(std::abs(layout.nodes[1].y - layout.nodes[2].y), kRowPitch * 5);
}

TEST(GridLayout, ColumnsTooLargeToComparePairsIn)
{
    // 500 gates across, each driving two others anywhere in the next column.
    std::mt19937 random(1);
    GridGraph graph;
    graph.nodes.assign(1000, gate(2));
    for (std::uint32_t i = 0; i < 500; ++i)
        graph.nets.push_back({{out(i)}});
    for (std::uint32_t i = 0; i < 1000; ++i)
        graph.nets[random() % 500].pins.push_back(in(500 + i / 2, static_cast<int>(i % 2)));
    const GridLayout layout = lay_out(graph);
    check_layout(graph, layout);
}

namespace
{
    // The y of each step's wire, in and out.
    void check_spine(const GridGraph &graph, const GridLayout &layout, const std::vector<SpineStep> &steps)
    {
        for (std::size_t i = 0; i + 1 < steps.size(); ++i)
        {
            EXPECT_LT(layout.nodes[steps[i].node].x, layout.nodes[steps[i + 1].node].x) << i;
            EXPECT_EQ(layout.nodes[steps[i].node].y + kRowPitch * steps[i].out_row, layout.nodes[steps[i + 1].node].y + kRowPitch * steps[i + 1].in_row) << i;
        }
        check_layout(graph, layout);
    }
}

TEST(GridLayout, ASpineIsOneStraightLineWhateverElseWantsItsRow)
{
    // A chain 0 to 5; 1 also drives 4, 0 loads what 5 drives, and 6 drives 5.
    GridGraph graph{.nodes = {gate(2), gate(2), gate(2), gate(2), gate(3), gate(3), gate(2)},
                    .nets = {{{out(0), in(1)}}, {{out(1), in(2), in(4, 0)}}, {{out(2), in(3, 1)}}, {{out(3), in(4, 2)}}, {{out(4), in(5, 1)}}, {{out(5), in(0, 1)}},
                             {{out(6), in(5, 2)}}}};
    graph.spine = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 1, 0}, {4, 2, 0}, {5, 1, 0}};
    const GridLayout layout = lay_out(graph);
    check_spine(graph, layout, graph.spine);
    // Straight past the columns between, too: from 0 to 5 by one net.
    graph.nets[0].pins.push_back(in(5, 0));
    graph.spine = {{0, 0, 0}, {5, 0, 0}};
    const GridLayout past = lay_out(graph);
    check_spine(graph, past, graph.spine);
    EXPECT_TRUE(std::ranges::any_of(past.nets[0].lines, [&](const GridLine &line)
                                    { return line.a.y == line.b.y && line.a.x == past.nodes[0].x + 4 && line.b.x == past.nodes[5].x; }));
}

TEST(GridLayout, ASpineAgainstTheSignalsAndTwiceThroughANode)
{
    // From a register round to itself, which is drawn at its start only, and
    // nodes that no net connects.
    GridGraph graph{.nodes = {gate(2), gate(2), gate(2), gate(2)}, .nets = {{{out(0), in(1)}}, {{out(1), in(2)}}, {{out(2), in(0)}}, {{out(3)}}}};
    graph.spine = {{2, 0, 0}, {0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
    const GridLayout layout = lay_out(graph);
    check_spine(graph, layout, {{2, 0, 0}, {0, 0, 0}, {1, 0, 0}});
    graph.spine = {{1, 0, 0}, {3, 0, 0}};
    check_layout(graph, lay_out(graph));
}

TEST(GridLayout, RandomGraphs)
{
    for (unsigned seed = 0; seed < 100; ++seed)
    {
        SCOPED_TRACE(testing::Message() << "seed " << seed);
        const GridGraph graph = random_graph(seed, 2 + static_cast<int>(seed % 25));
        const GridLayout layout = lay_out(graph);
        check_layout(graph, layout);
        EXPECT_TRUE(same(layout, lay_out(graph)));
        // Any nodes as a spine: still no wires over each other.
        GridGraph spined = graph;
        std::mt19937 random(seed);
        for (int i = 0; i < 6; ++i)
        {
            const std::uint32_t node = random() % graph.nodes.size();
            spined.spine.push_back({node, static_cast<int>(random() % graph.nodes[node].rows), static_cast<int>(random() % graph.nodes[node].rows)});
        }
        check_layout(spined, lay_out(spined));

        std::size_t crossings = 0;
        for (std::size_t n = 0; n < layout.nets.size(); ++n)
            for (std::size_t m = 0; m < layout.nets.size(); ++m)
                for (const GridLine &flat : layout.nets[n].lines)
                    for (const GridLine &upright : layout.nets[m].lines)
                        crossings += n != m && flat.a.y == flat.b.y && upright.a.x == upright.b.x && flat.a.x <= upright.a.x && upright.a.x <= flat.b.x &&
                                     upright.a.y <= flat.a.y && flat.a.y <= upright.b.y;
        EXPECT_EQ(count_crossings(layout), crossings);
        if (HasFailure())
            break;
    }
}
