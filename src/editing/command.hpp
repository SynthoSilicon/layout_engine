#pragma once
#include "../database/database.hpp"
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/// @brief Undo/redo command primitives. An object keeps its id across
/// undo and redo: a recorded delete retires the object (Root::retire, its
/// slot reserved), and undo or redo brings it back with Root::restore at
/// the same id and child-list positions, so every id recorded later or
/// held elsewhere stays valid.
namespace le::editing
{
    /// @brief What Root::retire returns for `IdT`'s class.
    template <typename IdT>
    using RetiredOf = typename decltype(std::declval<Root &>().retire(std::declval<IdT>()))::value_type;

    /// @brief What Root::retire_batch returns for `IdT`'s class.
    template <typename IdT>
    using RetiredBatchOf = decltype(std::declval<Root &>().retire_batch(std::declval<std::span<const IdT>>()));

    class ICommand
    {
    public:
        virtual ~ICommand() = default;
        /// @brief False if the step couldn't be applied.
        virtual bool undo(Root &root) = 0;
        /// @brief False if the step couldn't be applied.
        virtual bool redo(Root &root) = 0;
        /// @brief The step is leaving the history: give back any id it
        /// holds retired.
        virtual void release(Root &) {}
    };

    /// @brief Undoes a create by retiring the object; redoes it by
    /// restoring it.
    template <typename IdT>
    class CreateCommand : public ICommand
    {
    public:
        explicit CreateCommand(IdT id) : id_(id) {}

        bool undo(Root &root) override
        {
            retired_ = root.retire(id_);
            return retired_.has_value();
        }

        bool redo(Root &root) override
        {
            if (!retired_ || !root.restore(id_, *retired_))
                return false;
            retired_.reset();
            return true;
        }

        void release(Root &root) override
        {
            if (retired_)
                root.release(id_);
        }

    private:
        IdT id_;
        std::optional<RetiredOf<IdT>> retired_; // set while undone
    };

    /// @brief Undo/redo both replay one full-field snapshot via
    /// `apply_fn`: the before snapshot for undo, the after one for redo.
    template <typename IdT, typename DataT>
    class UpdateCommand : public ICommand
    {
    public:
        UpdateCommand(IdT id, DataT before, DataT after, std::function<bool(Root &, IdT, const DataT &)> apply_fn)
            : id_(id), before_(std::move(before)), after_(std::move(after)), apply_fn_(std::move(apply_fn)) {}

        bool undo(Root &root) override { return apply_fn_(root, id_, before_); }
        bool redo(Root &root) override { return apply_fn_(root, id_, after_); }

    private:
        IdT id_;
        DataT before_;
        DataT after_;
        std::function<bool(Root &, IdT, const DataT &)> apply_fn_;
    };

    /// @brief The mirror image of CreateCommand: undo restores the retired
    /// object, redo retires it again.
    template <typename IdT>
    class DeleteCommand : public ICommand
    {
    public:
        DeleteCommand(IdT id, RetiredOf<IdT> retired) : id_(id), retired_(std::move(retired)) {}

        bool undo(Root &root) override
        {
            if (!retired_ || !root.restore(id_, *retired_))
                return false;
            retired_.reset();
            return true;
        }

        bool redo(Root &root) override
        {
            retired_ = root.retire(id_);
            return retired_.has_value();
        }

        void release(Root &root) override
        {
            if (retired_)
                root.release(id_);
        }

    private:
        IdT id_;
        std::optional<RetiredOf<IdT>> retired_; // set while done
    };

    /// @brief A batch create (create_<type>_batch) as one step: undo
    /// retires every object it made, redo restores them at the same ids.
    /// Done, it holds only the creation journal (12 bytes per object).
    class BatchCreateCommand : public ICommand
    {
    public:
        explicit BatchCreateCommand(std::vector<CreatedObject> created) : created_(std::move(created)) {}

        bool undo(Root &root) override
        {
            if (retired_)
                return false;
            retired_ = root.retire_created(created_);
            return true;
        }

        bool redo(Root &root) override
        {
            if (!retired_)
                return false;
            const bool ok = root.restore_created(*retired_);
            retired_.reset();
            return ok;
        }

        void release(Root &root) override
        {
            if (retired_)
                root.release_created(*retired_);
        }

    private:
        std::vector<CreatedObject> created_;
        std::optional<RetiredCreated> retired_; // set while undone
    };

    /// @brief DeleteCommand for many objects of one class, retired and
    /// restored together (Root::retire_batch/restore_batch) so undo and
    /// redo stay linear in the objects and the child lists they leave.
    template <typename IdT>
    class BatchDeleteCommand : public ICommand
    {
    public:
        explicit BatchDeleteCommand(RetiredBatchOf<IdT> retired) : retired_(std::move(retired))
        {
            ids_.reserve(retired_.size());
            for (const auto &entry : retired_)
                ids_.push_back(entry.first);
        }

        bool undo(Root &root) override
        {
            if (!done_ || !root.restore_batch(retired_))
                return false;
            retired_.clear();
            done_ = false;
            return true;
        }

        bool redo(Root &root) override
        {
            if (done_)
                return false;
            retired_ = root.retire_batch(std::span<const IdT>(ids_));
            done_ = true;
            return retired_.size() == ids_.size();
        }

        void release(Root &root) override
        {
            if (!done_)
                return;
            for (const auto &entry : retired_)
                root.release(entry.first);
        }

    private:
        std::vector<IdT> ids_;
        RetiredBatchOf<IdT> retired_; // filled while done
        bool done_ = true;
    };
}
