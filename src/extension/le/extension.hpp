#pragma once
// The Layout Engine extension SDK: everything an extension's C++ may use.
// Anything reachable from here is public API, versioned by
// LE_EXTENSION_API_VERSION (set by the le::extension_sdk CMake target); an
// extension states the version it targets with a static_assert.

#include "views.hpp"
#include "computed_properties.hpp"
#include "edit_checks.hpp"
#include "core/session_types.hpp"
#include "database.hpp"
#include "database/net_routing.hpp"
#include "database/wire_helpers.hpp"
#include "generated/api/edit_types.hpp"
#include "geometry/shape_op_types.hpp"
#include "le/register_all.hpp"

#include <json.hpp>

#include <expected>
#include <map>
#include <variant>
#include <type_traits>
#include <functional>
#include <memory>
#include <mutex>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <typeinfo>
#include <utility>
#include <vector>

#ifndef LE_EXTENSION_API_VERSION
#error "LE_EXTENSION_API_VERSION is set by the le::extension_sdk CMake target - link it"
#endif

namespace le::ext
{
    class ExtensionContext;
    class OverlayContext;

    /// @brief One extension built into this process.
    struct ExtensionInfo
    {
        std::string name;
        std::string version;
        /// @brief Its directory - procs and resources live under it. Set by
        /// le_shell from extensions.json; empty elsewhere.
        std::string directory;
        /// @brief Its manifest's prefix (PascalCase, e.g. "Hello").
        std::string prefix;
    };

    /// @brief A property an extension computes when it's read
    /// (Registry::add_property).
    struct PropertyInfo
    {
        /// @brief Its name, without the dot: lowercase letters, digits and
        /// underscores. On a class another extension or the core owns, it
        /// starts with the extension's prefix in snake_case and an
        /// underscore (prefix Hello: `hello_load`).
        std::string name;
        /// @brief PropertyValue::Unit::DBU or DBU2 for an integer length or
        /// area in database units, which get_properties shows and -filter
        /// compares in microns or square microns.
        PropertyValue::Unit unit = PropertyValue::Unit::NONE;
        std::string description;
    };

    /// @brief A design-view mode an extension adds beside Select, Edit and
    /// Ruler (Registry::add_mode). The core names it - `set_mode <name>`
    /// switches to it, `get_mode` returns it - and shows its description in
    /// the Info panel; the extension's GUI gives it a button and handles
    /// its clicks and drags (le::ext::GuiRegistry::add_mode).
    struct ModeInfo
    {
        /// @brief Its `set_mode` keyword: lowercase letters, digits and
        /// underscores, starting with a letter, and not a core mode's name.
        std::string name;
        /// @brief How to use it, shown while it's the current mode.
        std::string description;
    };

    /// @brief An extension's section of settings.json:
    /// `"extensions": {"<name>": {"version": N, ...}}`, saved and loaded with
    /// the core settings (nlohmann::json, which the SDK provides). Both
    /// callbacks run with the session locked, so they may only use
    /// ctx.data<T>() - no read() or write().
    struct SettingsSection
    {
        /// @brief The section's format version, written beside its keys.
        int version = 1;
        /// @brief The section's keys (a JSON object).
        nlohmann::json (*save)(ExtensionContext &ctx) = nullptr;
        /// @brief Applies a saved section written at `version`: whatever
        /// keys it has, so missing or unexpected ones must be tolerated;
        /// migrating an older version is the extension's to do.
        void (*load)(ExtensionContext &ctx, const nlohmann::json &section, int version) = nullptr;
    };

    /// @brief What changed in the database since mutation listeners were
    /// last called (Registry::add_mutation_listener).
    struct MutationEvent
    {
        /// @brief Too much changed to list - a file read, `link`, or more
        /// edits than Root's change log holds: treat everything as changed.
        bool everything = false;
        /// @brief Every create, update and delete, in order (Root's change
        /// log entries: the object, what happened, and its owner); a
        /// ChangeOp::BULK entry names only a class, many of whose objects
        /// a batch created. Empty when `everything`. Valid only during the
        /// call.
        std::span<const ChangeLogEntry> changes;
        /// @brief The changes are an undo or a redo, or what a command or
        /// Transaction that failed did and its rollback undid. Edits made
        /// in response to the original change are part of its undo step
        /// and replayed or rolled back with it, so update only your own
        /// state: don't edit.
        bool replay = false;
    };

    /// @brief What the extensions built into this process registered.
    /// register_all() adds each extension's info, then calls its
    /// `le_ext_<name>_register(Registry &)` - in dependency order, once.
    class Registry
    {
    public:
        void add(ExtensionInfo info);
        const std::vector<ExtensionInfo> &extensions() const { return extensions_; }

        /// @brief Gives the extension being registered (the one added last)
        /// a settings.json section.
        void add_settings(SettingsSection section);
        /// @brief Every settings section, by extension name.
        const std::map<std::string, SettingsSection> &settings() const { return settings_; }

        /// @brief Draws on the design view, after Layout Engine's own
        /// overlays (le/extension_overlay.hpp). Redrawn whenever the view
        /// is, and on ExtensionContext::request_redraw.
        void add_overlay(void (*draw)(OverlayContext &ctx));
        /// @brief Every overlay: (extension name, draw), in registration order.
        const std::vector<std::pair<std::string, void (*)(OverlayContext &)>> &overlays() const { return overlays_; }

        /// @brief Calls `on_mutation` after the database changes, with no
        /// lock held - so it may read() and write(). A GUI edit or a
        /// WriteView is one call. A typed Tcl line or a Transaction is one
        /// call when it ends, or more: edits still waiting are delivered
        /// before an extension's command runs, an ExtensionContext opens a
        /// view, a Transaction opens, or Tcl reads a property an extension
        /// computes. So state a listener keeps is up to date in every view
        /// its extension opens, except on another thread than the command's
        /// while the command runs. It runs on
        /// the thread that made the change, one call at a time per session.
        /// Changes it (or another listener) makes during the call aren't
        /// reported back to listeners; ones another thread makes meanwhile
        /// are, in a following call. Its edits join the undo step that
        /// made the change, so one undo reverts both; an undo, a redo or a
        /// failed step's rollback is reported with MutationEvent::replay set. Edits made through a
        /// mutable Root pointer are reported only if their maker calls
        /// note_<type>_changed().
        void add_mutation_listener(void (*on_mutation)(ExtensionContext &ctx, const MutationEvent &event));
        /// @brief Every mutation listener: (extension name, callback), in
        /// registration order.
        const std::vector<std::pair<std::string, void (*)(ExtensionContext &, const MutationEvent &)>> &mutation_listeners() const
        {
            return mutation_listeners_;
        }

        /// @brief Refuses a create of your class whose data is DataT when
        /// `check` returns a message: run by create_<type> and
        /// create_<type>_batch (and so by Tcl) after their own checks,
        /// before anything changes, with the Root as it is. Only for the
        /// extension's own classes.
        template <class DataT>
        void add_create_check(le::edit::CreateCheck<DataT> check)
        {
            le::edit::create_checks<DataT>().push_back(check);
        }
        /// @brief The same for update_<type>: `check` sees the object
        /// before the change and the change.
        template <class DataT, class ChangesT>
        void add_update_check(le::edit::UpdateCheck<DataT, ChangesT> check)
        {
            le::edit::update_checks<DataT, ChangesT>().push_back(check);
        }
        /// @brief The same for delete_<type> and delete_<type>_batch, per
        /// object asked for (not for those a cascade deletes with it).
        template <class IdT>
        void add_delete_check(le::edit::DeleteCheck<IdT> check)
        {
            le::edit::delete_checks<IdT>().push_back(check);
        }

        /// @brief Adds a design-view mode for the extension being registered.
        /// Refused, with a warning, if the name isn't a valid keyword or
        /// another mode has it.
        void add_mode(ModeInfo mode);
        /// @brief Every extension mode: (extension name, mode), in registration order.
        const std::vector<std::pair<std::string, ModeInfo>> &modes() const { return modes_; }
        /// @brief The mode named `name`, or nullptr.
        const ModeInfo *find_mode(std::string_view name) const;

        /// @brief Adds a property `get` computes for each object of the
        /// class `IdT` names (e.g. le::InstanceId), each time it's read:
        /// get_properties, report_properties, the Properties panel and its
        /// CSV show it after the stored properties (when it has a value),
        /// and `-filter {.name > 2}` compares it - once per object the
        /// search considers. `ctx` is this extension's, on the session being
        /// read. `get` runs under the caller's lock with its view, on
        /// whichever thread reads, so it must only read, from `view` and
        /// ctx.with_data<T>(), and should be cheap: cache anything
        /// expensive. Everything of `ctx` that takes the session's lock
        /// (read(), write(), transaction(), current_*()) deadlocks here:
        /// use `view`. Return std::monostate for no value.
        /// Refused, with a warning, if the name isn't valid, the class has
        /// it already, or it lacks the prefix on another owner's class.
        template <typename IdT>
        bool add_property(PropertyInfo info, std::function<ComputedValue(ExtensionContext &ctx, const ReadView &view, IdT id)> get)
        {
            if (!get)
                return add_property<IdT>(std::move(info), nullptr);
            return add_property_(variant_index<IdT>(), std::move(info), /*uses_occurrence=*/false,
                                 [get = std::move(get)](ExtensionContext &ctx, const ReadView &view, const ObjectId &id, const Occurrence &)
                                 { return get(ctx, view, std::get<IdT>(id)); });
        }
        /// @brief The same, for a value that differs between the places a
        /// netlist object (Instance, Net, Port, Pin, NetBus, PortBus)
        /// appears in the hierarchy. A Design has one Schematic however
        /// often it's instantiated, so `pin:u1/a/Y` and `pin:u2/a/Y` are
        /// one `id`; `occurrence` tells them apart: the Instances walked to
        /// it from the current Schematic (view.current_schematic()), as in
        /// its token. Empty for an object of the current Schematic, of one
        /// it doesn't reach, or of any other class.
        template <typename IdT>
        bool add_property(PropertyInfo info,
                          std::function<ComputedValue(ExtensionContext &ctx, const ReadView &view, IdT id, const Occurrence &occurrence)> get)
        {
            if (!get)
                return add_property<IdT>(std::move(info), nullptr);
            return add_property_(variant_index<IdT>(), std::move(info), /*uses_occurrence=*/true,
                                 [get = std::move(get)](ExtensionContext &ctx, const ReadView &view, const ObjectId &id, const Occurrence &occurrence)
                                 { return get(ctx, view, std::get<IdT>(id), occurrence); });
        }
        /// @brief The same, for a value computed from the database alone.
        template <typename IdT>
        bool add_property(PropertyInfo info, std::function<ComputedValue(const ReadView &view, IdT id)> get)
        {
            if (!get)
                return add_property<IdT>(std::move(info), nullptr);
            return add_property_(variant_index<IdT>(), std::move(info), /*uses_occurrence=*/false,
                                 [get = std::move(get)](ExtensionContext &, const ReadView &view, const ObjectId &id, const Occurrence &)
                                 { return get(view, std::get<IdT>(id)); });
        }
        /// @brief Refused: a property needs a getter.
        template <typename IdT>
        bool add_property(PropertyInfo info, std::nullptr_t)
        {
            return add_property_(variant_index<IdT>(), std::move(info), /*uses_occurrence=*/false, nullptr);
        }

        /// @brief Whether an extension computes a property (add_property).
        bool computes_properties() const { return computes_properties_; }

        /// @brief Records where an extension's files are (le_shell does,
        /// from extensions.json).
        void set_directory(const std::string &extension, std::string directory);
        /// @brief `relative` under the extension's directory ("" if the
        /// directory isn't known); an absolute path is returned unchanged.
        std::string resource(const std::string &extension, const std::string &relative) const;

    private:
        template <typename IdT, size_t I = 0>
        static constexpr size_t variant_index()
        {
            static_assert(I < std::variant_size_v<ObjectId>, "add_property takes a readable class's id type, e.g. le::InstanceId");
            if constexpr (std::is_same_v<std::variant_alternative_t<I, ObjectId>, IdT>)
                return I;
            else
                return variant_index<IdT, I + 1>();
        }
        using PropertyGetter = std::function<ComputedValue(ExtensionContext &, const ReadView &, const ObjectId &, const Occurrence &)>;
        bool add_property_(size_t kind, PropertyInfo info, bool uses_occurrence, PropertyGetter get);

        bool computes_properties_ = false;
        std::vector<ExtensionInfo> extensions_;
        std::map<std::string, SettingsSection> settings_;
        std::vector<std::pair<std::string, void (*)(OverlayContext &)>> overlays_;
        std::vector<std::pair<std::string, void (*)(ExtensionContext &, const MutationEvent &)>> mutation_listeners_;
        std::vector<std::pair<std::string, ModeInfo>> modes_;
    };

    /// @brief This process's registry. Filled once by register_all() at
    /// startup and read-only afterwards.
    Registry &registry();

    /// @brief Tells mutation listeners of the edits the command or
    /// Transaction open on this thread has made so far, if any are waiting.
    /// ExtensionContext does it for you before it opens a view; a front end
    /// calls it before running an extension's command. Call with no view
    /// open.
    void deliver_waiting_edits(LeHandle *handle);

    // The core's C++ API (views.hpp), under the names extensions have
    // always used.
    using le::ComputedValue;
    using le::PointUm;
    using le::ReadView;
    using le::RectUm;
    using le::ShapeBuilder;
    using le::ShapeOpResult;
    using le::Transaction;
    using le::Units;
    using le::WriteView;

    /// @brief An extension's access to one session (Session::handle()).
    class ExtensionContext
    {
    public:
        ExtensionContext(LeHandle *handle, std::string_view extension_name);

        // Opening a view first tells mutation listeners of every edit this
        // thread's command or Transaction has made so far, so state they
        // keep is up to date when the view opens. So don't open one inside
        // with_data<T>() if a listener uses that T: it would wait for
        // itself.
        ReadView read() const;
        WriteView write();
        /// @brief A WriteView whose edits are one undo step labelled `label`.
        WriteView write(const std::string &label);
        Transaction transaction(const std::string &label) { return Transaction(handle_, label); }
        // These take the session's lock for the read: inside a read() or
        // write(), use the view's own accessors instead.
#include "generated/api/view_current_decls.inc"

        /// @brief The view's liberty_libraries(), for code that has the
        /// session's Root but not the view it came from. It takes no lock: call
        /// it with a view of this session open on this thread.
        std::shared_ptr<const liberty::CompiledLibraries> liberty_libraries() const;

        /// @brief Redraws the design view's overlays - for when what an
        /// overlay draws changed without the database changing (its data<T>()).
        void request_redraw();

        /// @brief A context on the same session for the extension called
        /// `extension`, to reach its data<T>()/with_data<T>() - usually a
        /// dependency's, through the C++ API it publishes. An error if no
        /// extension of that name is built into this process. The other
        /// extension's thread rules for its state still apply.
        std::expected<ExtensionContext, std::string> other(std::string_view extension) const;

        /// @brief This extension's state of type T for this session, created
        /// (default-constructed) on first use and destroyed with the session.
        /// Unsynchronized: when another thread may use the same T at the
        /// same time (an overlay on the render thread, a GUI callback, a Tcl
        /// command on the console thread), use with_data<T>() instead.
        template <class T>
        T &data()
        {
            return *static_cast<T *>(data_slot(typeid(T).name(), &make_data<T>));
        }

        /// @brief Calls `fn(T &)` on data<T>() with it locked against every
        /// other with_data<T>() for this extension and session, on any
        /// thread, and returns what `fn` returns. Don't call with_data<T>()
        /// for the same T inside `fn`, nor open a view if a mutation
        /// listener uses T.
        template <class T, class Fn>
        decltype(auto) with_data(Fn &&fn)
        {
            std::mutex *mutex = nullptr;
            T &value = *static_cast<T *>(data_slot(typeid(T).name(), &make_data<T>, &mutex));
            std::lock_guard<std::mutex> lock(*mutex);
            return std::forward<Fn>(fn)(value);
        }

    private:
        template <class T>
        static std::shared_ptr<void> make_data()
        {
            return std::make_shared<T>();
        }

        void *data_slot(const char *type_name, std::shared_ptr<void> (*make)());
        void *data_slot(const char *type_name, std::shared_ptr<void> (*make)(), std::mutex **mutex);

        LeHandle *handle_;
        std::string extension_name_;
    };
}
