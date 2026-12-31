#include "grid_layout.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <tuple>
#include <utility>

namespace le::schematic
{
    namespace
    {
        // How often the ordering and the straightening go over all columns.
        // Both keep the best result they saw. Each round of the ordering starts
        // with sweeps that look at one side only: they bring connected things
        // together, but go back and forth, which looking at both settles.
        constexpr int kOrderSweeps = 60;
        constexpr int kRound = 10;
        constexpr int kOneSidedSweeps = 3;
        constexpr int kSweepsWithoutGain = 20;
        constexpr int kSwapSweeps = 40;
        constexpr int kSwapsWithoutGain = 8;
        constexpr int kStraightenSweeps = 6;
        // The ordering starts anew until it has gone over this many items.
        constexpr std::size_t kStartItems = 3000;
        constexpr std::size_t kMostStarts = 8;
        // Above these sizes, the steps that compare every pair are left out.
        constexpr std::size_t kMaxSwapColumn = 400;
        constexpr std::size_t kMaxPairedTrunks = 400;

        // One group of connected nodes, laid out on its own.
        //
        // Channel k is the space before column k, so the last channel is after
        // the last column. A net is in every channel from its first pin's to
        // its last's, and in each column between those it takes a row of its
        // own, a pass, which is ordered and placed like a node.
        class GroupLayout
        {
        public:
            GroupLayout(const GridGraph &graph, const GridOptions &options, std::vector<std::uint32_t> nodes, std::vector<std::uint32_t> nets,
                        std::vector<std::uint32_t> &local)
                : graph_(graph), options_(options), node_ids_(std::move(nodes)), net_ids_(std::move(nets)), local_(local)
            {
                for (std::uint32_t i = 0; i < node_ids_.size(); ++i)
                    local_[node_ids_[i]] = i;
                std::set<std::uint32_t> seen;
                for (const SpineStep &step : graph.spine)
                    if (const std::uint32_t at = local_[step.node]; at < node_ids_.size() && node_ids_[at] == step.node && node(at).column == Column::ANY && seen.insert(at).second)
                        spine_.push_back({at, step.in_row, step.out_row});
            }

            // Writes this group's part of `layout`, at (0, 0); returns its size.
            GridPoint run(GridLayout &layout)
            {
                assign_columns();
                add_passes();
                pin_spine();
                order_columns();
                place_rows();
                return route(layout);
            }

        private:
            struct Item
            {
                int column = 0;
                int rows = 1;
                bool pass = false;
                int order = 0; // its position in its column
                int y = 0;     // in rows
                std::optional<int> pinned; // the y it has to have, on the spine
            };
            struct End
            {
                int item = 0;
                int row = 0;
            };
            // One net in one channel: its ends in the column before and after.
            struct Trunk
            {
                int net = 0;
                std::vector<End> left;
                std::vector<End> right;
            };
            // Where an item meets a trunk.
            struct Link
            {
                int trunk = 0;
                int row = 0;
            };

            const GridNode &node(std::size_t i) const { return graph_.nodes[node_ids_[i]]; }
            const std::vector<GridPin> &pins(std::size_t net) const { return graph_.nets[net_ids_[net]].pins; }

            // Nodes in an order in which most nets run forwards; what still
            // runs backwards is feedback. Takes away, over and over, a node
            // that drives nothing left (to the end), one nothing left drives
            // (to the start), else, breaking a loop, the one that drives the
            // most more than it loads.
            std::vector<int> signal_order(const std::vector<std::vector<int>> &driven, const std::vector<std::vector<int>> &loading) const
            {
                const int count = static_cast<int>(node_ids_.size());
                // How many drivers and loads each net has left.
                std::vector<int> drivers(net_ids_.size(), 0);
                std::vector<int> loads(net_ids_.size(), 0);
                std::vector<int> fanin(count, 0);
                std::vector<int> fanout(count, 0);
                for (std::size_t n = 0; n < net_ids_.size(); ++n)
                    for (const GridPin &pin : pins(n))
                        ++(pin.side == Side::RIGHT ? drivers : loads)[n];
                for (int i = 0; i < count; ++i)
                {
                    for (const int net : loading[i])
                        fanin[i] += drivers[net];
                    for (const int net : driven[i])
                        fanout[i] += loads[net];
                }

                // (0 for one at an end, else 1; what it loads more than it
                // drives; the node).
                using Key = std::tuple<int, int, int>;
                const auto key = [&](int i)
                {
                    // Held nodes go first and last whatever they connect to.
                    const bool end = fanin[i] == 0 || fanout[i] == 0 || node(i).column != Column::ANY;
                    return Key{!end, end ? 0 : fanin[i] - fanout[i], i};
                };
                std::set<Key> left;
                for (int i = 0; i < count; ++i)
                    left.insert(key(i));
                std::vector<char> gone(count, 0);
                const auto change = [&](int i, std::vector<int> &degrees, int by)
                {
                    if (gone[i])
                        return;
                    left.erase(key(i));
                    degrees[i] -= by;
                    left.insert(key(i));
                };

                std::vector<int> start;
                std::vector<int> end;
                while (!left.empty())
                {
                    const int at = std::get<2>(*left.begin());
                    left.erase(left.begin());
                    gone[at] = 1;
                    const bool last = node(at).column == Column::LAST || (node(at).column == Column::ANY && fanout[at] == 0 && fanin[at] > 0);
                    (last ? end : start).push_back(at);
                    for (const int net : driven[at])
                    {
                        --drivers[net];
                        for (const GridPin &pin : pins(net))
                            if (pin.side == Side::LEFT)
                                change(static_cast<int>(local_[pin.node]), fanin, 1);
                    }
                    for (const int net : loading[at])
                    {
                        --loads[net];
                        for (const GridPin &pin : pins(net))
                            if (pin.side == Side::RIGHT)
                                change(static_cast<int>(local_[pin.node]), fanout, 1);
                    }
                }
                start.insert(start.end(), end.rbegin(), end.rend());
                return start;
            }

            void assign_columns()
            {
                const std::size_t count = node_ids_.size();
                std::vector<std::vector<int>> driven(count);
                std::vector<std::vector<int>> loading(count);
                for (std::size_t n = 0; n < net_ids_.size(); ++n)
                    for (const GridPin &pin : pins(n))
                        (pin.side == Side::RIGHT ? driven : loading)[local_[pin.node]].push_back(static_cast<int>(n));
                std::vector<int> order = signal_order(driven, loading);
                // The spine's nodes trade places so that they are in its order.
                std::vector<int> on_spine(count, -1); // its place there
                for (std::size_t i = 0; i < spine_.size(); ++i)
                    on_spine[spine_[i].node] = static_cast<int>(i);
                const auto next_on_spine = [&](int at)
                { return on_spine[at] >= 0 && on_spine[at] + 1 < static_cast<int>(spine_.size()) ? static_cast<int>(spine_[on_spine[at] + 1].node) : -1; };
                std::vector<std::size_t> places;
                for (std::size_t i = 0; i < order.size(); ++i)
                    if (on_spine[order[i]] >= 0)
                        places.push_back(i);
                for (std::size_t i = 0; i < places.size(); ++i)
                    order[places[i]] = static_cast<int>(spine_[i].node);
                std::vector<int> rank(count);
                for (std::size_t i = 0; i < order.size(); ++i)
                    rank[order[i]] = static_cast<int>(i);

                const bool has_first = std::ranges::any_of(node_ids_, [&](std::uint32_t id) { return graph_.nodes[id].column == Column::FIRST; });
                const auto held = [&](int i) { return node(i).column != Column::ANY; };
                columns_of_.assign(count, 0);
                for (std::size_t i = 0; i < count; ++i)
                    if (!held(static_cast<int>(i)) && has_first)
                        columns_of_[i] = 1;

                // As far left as its drivers let each node be.
                for (const int from : order)
                {
                    if (const int next = next_on_spine(from); next >= 0)
                        columns_of_[next] = std::max(columns_of_[next], columns_of_[from] + 1);
                    for (const int net : driven[from])
                        for (const GridPin &pin : pins(net))
                        {
                            const int to = static_cast<int>(local_[pin.node]);
                            if (pin.side == Side::LEFT && !held(to) && rank[to] > rank[from])
                                columns_of_[to] = std::max(columns_of_[to], columns_of_[from] + 1);
                        }
                }
                int last = has_first ? 1 : 0;
                for (std::size_t i = 0; i < count; ++i)
                    if (!held(static_cast<int>(i)))
                        last = std::max(last, columns_of_[i] + 1);
                for (std::size_t i = 0; i < count; ++i)
                    if (node(i).column == Column::LAST)
                        columns_of_[i] = last;

                // Then right, towards its loads, where that shortens nets by
                // at least what it lengthens others. A net that reaches
                // further than the node anyway, as a clock does, gets no
                // longer: registers line up.
                std::vector<int> reach(net_ids_.size(), 0);
                for (std::size_t n = 0; n < net_ids_.size(); ++n)
                    for (const GridPin &pin : pins(n))
                        reach[n] = std::max(reach[n], columns_of_[local_[pin.node]] + (pin.side == Side::RIGHT ? 1 : 0));
                for (auto it = order.rbegin(); it != order.rend(); ++it)
                {
                    const int at = *it;
                    if (held(at) || driven[at].empty())
                        continue;
                    int nearest = std::numeric_limits<int>::max();
                    for (const int net : driven[at])
                        for (const GridPin &pin : pins(net))
                        {
                            const int to = static_cast<int>(local_[pin.node]);
                            if (pin.side == Side::LEFT && rank[to] > rank[at] && node(to).column != Column::FIRST)
                                nearest = std::min(nearest, columns_of_[to]);
                        }
                    if (nearest == std::numeric_limits<int>::max())
                        continue;
                    if (const int next = next_on_spine(at); next >= 0)
                        nearest = std::min(nearest, columns_of_[next]);
                    const int from = columns_of_[at];
                    int best = 0;
                    for (int column = from + 1; column < nearest; ++column)
                    {
                        int gain = (column - from) * static_cast<int>(driven[at].size());
                        for (const int net : loading[at])
                            if (pins(net).size() > 1)
                                gain -= std::max(0, column - reach[net]);
                        if (gain < best)
                            break; // it only falls from here
                        best = gain;
                        columns_of_[at] = column;
                    }
                    for (const int net : loading[at])
                        reach[net] = std::max(reach[net], columns_of_[at]);
                }

                // Leaves no column empty, as the moves can.
                std::vector<int> used(columns_of_);
                std::ranges::sort(used);
                used.erase(std::unique(used.begin(), used.end()), used.end());
                for (int &column : columns_of_)
                    column = static_cast<int>(std::ranges::lower_bound(used, column) - used.begin());
                column_count_ = static_cast<int>(used.size());
            }

            // The y of the spine's nodes, and of the passes between them.
            void pin_spine()
            {
                int y = 0;
                for (std::size_t i = 0; i < spine_.size(); ++i)
                {
                    const SpineStep &step = spine_[i];
                    Item &item = items_[step.node];
                    item.pinned = y - (i > 0 ? step.in_row : step.out_row);
                    y = *item.pinned + step.out_row;
                    if (i + 1 == spine_.size())
                        break;
                    const SpineStep &next = spine_[i + 1];
                    // Its next wire, if one net has both pins.
                    int from = static_cast<int>(step.node);
                    for (int column = columns_of_[step.node]; column < columns_of_[next.node] && from >= 0; ++column)
                    {
                        const int row = column == columns_of_[step.node] ? step.out_row : 0;
                        const auto leaves = std::ranges::find(links_after_[from], row, &Link::row);
                        if (leaves == links_after_[from].end())
                            break;
                        const Trunk &trunk = channels_[column + 1][leaves->trunk];
                        const auto pass = std::ranges::find_if(trunk.right, [&](const End &end) { return items_[end.item].pass; });
                        from = pass == trunk.right.end() ? -1 : pass->item;
                        if (from >= 0 && column + 1 < columns_of_[next.node] && pins_together(trunk.net, step, next))
                            items_[from].pinned = y;
                    }
                }
            }
            bool pins_together(int net, const SpineStep &from, const SpineStep &to) const
            {
                bool drives = false;
                bool loads = false;
                for (const GridPin &pin : pins(net))
                {
                    drives |= pin.side == Side::RIGHT && local_[pin.node] == from.node && pin.row == from.out_row;
                    loads |= pin.side == Side::LEFT && local_[pin.node] == to.node && pin.row == to.in_row;
                }
                return drives && loads;
            }

            void add_passes()
            {
                columns_.resize(column_count_);
                channels_.resize(column_count_ + 1);
                const auto add_item = [&](Item item)
                {
                    item.order = static_cast<int>(columns_[item.column].size());
                    columns_[item.column].push_back(static_cast<int>(items_.size()));
                    items_.push_back(item);
                };
                for (std::size_t i = 0; i < node_ids_.size(); ++i)
                    add_item({.column = columns_of_[i], .rows = std::max(1, node(i).rows)});

                for (std::size_t n = 0; n < net_ids_.size(); ++n)
                {
                    if (pins(n).empty())
                        continue;
                    const auto channel_of = [&](const GridPin &pin) { return columns_of_[local_[pin.node]] + (pin.side == Side::RIGHT ? 1 : 0); };
                    int first = column_count_;
                    int last = 0;
                    for (const GridPin &pin : pins(n))
                    {
                        first = std::min(first, channel_of(pin));
                        last = std::max(last, channel_of(pin));
                    }
                    std::vector<Trunk> trunks(last - first + 1);
                    for (const GridPin &pin : pins(n))
                    {
                        assert(pin.row >= 0 && pin.row < graph_.nodes[pin.node].rows);
                        Trunk &trunk = trunks[channel_of(pin) - first];
                        (pin.side == Side::RIGHT ? trunk.left : trunk.right).push_back({static_cast<int>(local_[pin.node]), pin.row});
                    }
                    for (int column = first; column < last; ++column)
                    {
                        const End end{static_cast<int>(items_.size()), 0};
                        add_item({.column = column, .pass = true});
                        trunks[column - first].right.push_back(end);
                        trunks[column + 1 - first].left.push_back(end);
                    }
                    for (int channel = first; channel <= last; ++channel)
                    {
                        trunks[channel - first].net = static_cast<int>(n);
                        channels_[channel].push_back(std::move(trunks[channel - first]));
                    }
                }

                links_before_.resize(items_.size());
                links_after_.resize(items_.size());
                for (const std::vector<Trunk> &channel : channels_)
                    for (std::size_t t = 0; t < channel.size(); ++t)
                    {
                        for (const End &end : channel[t].left)
                            links_after_[end.item].push_back({static_cast<int>(t), end.row});
                        for (const End &end : channel[t].right)
                            links_before_[end.item].push_back({static_cast<int>(t), end.row});
                    }
            }

            // --- The order of the items in each column ---

            // Each end's place in its column, counted in rows with none left
            // free: near enough to where it will be to compare ends by.
            void number_column(int column)
            {
                int at = 0;
                for (std::size_t i = 0; i < columns_[column].size(); ++i)
                {
                    Item &item = items_[columns_[column][i]];
                    item.order = static_cast<int>(i);
                    item.y = at;
                    at += item.rows;
                }
            }
            int place(const End &end) const { return items_[end.item].y + end.row; }

            std::size_t channel_crossings(const std::vector<Trunk> &channel) const
            {
                std::vector<std::pair<int, int>> edges;
                for (const Trunk &trunk : channel)
                {
                    if (trunk.left.empty() || trunk.right.empty())
                        continue;
                    for (const End &right : trunk.right)
                        edges.emplace_back(place(trunk.left.front()), place(right));
                    for (std::size_t i = 1; i < trunk.left.size(); ++i)
                        edges.emplace_back(place(trunk.left[i]), place(trunk.right.front()));
                }
                std::ranges::sort(edges);
                int most = 0;
                for (const auto &edge : edges)
                    most = std::max(most, edge.second);
                // tree sums, by right end, the edges already passed.
                std::vector<std::size_t> tree(most + 2, 0);
                std::size_t crossings = 0;
                for (std::size_t i = 0; i < edges.size(); ++i)
                {
                    std::size_t not_after = 0;
                    for (int at = edges[i].second + 1; at > 0; at -= at & -at)
                        not_after += tree[at];
                    crossings += i - not_after;
                    for (int at = edges[i].second + 1; at < static_cast<int>(tree.size()); at += at & -at)
                        ++tree[at];
                }
                return crossings + turn_crossings(channel);
            }
            // The lines that nets which turn back in a channel cut off: those
            // that start between two of a net's ends on the same side.
            std::size_t turn_crossings(const std::vector<Trunk> &channel) const
            {
                std::size_t total = 0;
                for (const bool left : {true, false})
                {
                    std::vector<int> places;
                    for (const Trunk &trunk : channel)
                        for (const End &end : left ? trunk.left : trunk.right)
                            places.push_back(place(end));
                    std::ranges::sort(places);
                    for (const Trunk &trunk : channel)
                    {
                        const std::vector<End> &ends = left ? trunk.left : trunk.right;
                        if (ends.size() < 2 || !(left ? trunk.right : trunk.left).empty())
                            continue;
                        const auto [low, high] = extent(trunk);
                        total += static_cast<std::size_t>(std::ranges::lower_bound(places, high) - std::ranges::lower_bound(places, low)) + 1 - ends.size();
                    }
                }
                return total;
            }
            std::size_t crossings() const
            {
                std::size_t total = 0;
                for (const std::vector<Trunk> &channel : channels_)
                    total += channel_crossings(channel);
                return total;
            }

            // Sorts a column by where its nets come from and go to: the ends
            // of each on one side or both, each side counting the same.
            void sort_column(int column, bool before, bool after)
            {
                std::vector<std::pair<double, int>> keys;
                keys.reserve(columns_[column].size());
                for (const int at : columns_[column])
                {
                    double sum = 0;
                    int sides = 0;
                    for (const bool left : {true, false})
                    {
                        if (!(left ? before : after))
                            continue;
                        double side_sum = 0;
                        std::size_t count = 0;
                        for (const Link &link : (left ? links_before_ : links_after_)[at])
                        {
                            const Trunk &trunk = channels_[left ? column : column + 1][link.trunk];
                            const std::vector<End> &across = left ? trunk.left : trunk.right;
                            // A net that turns back has its ends on this side only.
                            for (const End &end : across.empty() ? (left ? trunk.right : trunk.left) : across)
                                if (end.item != at)
                                {
                                    side_sum += place(end) - link.row;
                                    ++count;
                                }
                        }
                        if (count > 0)
                        {
                            sum += side_sum / static_cast<double>(count);
                            ++sides;
                        }
                    }
                    keys.emplace_back(sides ? sum / sides : items_[at].y, at);
                }
                std::ranges::stable_sort(keys, {}, &std::pair<double, int>::first);
                for (std::size_t i = 0; i < keys.size(); ++i)
                    columns_[column][i] = keys[i].second;
                number_column(column);
            }

            // Swaps neighbours in a column while that takes crossings away.
            // With `even`, first goes over it once swapping those that cross
            // as much either way: a net that passes many columns on the wrong
            // side of a node only gains once all its passes have moved.
            void swap_neighbours(int column, bool even)
            {
                std::vector<int> &order = columns_[column];
                if (order.size() < 2 || order.size() > kMaxSwapColumn)
                    return;
                // Each item's far ends, before and after, sorted.
                std::vector<std::array<std::vector<int>, 2>> ends(order.size());
                for (std::size_t i = 0; i < order.size(); ++i)
                {
                    for (const Link &link : links_before_[order[i]])
                        for (const End &end : channels_[column][link.trunk].left)
                            ends[i][0].push_back(place(end));
                    for (const Link &link : links_after_[order[i]])
                        for (const End &end : channels_[column + 1][link.trunk].right)
                            ends[i][1].push_back(place(end));
                    std::ranges::sort(ends[i][0]);
                    std::ranges::sort(ends[i][1]);
                }
                const auto crossed = [](const std::vector<int> &upper, const std::vector<int> &lower)
                {
                    std::size_t total = 0;
                    std::size_t below = 0;
                    for (const int end : upper)
                    {
                        while (below < lower.size() && lower[below] < end)
                            ++below;
                        total += below;
                    }
                    return total;
                };
                bool changed = false;
                for (bool again = true; again; even = false)
                {
                    again = even;
                    for (std::size_t i = 0; i + 1 < order.size(); ++i)
                    {
                        const std::size_t now = crossed(ends[i][0], ends[i + 1][0]) + crossed(ends[i][1], ends[i + 1][1]);
                        const std::size_t swapped = crossed(ends[i + 1][0], ends[i][0]) + crossed(ends[i + 1][1], ends[i][1]);
                        if (swapped < now || (even && swapped == now))
                        {
                            std::swap(order[i], order[i + 1]);
                            std::swap(ends[i], ends[i + 1]);
                            again = changed = true;
                        }
                    }
                }
                if (changed)
                    number_column(column);
            }

            // Starts from the order given, then, for a graph small enough to
            // do so quickly, from others: where the sweeps end depends on
            // where they start, which is only the order of the netlist.
            void order_columns()
            {
                const std::size_t starts = std::clamp<std::size_t>(kStartItems / std::max<std::size_t>(1, items_.size()), 1, kMostStarts);
                std::minstd_rand random; // always the same numbers
                std::size_t fewest = std::numeric_limits<std::size_t>::max();
                std::vector<std::vector<int>> best;
                for (std::size_t start = 0; start < starts && fewest > 0; ++start)
                {
                    if (start > 0)
                        for (std::vector<int> &column : columns_)
                            for (std::size_t i = column.size(); i > 1; --i)
                                std::swap(column[i - 1], column[random() % i]);
                    const std::size_t found = improve_order();
                    if (found >= fewest)
                        continue; // as good is not enough to leave the netlist's order
                    fewest = found;
                    best = columns_;
                }
                columns_ = std::move(best);
                for (int column = 0; column < column_count_; ++column)
                    number_column(column);
            }

            // Leaves the best order found from the one there is; returns its
            // crossings.
            std::size_t improve_order()
            {
                for (int column = 0; column < column_count_; ++column)
                    number_column(column);
                // Of orders that cross as little, the one with the shorter wires.
                std::pair fewest{crossings(), bends().first};
                std::vector<std::vector<int>> best = columns_;
                const auto keep_if_better = [&]
                {
                    const std::pair now{crossings(), bends().first};
                    if (now >= fewest)
                        return false;
                    fewest = now;
                    best = columns_;
                    return true;
                };
                const auto back_to_best = [&]
                {
                    columns_ = best;
                    for (int column = 0; column < column_count_; ++column)
                        number_column(column);
                };
                int without_gain = 0;
                for (int sweep = 0; sweep < kOrderSweeps && without_gain < kSweepsWithoutGain; ++sweep)
                {
                    const bool both = sweep % kRound >= kOneSidedSweeps;
                    if (sweep % 2 == 0)
                        for (int column = both ? 0 : 1; column < column_count_; ++column)
                            sort_column(column, true, both);
                    else
                        for (int column = column_count_ - (both ? 1 : 2); column >= 0; --column)
                            sort_column(column, both, true);
                    for (int column = 0; column < column_count_; ++column)
                        swap_neighbours(column, false);
                    without_gain = keep_if_better() ? 0 : without_gain + 1;
                }
                back_to_best();
                // Then swaps alone, which keep what the sorting would undo.
                without_gain = 0;
                for (int sweep = 0; sweep < kSwapSweeps && without_gain < kSwapsWithoutGain; ++sweep)
                {
                    // After each sweep with even swaps, one without shows
                    // what they gained, before the next could undo them.
                    const bool even = sweep % 2 == 0;
                    if (sweep / 2 % 2 == 0)
                        for (int column = 0; column < column_count_; ++column)
                            swap_neighbours(column, even);
                    else
                        for (int column = column_count_ - 1; column >= 0; --column)
                            swap_neighbours(column, even);
                    without_gain = keep_if_better() ? 0 : without_gain + 1;
                }
                back_to_best();
                return fewest.first;
            }

            // --- The rows ---

            struct Wish
            {
                int y = 0;
                int weight = 0;
            };
            static int median(std::vector<Wish> &wishes)
            {
                std::ranges::sort(wishes, {}, &Wish::y);
                int total = 0;
                for (const Wish &wish : wishes)
                    total += wish.weight;
                int passed = 0;
                for (const Wish &wish : wishes)
                    if ((passed += wish.weight) * 2 >= total)
                        return wish.y;
                return wishes.back().y;
            }

            int gap(int upper, int lower) const { return items_[upper].pass && items_[lower].pass ? 0 : std::max(0, options_.node_gap); }

            // Moves a column's items, in their order, as near as they can get
            // to the rows at which their nets would be straight. The least sum
            // of distances under an order: items that want to pass each other
            // move as one block, to the median of what they want.
            void straighten_column(int column, bool before, bool after)
            {
                const std::vector<int> &order = columns_[column];
                struct Block
                {
                    std::size_t first;
                    std::vector<Wish> wishes; // sorted
                    int y;
                };
                std::vector<int> offsets(order.size(), 0);
                for (std::size_t i = 1; i < order.size(); ++i)
                    offsets[i] = offsets[i - 1] + items_[order[i - 1]].rows + gap(order[i - 1], order[i]);

                std::vector<Block> blocks;
                std::vector<Wish> wishes;
                std::vector<Wish> far;
                for (std::size_t i = 0; i < order.size(); ++i)
                {
                    const Item &item = items_[order[i]];
                    wishes.clear();
                    const auto add = [&](const std::vector<Link> &links, const std::vector<Trunk> &channel, bool left)
                    {
                        for (const Link &link : links)
                        {
                            // A net that turns back has its other ends in this
                            // column; the nearer they are, the shorter the turn.
                            const Trunk &trunk = channel[link.trunk];
                            const std::vector<End> &across = left ? trunk.left : trunk.right;
                            const std::vector<End> &ends = across.empty() ? (left ? trunk.right : trunk.left) : across;
                            far.clear();
                            bool to_pass = false;
                            for (const End &end : ends)
                            {
                                if (end.item == order[i])
                                    continue;
                                far.push_back({place(end), 1});
                                to_pass |= items_[end.item].pass;
                            }
                            if (far.empty())
                                continue;
                            // Bends in a long wire are the most disturbing.
                            wishes.push_back({median(far) - link.row, item.pass && to_pass ? 8 : item.pass || to_pass ? 2 : 1 + (ends.size() == 1)});
                        }
                    };
                    if (before)
                        add(links_before_[order[i]], channels_[column], true);
                    if (after)
                        add(links_after_[order[i]], channels_[column + 1], false);
                    int weight = 0;
                    for (const Wish &wish : wishes)
                        weight += wish.weight;
                    // More than all that any others can want.
                    constexpr int kPinned = 1 << 24;
                    const Wish own = item.pinned ? Wish{*item.pinned, kPinned} : wishes.empty() ? Wish{item.y, 1} : Wish{median(wishes), weight};
                    blocks.push_back({i, {{own.y - offsets[i], own.weight}}, own.y - offsets[i]});
                    while (blocks.size() > 1 && blocks[blocks.size() - 2].y > blocks.back().y)
                    {
                        Block &into = blocks[blocks.size() - 2];
                        const auto middle = static_cast<std::ptrdiff_t>(into.wishes.size());
                        into.wishes.insert(into.wishes.end(), blocks.back().wishes.begin(), blocks.back().wishes.end());
                        std::ranges::inplace_merge(into.wishes, into.wishes.begin() + middle, {}, &Wish::y);
                        blocks.pop_back();
                        blocks.back().y = median(blocks.back().wishes);
                    }
                }
                for (std::size_t b = 0; b < blocks.size(); ++b)
                {
                    const std::size_t end = b + 1 < blocks.size() ? blocks[b + 1].first : order.size();
                    for (std::size_t i = blocks[b].first; i < end; ++i)
                        items_[order[i]].y = blocks[b].y + offsets[i];
                }
            }

            // The length of the wires' vertical parts, and how many there are.
            std::pair<long, long> bends() const
            {
                long length = 0;
                long count = 0;
                for (const std::vector<Trunk> &channel : channels_)
                    for (const Trunk &trunk : channel)
                    {
                        const auto [low, high] = extent(trunk);
                        length += high - low;
                        count += high > low;
                    }
                return {length, count};
            }
            std::pair<int, int> extent(const Trunk &trunk) const
            {
                int low = std::numeric_limits<int>::max();
                int high = std::numeric_limits<int>::min();
                for (const std::vector<End> *ends : {&trunk.left, &trunk.right})
                    for (const End &end : *ends)
                    {
                        low = std::min(low, place(end));
                        high = std::max(high, place(end));
                    }
                return {low, high};
            }

            void place_rows()
            {
                for (std::vector<int> &order : columns_)
                {
                    int at = 0;
                    for (std::size_t i = 0; i < order.size(); ++i)
                    {
                        if (i > 0)
                            at += items_[order[i - 1]].rows + gap(order[i - 1], order[i]);
                        items_[order[i]].y = at;
                    }
                }
                std::vector<int> best;
                long least = std::numeric_limits<long>::max();
                const auto keep_if_better = [&]
                {
                    const auto [length, count] = bends();
                    if (const long cost = length + 4 * count; cost < least)
                    {
                        least = cost;
                        best.clear();
                        for (const Item &item : items_)
                            best.push_back(item.y);
                    }
                };
                for (int sweep = 0; sweep < kStraightenSweeps; ++sweep)
                {
                    // One side at a time first, to line things up from end to
                    // end; then both.
                    const bool both = sweep * 2 >= kStraightenSweeps;
                    if (sweep % 2 == 0)
                        for (int column = 0; column < column_count_; ++column)
                            straighten_column(column, true, both);
                    else
                        for (int column = column_count_ - 1; column >= 0; --column)
                            straighten_column(column, both, true);
                    keep_if_better();
                }
                for (std::size_t i = 0; i < items_.size(); ++i)
                    items_[i].y = best[i];
            }

            // --- The wires ---

            // The vertical part of a net in a channel, or, when it needs two,
            // one of them: `left` and `right` are the y of the horizontal
            // lines that reach it from each side.
            struct Vertical
            {
                int net = 0;
                std::vector<int> left;
                std::vector<int> right;
                int low = 0;
                int high = 0;
                int track = 0;
                int after = -1; // the first part, for a second one: joined to it at its left[0]

                void measure()
                {
                    low = std::numeric_limits<int>::max();
                    high = std::numeric_limits<int>::min();
                    for (std::vector<int> *ends : {&left, &right})
                    {
                        std::ranges::sort(*ends);
                        if (!ends->empty())
                        {
                            low = std::min(low, ends->front());
                            high = std::max(high, ends->back());
                        }
                    }
                }
            };

            static int within(const std::vector<int> &sorted, int low, int high)
            {
                return static_cast<int>(std::ranges::upper_bound(sorted, high) - std::ranges::lower_bound(sorted, low));
            }

            // Gives every vertical its track, splitting those that need it.
            //
            // Where one net's line from the left and another's to the right
            // are at the same y, the first net's vertical has to be left of
            // the second's, or the lines would overlap. Nets can demand that
            // of each other in a ring; then one is split in two, joined at an
            // odd y, where no pin is: its first part can go before and its
            // second after all others. Among the orders this leaves, the
            // verticals that cross the fewest lines by going first do.
            static int assign_tracks(std::vector<Vertical> &verticals)
            {
                std::map<int, int> right_at; // the vertical with a line to the right at a y
                std::set<int> joints;
                for (std::size_t i = 0; i < verticals.size(); ++i)
                    for (const int y : verticals[i].right)
                        right_at[y] = static_cast<int>(i);

                // later[i]: those that must come after i. waits[i]: how many
                // that must come before it are still to be placed.
                std::vector<std::vector<int>> later(verticals.size());
                std::vector<int> waits(verticals.size(), 0);
                for (std::size_t i = 0; i < verticals.size(); ++i)
                    for (const int y : verticals[i].left)
                        if (const auto it = right_at.find(y); it != right_at.end() && it->second != static_cast<int>(i))
                        {
                            later[i].push_back(it->second);
                            ++waits[it->second];
                        }

                // What placing i before j costs, less the other way round.
                const auto preference = [&](const Vertical &i, const Vertical &j)
                {
                    const int before = within(j.left, i.low, i.high) + within(i.right, j.low, j.high);
                    const int after = within(i.left, j.low, j.high) + within(j.right, i.low, i.high);
                    return before - after;
                };
                const bool paired = verticals.size() <= kMaxPairedTrunks;
                std::vector<long> cost(verticals.size(), 0);
                if (paired)
                    for (std::size_t i = 0; i < verticals.size(); ++i)
                        for (std::size_t j = i + 1; j < verticals.size(); ++j)
                        {
                            const int difference = preference(verticals[i], verticals[j]);
                            cost[i] += difference;
                            cost[j] -= difference;
                        }

                std::vector<int> open(verticals.size());
                std::iota(open.begin(), open.end(), 0);
                std::vector<int> placed;
                int tracks = 0;
                while (!open.empty())
                {
                    const auto better = [&](int a, int b)
                    {
                        if (cost[a] != cost[b])
                            return cost[a] < cost[b];
                        return std::pair(verticals[a].low, a) < std::pair(verticals[b].low, b);
                    };
                    int next = -1;
                    for (const int i : open)
                        if (waits[i] == 0 && (next < 0 || better(i, next)))
                            next = i;
                    if (next < 0)
                    {
                        // A ring: split the one that waits for the fewest.
                        for (const int i : open)
                            if (!verticals[i].left.empty() && (next < 0 || waits[i] < waits[next]))
                                next = i;
                        const int second = static_cast<int>(verticals.size());
                        Vertical rest{.net = verticals[next].net, .right = std::move(verticals[next].right), .after = next};
                        verticals[next].right.clear();
                        const int middle = verticals[next].left[verticals[next].left.size() / 2];
                        int joint = middle + 1;
                        for (int step = 1; joints.contains(joint); ++step)
                            joint = middle + (step % 2 ? -1 : 1) * (step / 2 * 2 + 1);
                        joints.insert(joint);
                        verticals[next].right.push_back(joint);
                        rest.left.push_back(joint);
                        rest.measure();
                        verticals[next].measure();
                        // Whatever `next` waited for, its second part does now.
                        later.emplace_back();
                        waits.push_back(waits[next] + 1);
                        waits[next] = 0;
                        for (std::vector<int> &all : later)
                            std::ranges::replace(all, next, second);
                        later[next].push_back(second);
                        cost.push_back(cost[next]);
                        verticals.push_back(std::move(rest));
                        open.push_back(second);
                    }

                    Vertical &vertical = verticals[next];
                    vertical.track = 0;
                    for (const int i : placed)
                    {
                        const Vertical &other = verticals[i];
                        const bool must = std::ranges::find(later[i], next) != later[i].end();
                        if (must || (other.low <= vertical.high && vertical.low <= other.high))
                            vertical.track = std::max(vertical.track, other.track + 1);
                    }
                    tracks = std::max(tracks, vertical.track + 1);
                    placed.push_back(next);
                    std::erase(open, next);
                    for (const int after : later[next])
                        --waits[after];
                    if (paired)
                        for (const int i : open)
                            cost[i] -= preference(verticals[i], vertical);
                }
                return tracks;
            }

            GridPoint route(GridLayout &layout)
            {
                // Rows to y, then the tracks, which say how wide channels are.
                for (Item &item : items_)
                    item.y *= kRowPitch;
                const auto y_of = [&](const End &end) { return items_[end.item].y + end.row * kRowPitch; };

                std::vector<int> column_x(column_count_);
                std::vector<int> column_width(column_count_, 1);
                for (std::size_t i = 0; i < node_ids_.size(); ++i)
                    column_width[columns_of_[i]] = std::max(column_width[columns_of_[i]], node(i).width);
                std::vector<int> channel_x(column_count_ + 1);
                std::vector<std::vector<Vertical>> channels(column_count_ + 1);
                int x = 0;
                for (int k = 0; k <= column_count_; ++k)
                {
                    for (const Trunk &trunk : channels_[k])
                    {
                        Vertical vertical{.net = trunk.net};
                        for (const End &end : trunk.left)
                            vertical.left.push_back(y_of(end));
                        for (const End &end : trunk.right)
                            vertical.right.push_back(y_of(end));
                        vertical.measure();
                        if (vertical.low < vertical.high)
                            channels[k].push_back(std::move(vertical));
                    }
                    const int tracks = assign_tracks(channels[k]);
                    channel_x[k] = x;
                    const bool outer = k == 0 || k == column_count_;
                    x += tracks > 0 ? 2 * tracks + 2 : channels_[k].empty() && outer ? 0 : outer ? 2 : 4;
                    if (k < column_count_)
                    {
                        column_x[k] = x;
                        x += column_width[k];
                    }
                }
                const int width = x;

                for (std::size_t i = 0; i < node_ids_.size(); ++i)
                {
                    const int column = columns_of_[i];
                    const int spare = column_width[column] - node(i).width;
                    const int left = node(i).column == Column::FIRST ? spare : node(i).column == Column::LAST ? 0 : spare / 2;
                    layout.nodes[node_ids_[i]] = {column_x[column] + left, items_[i].y};
                }

                // The x at which an item's wire starts, going right or left.
                const auto right_edge = [&](const End &end)
                {
                    const Item &item = items_[end.item];
                    return item.pass ? column_x[item.column] : layout.nodes[node_ids_[end.item]].x + node(end.item).width;
                };
                const auto left_edge = [&](const End &end)
                {
                    const Item &item = items_[end.item];
                    return item.pass ? column_x[item.column] : layout.nodes[node_ids_[end.item]].x;
                };
                const auto wires = [&](int net) -> GridWires & { return layout.nets[net_ids_[net]]; };
                const auto horizontal = [&](int net, int from, int to, int y)
                {
                    if (from != to)
                        wires(net).lines.push_back({{std::min(from, to), y}, {std::max(from, to), y}});
                };

                for (int k = 0; k <= column_count_; ++k)
                {
                    // Each net's first and last vertical here.
                    std::map<int, std::pair<int, int>> parts;
                    const auto track_x = [&](int vertical) { return channel_x[k] + 2 + 2 * channels[k][vertical].track; };
                    for (std::size_t v = 0; v < channels[k].size(); ++v)
                    {
                        const Vertical &vertical = channels[k][v];
                        const int at = static_cast<int>(v);
                        const auto [it, added] = parts.try_emplace(vertical.net, at, at);
                        if (!added)
                            it->second.second = at;
                        const int vx = track_x(at);
                        wires(vertical.net).lines.push_back({{vx, vertical.low}, {vx, vertical.high}});
                        if (vertical.after >= 0)
                            horizontal(vertical.net, track_x(vertical.after), vx, vertical.left.front());
                        // A joint is no line to or from a pin, but counts the same.
                        std::vector<int> ends = vertical.left;
                        ends.insert(ends.end(), vertical.right.begin(), vertical.right.end());
                        std::ranges::sort(ends);
                        for (std::size_t i = 0; i < ends.size();)
                        {
                            std::size_t next = i;
                            while (next < ends.size() && ends[next] == ends[i])
                                ++next;
                            if (next - i + (ends[i] > vertical.low) + (ends[i] < vertical.high) >= 3)
                                wires(vertical.net).junctions.push_back({vx, ends[i]});
                            i = next;
                        }
                    }
                    for (const Trunk &trunk : channels_[k])
                    {
                        if (const auto it = parts.find(trunk.net); it != parts.end())
                        {
                            for (const End &end : trunk.left)
                                horizontal(trunk.net, right_edge(end), track_x(it->second.first), y_of(end));
                            for (const End &end : trunk.right)
                                horizontal(trunk.net, track_x(it->second.second), left_edge(end), y_of(end));
                        }
                        else if (!trunk.left.empty() && !trunk.right.empty())
                            horizontal(trunk.net, right_edge(trunk.left.front()), left_edge(trunk.right.front()), y_of(trunk.left.front()));
                        // A pin with nothing to go to.
                        else if (!trunk.left.empty())
                            horizontal(trunk.net, right_edge(trunk.left.front()), column_x[k - 1] + column_width[k - 1] + 1, y_of(trunk.left.front()));
                        else if (!trunk.right.empty())
                            horizontal(trunk.net, column_x[k] - 1, left_edge(trunk.right.front()), y_of(trunk.right.front()));
                    }
                }
                for (const std::uint32_t net : net_ids_)
                    join_lines(layout.nets[net].lines);

                // To (0, 0), keeping pins at even y.
                int top = 0;
                int bottom = 0;
                bool first = true;
                const auto include = [&](int low, int high)
                {
                    top = first ? low : std::min(top, low);
                    bottom = first ? high : std::max(bottom, high);
                    first = false;
                };
                for (std::size_t i = 0; i < node_ids_.size(); ++i)
                    include(items_[i].y - 1, items_[i].y + kRowPitch * items_[i].rows - 1);
                for (const std::uint32_t net : net_ids_)
                    for (const GridLine &line : layout.nets[net].lines)
                        include(line.a.y, line.b.y);
                const int up = top >= 0 ? top / 2 * 2 : -((-top + 1) / 2 * 2);
                for (const std::uint32_t id : node_ids_)
                    layout.nodes[id].y -= up;
                for (const std::uint32_t net : net_ids_)
                {
                    for (GridLine &line : layout.nets[net].lines)
                    {
                        line.a.y -= up;
                        line.b.y -= up;
                    }
                    for (GridPoint &point : layout.nets[net].junctions)
                        point.y -= up;
                }
                return {width, bottom - up};
            }

            // Makes one of horizontal lines that continue each other.
            static void join_lines(std::vector<GridLine> &lines)
            {
                std::ranges::sort(lines, {}, [](const GridLine &line) { return std::tuple(line.a.y != line.b.y, line.a.y, line.a.x, line.b.x); });
                std::vector<GridLine> joined;
                for (const GridLine &line : lines)
                {
                    const bool flat = line.a.y == line.b.y;
                    if (flat && !joined.empty() && joined.back().a.y == line.a.y && joined.back().b.y == line.a.y && joined.back().b.x >= line.a.x)
                        joined.back().b.x = std::max(joined.back().b.x, line.b.x);
                    else
                        joined.push_back(line);
                }
                lines = std::move(joined);
            }

            const GridGraph &graph_;
            const GridOptions &options_;
            std::vector<std::uint32_t> node_ids_;
            std::vector<std::uint32_t> net_ids_;
            std::vector<std::uint32_t> &local_; // a node's index in node_ids_
            std::vector<SpineStep> spine_;      // its nodes as indices in node_ids_

            int column_count_ = 0;
            std::vector<int> columns_of_; // by node
            std::vector<Item> items_;     // the nodes, then the passes
            std::vector<std::vector<int>> columns_;
            std::vector<std::vector<Trunk>> channels_;
            std::vector<std::vector<Link>> links_before_; // by item, in the channel before its column
            std::vector<std::vector<Link>> links_after_;
        };

        struct Group
        {
            std::vector<std::uint32_t> nodes;
            std::vector<std::uint32_t> nets;
        };

        // The groups of nodes that nets connect, in the order of their first nodes.
        std::vector<Group> connected_groups(const GridGraph &graph, bool one_group)
        {
            std::vector<std::uint32_t> parent(graph.nodes.size(), 0);
            if (!one_group)
                std::iota(parent.begin(), parent.end(), 0);
            const auto find = [&](std::uint32_t node)
            {
                while (parent[node] != node)
                    node = parent[node] = parent[parent[node]];
                return node;
            };
            for (const GridNet &net : graph.nets)
                for (const GridPin &pin : net.pins)
                {
                    const std::uint32_t a = find(net.pins.front().node);
                    const std::uint32_t b = find(pin.node);
                    parent[std::max(a, b)] = std::min(a, b);
                }
            std::vector<Group> groups;
            std::vector<std::uint32_t> group_of(graph.nodes.size());
            for (std::uint32_t node = 0; node < graph.nodes.size(); ++node)
            {
                if (const std::uint32_t root = find(node); root == node)
                {
                    group_of[node] = static_cast<std::uint32_t>(groups.size());
                    groups.emplace_back();
                }
                else
                    group_of[node] = group_of[root];
                groups[group_of[node]].nodes.push_back(node);
            }
            for (std::uint32_t net = 0; net < graph.nets.size(); ++net)
                if (!graph.nets[net].pins.empty())
                    groups[group_of[graph.nets[net].pins.front().node]].nets.push_back(net);
            return groups;
        }
    }

    GridLayout lay_out(const GridGraph &graph, const GridOptions &options)
    {
        GridLayout layout;
        layout.nodes.resize(graph.nodes.size());
        layout.nets.resize(graph.nets.size());
        std::vector<std::uint32_t> local(graph.nodes.size());

        std::vector<Group> groups = connected_groups(graph, options.one_group);
        std::vector<GridPoint> sizes;
        double area = 0;
        int widest = 0;
        for (const Group &group : groups)
        {
            sizes.push_back(GroupLayout(graph, options, group.nodes, group.nets, local).run(layout));
            area += static_cast<double>(sizes.back().x + options.group_gap) * (sizes.back().y + options.group_gap);
            widest = std::max(widest, sizes.back().x);
        }

        // Groups go side by side, in rows about twice as wide as all is high.
        const int row_width = std::max(widest, static_cast<int>(std::sqrt(area * 2)));
        const int step = (std::max(0, options.group_gap) + 1) / 2 * 2;
        GridPoint at;
        int row_height = 0;
        for (std::size_t i = 0; i < groups.size(); ++i)
        {
            if (at.x > 0 && at.x + sizes[i].x > row_width)
            {
                at = {0, at.y + (row_height + 1) / 2 * 2 + step};
                row_height = 0;
            }
            const auto move = [&](GridPoint &point)
            {
                point.x += at.x;
                point.y += at.y;
            };
            for (const std::uint32_t node : groups[i].nodes)
                move(layout.nodes[node]);
            for (const std::uint32_t net : groups[i].nets)
            {
                for (GridLine &line : layout.nets[net].lines)
                {
                    move(line.a);
                    move(line.b);
                }
                for (GridPoint &point : layout.nets[net].junctions)
                    move(point);
            }
            layout.width = std::max(layout.width, at.x + sizes[i].x);
            layout.height = std::max(layout.height, at.y + sizes[i].y);
            row_height = std::max(row_height, sizes[i].y);
            at.x += sizes[i].x + step;
        }
        return layout;
    }

    std::size_t count_crossings(const GridLayout &layout)
    {
        // Sweeps down over the vertical lines' ends and the horizontal lines,
        // keeping the verticals that are open.
        struct Event
        {
            int y;
            int kind; // 0: a vertical line starts, after y; 1: a horizontal one; 2: one ends
            int x;
            int to;
            std::size_t net;
        };
        std::vector<Event> events;
        for (std::size_t net = 0; net < layout.nets.size(); ++net)
            for (const GridLine &line : layout.nets[net].lines)
                if (line.a.y == line.b.y)
                    events.push_back({line.a.y, 1, line.a.x, line.b.x, net});
                else
                {
                    events.push_back({line.a.y, 0, line.a.x, 0, net});
                    events.push_back({line.b.y, 2, line.a.x, 0, net});
                }
        std::ranges::sort(events, {}, [](const Event &event) { return std::tuple(event.y, event.kind, event.x, event.net); });
        std::multimap<int, std::size_t> open;
        std::size_t crossings = 0;
        for (const Event &event : events)
        {
            if (event.kind == 0)
                open.emplace(event.x, event.net);
            else if (event.kind == 1)
                for (auto it = open.lower_bound(event.x); it != open.end() && it->first <= event.to; ++it)
                    crossings += it->second != event.net;
            else
                for (auto [it, end] = open.equal_range(event.x); it != end; ++it)
                    if (it->second == event.net)
                    {
                        open.erase(it);
                        break;
                    }
        }
        return crossings;
    }
}
