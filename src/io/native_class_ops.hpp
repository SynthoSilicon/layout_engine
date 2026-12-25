#pragma once
#include "byte_io.hpp"
#include "codec.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The parts of saving and loading a .led file that are compiled once per
// pooled class. native_format.cpp only calls them: each class's are
// instantiated in one of codegen's native_class_ops_<n>.cpp, so no one
// translation unit compiles every class's.

namespace le::persistence
{
    /// Rows per column segment: each segment is its own block, so one
    /// big column still decompresses and decodes on many threads.
    inline constexpr uint64_t kSegmentRows = 1u << 16;

    struct Span
    {
        const uint8_t *data = nullptr;
        size_t size = 0;
    };

    struct Segment
    {
        uint64_t first_row = 0;
        uint64_t rows = 0;
        Span block; // the segment's whole block, header included
    };

    struct FileColumn
    {
        std::string name;
        std::vector<Segment> segments;
        size_t stored_bytes = 0;
    };

    struct FileClass
    {
        std::string name;
        uint64_t rows = 0;
        std::vector<FileColumn> columns;
    };

    /// @brief Append `raw` to `out` as a block, zstd-compressed at `level`
    /// if that makes it smaller.
    void append_block(ByteWriter &out, const uint8_t *raw, size_t raw_size, int level);

    /// @brief Decode a block at `r`, verifying its CRC and size.
    std::vector<uint8_t> read_block(ByteReader &r);

    /// @brief Decodes one stored column into one member of every row.
    struct DecodeJob
    {
        size_t stored_bytes = 0;
        std::function<void()> run;
    };

    /// @brief One pooled class's saving and loading, `P` being its
    /// nt::Pooled. Defined in native_class_ops_impl.hpp, which only the
    /// generated native_class_ops_<n>.cpp include.
    template <class P>
    struct ClassOps
    {
        /// @brief The slots of `root`'s live objects in the order they are
        /// saved: each parent's child-list order, then any not in a list.
        static std::vector<uint32_t> row_order(const Root &root);

        /// @brief Append the class's column count and columns to `payload`,
        /// one row for each slot in `order`.
        static void encode_columns(ByteWriter &payload, const Root &root, const std::vector<uint32_t> &order, EncodeContext &ctx, int compression_level);

        /// @brief Make `loaded`'s pool `klass.rows` long and append a job to
        /// `jobs` for each stored column a current member can hold. The jobs
        /// refer to every argument but the callbacks, which must outlive them.
        /// `on_dropped` is called for each column with no current member,
        /// then `on_missing` for each member with no column. Throws
        /// FormatError if a column's type isn't compatible.
        static void match_columns(const FileClass &klass, const FileStruct &described, Root &loaded, const DecodeContext &ctx, std::vector<DecodeJob> &jobs,
                                  const std::function<void(const FileColumn &, const FileField &)> &on_dropped,
                                  const std::function<void(std::string_view)> &on_missing);
    };
}
