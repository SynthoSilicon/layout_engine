#pragma once

// What every GridLayout must hold to, checked line by line.

#include "../grid_layout.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <numeric>
#include <set>
#include <vector>

namespace le::schematic::test
{
    inline bool on_line(const GridPoint &p, const GridLine &line)
    {
        return line.a.x <= p.x && p.x <= line.b.x && line.a.y <= p.y && p.y <= line.b.y;
    }

    /// @brief Whether two lines have a point in common.
    inline bool meet(const GridLine &a, const GridLine &b)
    {
        return a.a.x <= b.b.x && b.a.x <= a.b.x && a.a.y <= b.b.y && b.a.y <= a.b.y;
    }

    inline GridPoint pin_point(const GridGraph &graph, const GridLayout &layout, const GridPin &pin)
    {
        const GridPoint at = layout.nodes[pin.node];
        return {at.x + (pin.side == Side::RIGHT ? graph.nodes[pin.node].width : 0), at.y + kRowPitch * pin.row};
    }

    /// @brief Each net reaches all of its pins in one piece, has its junctions
    /// marked, never touches another net but to cross it, and stays clear of
    /// the nodes; nodes don't overlap.
    inline void check_layout(const GridGraph &graph, const GridLayout &layout)
    {
        ASSERT_EQ(layout.nodes.size(), graph.nodes.size());
        ASSERT_EQ(layout.nets.size(), graph.nets.size());

        struct Box
        {
            int x0, y0, x1, y1;
        };
        std::vector<Box> boxes;
        for (std::size_t i = 0; i < graph.nodes.size(); ++i)
        {
            const GridPoint at = layout.nodes[i];
            boxes.push_back({at.x, at.y - 1, at.x + graph.nodes[i].width, at.y + kRowPitch * graph.nodes[i].rows - 1});
            EXPECT_EQ(at.y % kRowPitch, 0);
            EXPECT_GE(boxes[i].x0, 0);
            EXPECT_GE(boxes[i].y0, 0);
            EXPECT_LE(boxes[i].x1, layout.width);
            EXPECT_LE(boxes[i].y1, layout.height);
            for (std::size_t j = 0; j < i; ++j)
                EXPECT_FALSE(boxes[i].x0 < boxes[j].x1 && boxes[j].x0 < boxes[i].x1 && boxes[i].y0 < boxes[j].y1 && boxes[j].y0 < boxes[i].y1)
                    << "nodes " << j << " and " << i << " overlap";
        }

        for (std::size_t n = 0; n < layout.nets.size(); ++n)
        {
            const std::vector<GridLine> &lines = layout.nets[n].lines;
            for (const GridLine &line : lines)
            {
                ASSERT_TRUE((line.a.x == line.b.x) != (line.a.y == line.b.y)) << "net " << n << " has a slanted or empty line";
                ASSERT_LE(line.a, line.b);
                EXPECT_GE(std::min(line.a.x, line.a.y), 0);
                EXPECT_LE(line.b.x, layout.width);
                EXPECT_LE(line.b.y, layout.height);
                for (std::size_t i = 0; i < boxes.size(); ++i)
                    EXPECT_FALSE(line.a.x < boxes[i].x1 && boxes[i].x0 < line.b.x && line.a.y < boxes[i].y1 && boxes[i].y0 < line.b.y)
                        << "net " << n << " runs through node " << i;
            }

            // In one piece.
            std::vector<std::size_t> piece(lines.size());
            std::iota(piece.begin(), piece.end(), std::size_t{0});
            for (std::size_t pass = 0; pass < lines.size(); ++pass)
            {
                bool changed = false;
                for (std::size_t i = 0; i < lines.size(); ++i)
                    for (std::size_t j = 0; j < i; ++j)
                        if (piece[i] != piece[j] && meet(lines[i], lines[j]))
                        {
                            piece[i] = piece[j] = std::min(piece[i], piece[j]);
                            changed = true;
                        }
                if (!changed)
                    break;
            }
            for (const std::size_t at : piece)
                EXPECT_EQ(at, 0u) << "net " << n << " is in several pieces";
            for (const GridPin &pin : graph.nets[n].pins)
            {
                const GridPoint at = pin_point(graph, layout, pin);
                EXPECT_TRUE(std::ranges::any_of(lines, [&](const GridLine &line) { return line.a == at || line.b == at; }))
                    << "net " << n << " misses node " << pin.node << " row " << pin.row;
            }

            // Wherever three or more ways lead from a point.
            std::set<GridPoint> meetings;
            for (const GridLine &line : lines)
                for (const GridLine &crossed : lines)
                {
                    if (line.a.y != line.b.y || crossed.a.x != crossed.b.x || !meet(line, crossed))
                        continue;
                    const GridPoint p{crossed.a.x, line.a.y};
                    std::set<std::pair<int, int>> ways;
                    for (const GridLine &other : lines)
                        if (on_line(p, other))
                        {
                            if (other.a != p)
                                ways.insert({other.a.x - p.x < 0 ? -1 : 0, other.a.y - p.y < 0 ? -1 : 0});
                            if (other.b != p)
                                ways.insert({other.b.x - p.x > 0 ? 1 : 0, other.b.y - p.y > 0 ? 1 : 0});
                        }
                    if (ways.size() >= 3)
                        meetings.insert(p);
                }
            const std::set<GridPoint> marked(layout.nets[n].junctions.begin(), layout.nets[n].junctions.end());
            EXPECT_EQ(marked, meetings) << "net " << n;
        }

        // Two nets: only crossings, inside both lines.
        for (std::size_t n = 0; n < layout.nets.size(); ++n)
            for (std::size_t m = 0; m < n; ++m)
                for (const GridLine &a : layout.nets[n].lines)
                    for (const GridLine &b : layout.nets[m].lines)
                    {
                        if (!meet(a, b))
                            continue;
                        EXPECT_NE(a.a.x == a.b.x, b.a.x == b.b.x) << "nets " << m << " and " << n << " overlap";
                        const GridLine &flat = a.a.y == a.b.y ? a : b;
                        const GridLine &upright = a.a.y == a.b.y ? b : a;
                        EXPECT_TRUE(flat.a.x < upright.a.x && upright.a.x < flat.b.x && upright.a.y < flat.a.y && flat.a.y < upright.b.y)
                            << "nets " << m << " and " << n << " touch at (" << upright.a.x << ", " << flat.a.y << ")";
                    }
    }
}
