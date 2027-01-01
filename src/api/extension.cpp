// The extension SDK's implementation (src/extension/le/extension.hpp) - part of
// `api` because it needs LeHandle's internals, which extensions never see.

#include "le/extension.hpp"
#include "le/extension_overlay.hpp"
#include "le_handle.hpp"
#include "lock_check.hpp"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <exception>
#include <filesystem>

namespace le::ext
{
    void Registry::add(ExtensionInfo info)
    {
        extensions_.push_back(std::move(info));
    }

    void Registry::add_settings(SettingsSection section)
    {
        if (!extensions_.empty())
            settings_[extensions_.back().name] = section;
    }

    void Registry::add_overlay(void (*draw)(OverlayContext &ctx))
    {
        if (!extensions_.empty())
            overlays_.emplace_back(extensions_.back().name, draw);
    }

    void Registry::add_mutation_listener(void (*on_mutation)(ExtensionContext &ctx, const MutationEvent &event))
    {
        if (!extensions_.empty() && on_mutation)
            mutation_listeners_.emplace_back(extensions_.back().name, on_mutation);
    }

    void Registry::add_mode(ModeInfo mode)
    {
        if (extensions_.empty())
            return;
        const std::string &extension = extensions_.back().name;
        const std::string &name = mode.name;
        const bool keyword = !name.empty() && name[0] >= 'a' && name[0] <= 'z' &&
                             std::ranges::all_of(name, [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
        if (!keyword)
        {
            spdlog::warn("extension {}: mode \"{}\" is ignored - a mode's name is lowercase letters, digits and underscores, starting with a letter",
                         extension, name);
            return;
        }
        if (name == "select" || name == "edit" || name == "ruler")
        {
            spdlog::warn("extension {}: mode \"{}\" is ignored - Layout Engine has a mode of that name", extension, name);
            return;
        }
        for (const auto &[owner, other] : modes_)
            if (other.name == name)
            {
                spdlog::warn("extension {}: mode \"{}\" is ignored - extension {} already has a mode of that name", extension, name, owner);
                return;
            }
        modes_.emplace_back(extension, std::move(mode));
    }

    bool Registry::add_property_(size_t kind, PropertyInfo info, bool uses_occurrence, PropertyGetter get)
    {
        if (extensions_.empty())
            return false;
        const ExtensionInfo &extension = extensions_.back();
        std::string snake_prefix;
        for (const char c : extension.prefix)
        {
            if (c >= 'A' && c <= 'Z')
            {
                if (!snake_prefix.empty())
                    snake_prefix += '_';
                snake_prefix += static_cast<char>(c - 'A' + 'a');
            }
            else
                snake_prefix += c;
        }
        const std::string name = info.name;
        std::expected<void, std::string> added = add_computed_property(
            kind,
            ComputedProperty{.extension = extension.name, .name = std::move(info.name), .unit = info.unit, .description = std::move(info.description), .get = std::move(get), .uses_occurrence = uses_occurrence},
            snake_prefix);
        if (!added)
        {
            spdlog::warn("extension {}: property \"{}\" is ignored - {}", extension.name, name, added.error());
            return false;
        }
        computes_properties_ = true;
        return true;
    }

    const ModeInfo *Registry::find_mode(std::string_view name) const
    {
        for (const auto &[extension, mode] : modes_)
            if (mode.name == name)
                return &mode;
        return nullptr;
    }

    std::shared_ptr<const liberty::CompiledLibraries> ExtensionContext::liberty_libraries() const { return handle_->liberty_libraries(); }

    void ExtensionContext::request_redraw()
    {
        handle_->extension_overlay_version.fetch_add(1, std::memory_order_relaxed);
        handle_->notify_render_needed();
    }

    OverlayContext::OverlayContext(BLContext &canvas, const OverlayFrame &frame, LeHandle *handle, std::string_view extension_name)
        : canvas_(canvas), frame_(frame), handle_(handle), extension_(handle, extension_name)
    {
    }

    BLPoint OverlayContext::to_pixel(Point dbu) const
    {
        const auto [x, y] = frame_.pixel(dbu);
        return BLPoint(x, y);
    }

    double OverlayContext::scale() const { return frame_.scale; }
    Rect OverlayContext::visible_area() const { return frame_.viewport; }
    int OverlayContext::width() const { return frame_.pixel_width; }
    int OverlayContext::height() const { return frame_.pixel_height; }
    const Root &OverlayContext::root() const { return handle_->root; }
    LayoutId OverlayContext::current_layout() const { return handle_->current_layout(); }

    void Registry::set_directory(const std::string &extension, std::string directory)
    {
        for (ExtensionInfo &info : extensions_)
            if (info.name == extension)
                info.directory = std::move(directory);
    }

    std::string Registry::resource(const std::string &extension, const std::string &relative) const
    {
        if (std::filesystem::path(relative).is_absolute())
            return relative;
        for (const ExtensionInfo &info : extensions_)
            if (info.name == extension && !info.directory.empty())
                return (std::filesystem::path(info.directory) / relative).string();
        return {};
    }

    Registry &registry()
    {
        static Registry instance;
        return instance;
    }

    ExtensionContext::ExtensionContext(LeHandle *handle, std::string_view extension_name) : handle_(handle), extension_name_(extension_name) {}

    ReadView ExtensionContext::read() const
    {
        deliver_waiting_edits(handle_);
        return ReadView(handle_);
    }

    WriteView ExtensionContext::write()
    {
        deliver_waiting_edits(handle_);
        return WriteView(handle_);
    }

    WriteView ExtensionContext::write(const std::string &label)
    {
        deliver_waiting_edits(handle_);
        return WriteView(handle_, label);
    }

    std::expected<ExtensionContext, std::string> ExtensionContext::other(std::string_view extension) const
    {
        const auto &extensions = registry().extensions();
        if (std::ranges::none_of(extensions, [&](const ExtensionInfo &info) { return info.name == extension; }))
            return std::unexpected("no extension called '" + std::string(extension) + "' is built into Layout Engine");
        return ExtensionContext(handle_, extension);
    }

#include "generated/api/extension_current_defs.inc"

    void *ExtensionContext::data_slot(const char *type_name, std::shared_ptr<void> (*make)())
    {
        std::mutex *unused = nullptr;
        return data_slot(type_name, make, &unused);
    }

    void *ExtensionContext::data_slot(const char *type_name, std::shared_ptr<void> (*make)(), std::mutex **mutex)
    {
        const std::string key = extension_name_ + "/" + type_name;
        std::lock_guard<std::mutex> lock(handle_->extension_data_mutex);
        LeHandle::ExtensionDataSlot &slot = handle_->extension_data[key];
        if (!slot.value)
            slot.value = make();
        *mutex = &slot.mutex;
        return slot.value.get();
    }
}

namespace
{
    using SequenceRanges = std::vector<std::pair<uint64_t, uint64_t>>;

    bool in_ranges(const SequenceRanges &ranges, uint64_t sequence)
    {
        return std::ranges::any_of(ranges, [&](const auto &range)
                                   { return sequence >= range.first && sequence < range.second; });
    }

    // Whether `ranges` together cover every sequence in [begin, end).
    bool covers_all(SequenceRanges ranges, uint64_t begin, uint64_t end)
    {
        std::ranges::sort(ranges);
        for (const auto &[first, last] : ranges)
            if (first <= begin && last > begin)
                begin = last;
        return begin >= end;
    }

    // One call to the listeners: a run of changes that are all, or all
    // not, an undo or redo.
    struct ListenerCall
    {
        bool everything = false;
        bool replay = false;
        std::vector<le::ChangeLogEntry> changes;
    };

    void call_listeners(LeHandle *handle, const ListenerCall &call)
    {
        const le::ext::MutationEvent event{.everything = call.everything, .changes = call.changes, .replay = call.replay};
        for (const auto &[name, on_mutation] : le::ext::registry().mutation_listeners())
        {
            le::ext::ExtensionContext ctx(handle, name);
            try
            {
                on_mutation(ctx, event);
            }
            catch (const std::exception &error)
            {
                spdlog::error("{}: mutation listener failed: {}", name, error.what());
            }
            catch (...)
            {
                spdlog::error("{}: mutation listener failed", name);
            }
        }
    }
}

namespace
{
    // Tells listeners of every change up to now, until none is pending. The
    // caller holds dispatch.mutex.
    void dispatch_pending(LeHandle *handle)
    {
        LeHandle::MutationDispatch &dispatch = handle->mutation_dispatch;
        while (dispatch.pending.exchange(false))
        {
            std::vector<ListenerCall> calls;
            bool resumed = false;
            uint64_t end = 0;
            {
                const le::lock_check::Scope check(handle, "mutation listener dispatch");
                std::unique_lock<std::shared_mutex> lock(handle->mutex_);
                const le::ChangeLog &log = handle->root.change_log();
                end = log.end_sequence();
                if (end == dispatch.delivered)
                {
                    dispatch.told.store(end);
                    continue;
                }
                const SequenceRanges own = std::exchange(dispatch.own_changes, {});
                const SequenceRanges replays = std::exchange(dispatch.replays, {});
                if (!log.covers(dispatch.delivered))
                    calls.push_back({.everything = true, .replay = covers_all(replays, dispatch.delivered, end)});
                else
                {
                    uint64_t sequence = dispatch.delivered;
                    log.for_each_since(dispatch.delivered, [&](const le::ChangeLogEntry &entry)
                                       {
                                           if (!in_ranges(own, sequence))
                                           {
                                               const bool replay = in_ranges(replays, sequence);
                                               if (calls.empty() || calls.back().replay != replay)
                                                   calls.push_back({.replay = replay});
                                               calls.back().changes.push_back(entry);
                                           }
                                           ++sequence; });
                }
                dispatch.delivered = end;
                // Listeners' edits join the step these changes ended, if
                // nothing has changed since it did, or the one still open.
                if (std::ranges::any_of(calls, [](const ListenerCall &call)
                                        { return !call.replay; }))
                    resumed = handle->command_history.resume_last();
            }
            dispatch.thread.store(std::this_thread::get_id());
            for (const ListenerCall &call : calls)
                call_listeners(handle, call);
            dispatch.thread.store(std::thread::id{});
            if (resumed)
            {
                const le::lock_check::Scope check(handle, "mutation listener dispatch");
                std::unique_lock<std::shared_mutex> lock(handle->mutex_);
                handle->command_history.end(/*succeeded=*/true);
            }
            dispatch.told.store(end);
        }
    }
}

void dispatch_mutation_listeners(LeHandle *handle)
{
    if (le::ext::registry().mutation_listeners().empty())
        return;
    LeHandle::MutationDispatch &dispatch = handle->mutation_dispatch;
    if (dispatch.thread.load() == std::this_thread::get_id())
        return; // a listener's own change, left out when it returns
    dispatch.pending.store(true);
    // A thread that finds another dispatching leaves its change to it: the
    // dispatcher loops until nothing is pending, then checks once more
    // after letting go of the mutex.
    while (dispatch.pending.load() && dispatch.mutex.try_lock())
    {
        std::lock_guard<std::mutex> guard(dispatch.mutex, std::adopt_lock);
        dispatch_pending(handle);
    }
}

void le::ext::deliver_waiting_edits(LeHandle *handle)
{
    LeHandle::MutationDispatch &dispatch = handle->mutation_dispatch;
    if (dispatch.edited.load() <= dispatch.told.load() || !handle->renders_held_by_this_thread() ||
        dispatch.thread.load() == std::this_thread::get_id() || le::ext::registry().mutation_listeners().empty())
        return;
    dispatch.pending.store(true);
    {
        // Waits for a thread already dispatching, whose listeners may not
        // have returned.
        std::lock_guard<std::mutex> guard(dispatch.mutex);
        dispatch_pending(handle);
    }
    // For a change another thread left to this one as it finished.
    if (dispatch.pending.load())
        dispatch_mutation_listeners(handle);
}
