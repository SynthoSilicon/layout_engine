#pragma once

// What the generated edit ops (generated/api/edit_ops_<n>.cpp) share with
// each other; not part of the api module's interface.

#include "edit_ops.hpp"
#include "../editing/editing.hpp"
#include "le_handle.hpp"

#include <fmt/format.h>

#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace le::edit::detail
{
    /// @brief create_<type>_batch's body: `create_one(i)` creates item i,
    /// checked but not recorded. All or nothing; one change-log entry
    /// (ChangeOp::BULK) and, for an undoable class, one undo record.
    template <typename IdT, typename CreateOne>
    std::expected<std::vector<IdT>, std::string> create_batch(LeHandle &handle, ChangeKlass klass, size_t count, bool undoable,
                                                              CreateOne &&create_one)
    {
        Root &root = handle.root;
        std::vector<CreatedObject> journal;
        journal.reserve(count);
        std::vector<CreatedObject> *const outer = root.creation_journal();
        root.open_creation_journal(&journal);
        root.pause_change_log(true);
        std::vector<IdT> ids;
        ids.reserve(count);
        std::optional<std::string> error;
        for (size_t i = 0; i < count && !error; ++i)
        {
            std::expected<IdT, std::string> id = create_one(i);
            if (id)
                ids.push_back(*id);
            else
                error = fmt::format("item {}: {}", i, id.error());
        }
        root.open_creation_journal(outer);
        if (error)
        {
            for (auto created = journal.rbegin(); created != journal.rend(); ++created)
                root.delete_created(*created);
            root.pause_change_log(false);
            return std::unexpected(std::move(*error));
        }
        root.pause_change_log(false);
        if (ids.empty())
            return ids;
        root.log_bulk_change(klass);
        root.bump_mutation_version();
        if (outer)
            outer->insert(outer->end(), journal.begin(), journal.end());
        if (le::editing::Transaction *txn = handle.command_history.current(); txn && undoable)
            txn->record(std::make_unique<le::editing::BatchCreateCommand>(std::move(journal)));
        return ids;
    }
}
