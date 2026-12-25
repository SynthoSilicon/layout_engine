#pragma once
#include "step_scope.hpp"
#include "transaction.hpp"
#include "../database/database.hpp"
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace le::editing
{
    /// @brief What one undo() or redo() did.
    struct ReplayResult
    {
        bool replayed = false;    // false: nothing to undo/redo
        size_t steps = 0;         // in the replayed transaction
        size_t failed_steps = 0;  // of those, couldn't be applied
        std::string label;        // the replayed transaction's
    };

    /// @brief Per-handle undo/redo stack plus the command-recall log, over
    /// one Root. One LeHandle owns exactly one of these.
    ///
    /// Both are bounded: the undo stack keeps the newest undo_limit()
    /// transactions (each holds full before/after copies of what it
    /// changed), the recall log the newest kRecallLimit lines. A
    /// transaction that leaves the history (trimmed, the redo stack
    /// cleared by a new edit, or clear_undo_redo()) releases the ids it
    /// holds retired, so their slots can be reused.
    ///
    /// begin()/end() bracket a single recording transaction - every
    /// generated create/update/delete edit op and the hand-written edits
    /// check current() and record themselves into it if active. A begin()
    /// while already recording is a no-op; open_scope()/close_scope() give
    /// a nested user a savepoint in the open step instead, so its failure
    /// rolls back only its own edits.
    class CommandHistory
    {
    public:
        static constexpr size_t kDefaultUndoLimit = 200;
        static constexpr size_t kRecallLimit = 10'000;

        explicit CommandHistory(Root &root) : root_(root) {}

        /// @brief How many transactions undo can step back through.
        size_t undo_limit() const { return undo_limit_; }

        /// @brief Sets undo_limit(), dropping the oldest transactions past
        /// it now. 0 keeps none.
        void set_undo_limit(size_t limit)
        {
            undo_limit_ = limit;
            trim_undo_stack();
        }

        /// @brief Opens the recording step, unless one is open. `recalled`
        /// says whether end() adds its label to the recall log.
        void begin(std::string label, bool recalled = true)
        {
            if (recording_)
                return;
            recording_.emplace(std::move(label));
            recalled_ = recalled;
            step_began_at_ = root_.change_log().end_sequence();
            scopes_.clear();
        }

        /// @brief Ends the recording step (a no-op if none is open). A
        /// failed step is rolled back (rollback_to(0)) and not kept; a
        /// succeeded one that recorded anything is pushed onto the undo
        /// stack, clearing the redo stack. The label joins the recall log
        /// either way: a failed command is the one a user most wants back
        /// to edit. Returns how many steps couldn't be rolled back.
        size_t end(bool succeeded)
        {
            if (!recording_)
                return 0;

            const size_t failed = succeeded ? 0 : roll_back(0, step_began_at_);
            Transaction txn = std::move(*recording_);
            recording_.reset();
            if (recalled_)
            {
                command_text_log_.push_back(txn.label());
                if (command_text_log_.size() > kRecallLimit)
                    command_text_log_.pop_front();
            }

            if (!txn.empty())
            {
                undo_stack_.push_back(std::move(txn));
                release_all(redo_stack_);
                trim_undo_stack();
                ended_at_ = root_.change_log().end_sequence();
            }
            return failed;
        }

        /// @brief Reopens the newest undo step as the recording step, if
        /// the database hasn't changed since end() pushed it, so edits made
        /// in response to it (mutation listeners') join it; end() pushes
        /// it back. Its label isn't added to the recall log again. Returns
        /// whether it reopened one.
        bool resume_last()
        {
            if (recording_ || undo_stack_.empty() || ended_at_ != root_.change_log().end_sequence())
                return false;
            recording_.emplace(std::move(undo_stack_.back()));
            undo_stack_.pop_back();
            recalled_ = false;
            step_began_at_ = root_.change_log().end_sequence();
            scopes_.clear();
            return true;
        }

        /// @brief Opens a scope: joins the recording step with a savepoint
        /// at its current size, or opens the step (begin()) if none is.
        StepScope open_scope(std::string label, bool recalled = true)
        {
            if (recording_)
            {
                scopes_.push_back({recording_->size(), root_.change_log().end_sequence()});
                return {.owns = false, .mark = recording_->size()};
            }
            begin(std::move(label), recalled);
            return {.owns = true};
        }

        /// @brief Closes `scope`: ends the step it opened, or on failure
        /// rolls the step back to its savepoint. Returns how many steps
        /// couldn't be rolled back.
        size_t close_scope(const StepScope &scope, bool succeeded)
        {
            if (scope.owns)
                return end(succeeded);
            // Scopes close newest first, so any above this one were never
            // closed.
            while (!scopes_.empty() && scopes_.back().mark > scope.mark)
                scopes_.pop_back();
            uint64_t began_at = step_began_at_;
            if (!scopes_.empty() && scopes_.back().mark == scope.mark)
            {
                began_at = scopes_.back().began_at;
                scopes_.pop_back();
            }
            return succeeded ? 0 : roll_back(scope.mark, began_at);
        }

        /// @brief The change-log sequences of the last failed step or scope,
        /// its edits and their reversal both, once: [begin, end), if it had
        /// edits to undo.
        std::optional<std::pair<uint64_t, uint64_t>> take_rolled_back() { return std::exchange(rolled_back_, std::nullopt); }

        /// @brief Undoes and drops the recording step's steps after the
        /// first `mark`, newest first. Returns how many couldn't be undone.
        size_t rollback_to(size_t mark)
        {
            if (!recording_ || recording_->size() <= mark)
                return 0;
            const size_t failed = recording_->rollback_to(root_, mark);
            // Undone steps call Root directly, which leaves bumping the
            // mutation version to its caller; render caches key on it.
            root_.bump_mutation_version();
            return failed;
        }

        bool is_recording() const { return recording_.has_value(); }
        Transaction *current() { return recording_ ? &*recording_ : nullptr; }

        /// @brief Undo the most recent transaction, moving it to the redo
        /// stack even if some of its steps fail.
        ReplayResult undo() { return replay(undo_stack_, redo_stack_, &Transaction::undo_all); }

        /// @brief Redo the most recently undone transaction, moving it to
        /// the undo stack even if some of its steps fail.
        ReplayResult redo() { return replay(redo_stack_, undo_stack_, &Transaction::redo_all); }

        bool can_undo() const { return !undo_stack_.empty(); }
        bool can_redo() const { return !redo_stack_.empty(); }

        /// @brief Forget every undo/redo step and the open step's (the
        /// recall log is kept) - for when the database is replaced
        /// wholesale (read_db), since the steps' object Ids would refer to
        /// the new objects.
        void clear_undo_redo()
        {
            if (recording_)
                recording_->clear(root_);
            // What the open scopes did before now can't be rolled back.
            step_began_at_ = root_.change_log().end_sequence();
            for (OpenScope &scope : scopes_)
                scope.began_at = step_began_at_;
            ended_at_.reset();
            release_all(undo_stack_);
            release_all(redo_stack_);
        }

        // --- Command recall (migrated from Terminal._commandHistory) ---
        size_t recall_count() const { return command_text_log_.size(); }

        const std::string &recall_at(size_t index) const { return command_text_log_.at(index); }

    private:
        ReplayResult replay(std::deque<Transaction> &from, std::deque<Transaction> &to, size_t (Transaction::*apply)(Root &))
        {
            if (from.empty())
                return {};
            Transaction txn = std::move(from.back());
            from.pop_back();
            ended_at_.reset();
            ReplayResult result{.replayed = true, .steps = txn.size(), .failed_steps = (txn.*apply)(root_), .label = txn.label()};
            // Replayed steps call Root directly, which leaves bumping the
            // mutation version to its caller; render caches key on it.
            root_.bump_mutation_version();
            to.push_back(std::move(txn));
            return result;
        }

        size_t roll_back(size_t mark, uint64_t began_at)
        {
            if (!recording_ || recording_->size() <= mark)
                return 0;
            const size_t failed = rollback_to(mark);
            rolled_back_ = {began_at, root_.change_log().end_sequence()};
            return failed;
        }

        void release_all(std::deque<Transaction> &stack)
        {
            for (Transaction &txn : stack)
                txn.release(root_);
            stack.clear();
        }

        // Oldest first: undo can no longer reach them.
        void trim_undo_stack()
        {
            while (undo_stack_.size() > undo_limit_)
            {
                undo_stack_.front().release(root_);
                undo_stack_.pop_front();
            }
        }

        Root &root_;
        size_t undo_limit_ = kDefaultUndoLimit;
        // An open joining scope, and the change-log sequence it opened at.
        struct OpenScope
        {
            size_t mark;
            uint64_t began_at;
        };

        std::optional<Transaction> recording_;
        uint64_t step_began_at_ = 0;
        std::vector<OpenScope> scopes_;
        std::optional<std::pair<uint64_t, uint64_t>> rolled_back_;
        bool recalled_ = true;
        // The change-log sequence when end() last pushed a step, until an
        // undo or redo: resume_last() reopens it only if nothing followed.
        std::optional<uint64_t> ended_at_;
        std::deque<Transaction> undo_stack_;
        std::deque<Transaction> redo_stack_;
        std::deque<std::string> command_text_log_;
    };
}
