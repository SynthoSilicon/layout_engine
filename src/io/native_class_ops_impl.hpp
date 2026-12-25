#pragma once
#include "native_class_ops.hpp"

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <tuple>
#include <type_traits>
#include <utility>

// ClassOps' definitions, for codegen's native_class_ops_<n>.cpp only:
// including this anywhere else compiles the classes used there again.

namespace le::persistence
{
    template <class P>
    std::vector<uint32_t> ClassOps<P>::row_order(const Root &root)
    {
        const auto &slots = P::pool(root).slots();
        std::vector<uint8_t> seen(slots.size());
        std::vector<uint32_t> order;
        order.reserve(P::pool(root).alive_count());
        auto add = [&](uint32_t slot) {
            if (slot < slots.size() && slots[slot].alive && !seen[slot])
            {
                seen[slot] = 1;
                order.push_back(slot);
            }
        };
        P::list_order(root, add);
        for (uint32_t slot = 0; slot < slots.size(); ++slot)
            add(slot);
        return order;
    }

    template <class P>
    void ClassOps<P>::encode_columns(ByteWriter &payload, const Root &root, const std::vector<uint32_t> &order, EncodeContext &ctx, int compression_level)
    {
        const auto &slots = P::pool(root).slots();
        payload.fixed<uint32_t>(static_cast<uint32_t>(std::tuple_size_v<std::remove_cvref_t<decltype(nt::Fields<typename P::Data>::members)>>));
        std::apply(
            [&](const auto &...member) {
                (
                    [&] {
                        // Encoded in one pass (the string table's
                        // ids must come out in a fixed order), cut
                        // into segments at row boundaries, and the
                        // segments compressed in parallel.
                        ByteWriter column;
                        std::vector<size_t> cuts{0};
                        for (size_t row = 0; row < order.size(); ++row)
                        {
                            encode_value(column, slots[order[row]].value.*(member.ptr), ctx);
                            if ((row + 1) % kSegmentRows == 0 || row + 1 == order.size())
                                cuts.push_back(column.size());
                        }
                        const size_t segments = cuts.size() - 1;
                        std::vector<ByteWriter> blocks(segments);
                        tbb::parallel_for(size_t{0}, segments, [&](size_t i) {
                            append_block(blocks[i], column.bytes().data() + cuts[i], cuts[i + 1] - cuts[i], compression_level);
                        });
                        payload.string(member.name);
                        payload.fixed<uint32_t>(static_cast<uint32_t>(segments));
                        for (size_t i = 0; i < segments; ++i)
                        {
                            payload.fixed<uint64_t>(std::min<uint64_t>(kSegmentRows, order.size() - i * kSegmentRows));
                            payload.raw(blocks[i].bytes().data(), blocks[i].size());
                        }
                    }(),
                    ...);
            },
            nt::Fields<typename P::Data>::members);
    }

    template <class P>
    void ClassOps<P>::match_columns(const FileClass &klass, const FileStruct &described, Root &loaded, const DecodeContext &ctx, std::vector<DecodeJob> &jobs,
                                       const std::function<void(const FileColumn &, const FileField &)> &on_dropped,
                                       const std::function<void(std::string_view)> &on_missing)
    {
        P::pool(loaded).load_dense(static_cast<size_t>(klass.rows));
        auto &slots = P::pool(loaded).slots();

        std::vector<bool> filled(std::tuple_size_v<std::remove_cvref_t<decltype(nt::Fields<typename P::Data>::members)>>);
        for (const FileColumn &column : klass.columns)
        {
            const FileField *field = nullptr;
            for (const FileField &f : described.fields)
                if (f.name == column.name)
                    field = &f;
            if (!field)
                throw FormatError(klass.name + " has a column " + column.name + " its schema doesn't describe");

            bool matched = false;
            int member_index = 0;
            std::apply(
                [&](const auto &...member) {
                    (
                        [&] {
                            const int this_index = member_index++;
                            if (matched || member.name != column.name)
                                return;
                            matched = true;
                            // Two stored columns feeding one member would be two decode
                            // jobs writing the same memory at once - refuse (a corrupt file,
                            // or a rename onto a name the file also stores).
                            if (filled[this_index])
                                throw FormatError(klass.name + "." + column.name + " is stored twice");
                            filled[this_index] = true;
                            using M = typename std::remove_cvref_t<decltype(member)>::type;
                            const std::string problem = incompatibility<M>(field->type, field->type.presence, field->type.list);
                            if (!problem.empty())
                                throw FormatError(klass.name + "." + column.name + " " + problem + " - a migration is needed to read this file");
                            jobs.push_back({column.stored_bytes, [&slots, &ctx, field, &column, what = klass.name + "." + column.name, ptr = member.ptr] {
                                                DecodeContext local;
                                                local.strings = ctx.strings;
                                                local.row_counts = ctx.row_counts;
                                                local.enum_renames = ctx.enum_renames;
                                                for (const Segment &segment : column.segments)
                                                {
                                                    ByteReader block_reader(segment.block.data, segment.block.size, what);
                                                    const std::vector<uint8_t> raw = read_block(block_reader);
                                                    ByteReader r(raw.data(), raw.size(), what);
                                                    for (uint64_t row = segment.first_row; row < segment.first_row + segment.rows; ++row)
                                                        decode_value(r, field->type, field->type.presence, field->type.list, slots[row].value.*ptr, local);
                                                    if (!r.at_end())
                                                        r.fail("trailing bytes in column segment");
                                                }
                                            }});
                        }(),
                        ...);
                },
                nt::Fields<typename P::Data>::members);
            if (!matched)
                on_dropped(column, *field);
        }
        int member_index = 0;
        std::apply([&](const auto &...member) { ((filled[member_index++] ? void() : on_missing(member.name)), ...); }, nt::Fields<typename P::Data>::members);
    }
}
