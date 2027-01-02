// Random sequences of edits, undo, redo, extension state changes, current
// object and unit changes, and save and reload, reading property tables
// through the Tcl shim after each step. Every read is compared with the
// object's properties computed afresh, and the saved-value checks
// (core/saved_value_check.hpp) compare every saved value under it, so a
// value that outlives something it depends on fails here even if nobody
// thought of that pair. At a reload, the new session must show what the old
// one did.
//
// The regular run is a few fixed seeds, so it never fails on an unrelated
// change. A failure prints its seed and steps. To run that seed again, or
// others:
//
//     LE_RANDOM_SEED=<n> [LE_RANDOM_SEEDS=<how many from n>] [LE_RANDOM_STEPS=<n>] \
//         ./random_edits_tests --gtest_filter='RandomEdits.*'
//
// It calls the shim's functions, not Tcl: the shim is linked in, so the test
// can register an extension of its own.

#include "le_handle.hpp"
#include "le_tcl_shim.hpp"
#include "views.hpp"
#include "../../core/saved_value_check.hpp"
#include "../../test_support/scratch_dir.hpp"

#include <le/extension.hpp>

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace le;

namespace
{
    constexpr const char *kExtension = "random_edits";

    // The extension's state, which its computed properties show: a load per
    // Net name, a note per Instance name, and a slack per placement of a Net
    // or Instance, by its path (`u0/i`).
    struct Loads
    {
        std::map<std::string, double> nets;
        std::map<std::string, int64_t> instances;
        std::map<std::string, int64_t> slacks;
    };

    constexpr const char *kSlack = "random_edits_slack";

    ext::ComputedValue slack(ext::ExtensionContext &ctx, const ReadView &view, const std::string &name, const Occurrence &occurrence)
    {
        std::string path;
        for (const InstanceId id : occurrence.path)
            path += view.root().get_instance(id)->name + "/";
        path += name;
        return ctx.with_data<Loads>(
            [&](const Loads &loads) -> ext::ComputedValue
            {
                const auto at = loads.slacks.find(path);
                return at == loads.slacks.end() ? ext::ComputedValue() : ext::ComputedValue(at->second);
            });
    }

    void register_extension()
    {
        static const bool registered = []
        {
            ext::Registry &registry = ext::registry();
            registry.add(ext::ExtensionInfo{.name = kExtension, .version = "1", .prefix = "RandomEdits"});
            return registry.add_property<NetId>({.name = "random_edits_load", .unit = PropertyValue::Unit::CAPACITANCE, .description = "Its load"},
                                                [](ext::ExtensionContext &ctx, const ReadView &view, NetId id) -> ext::ComputedValue
                                                {
                                                    const std::string &name = view.root().get_net(id)->name;
                                                    return ctx.with_data<Loads>(
                                                        [&](const Loads &loads) -> ext::ComputedValue
                                                        {
                                                            const auto at = loads.nets.find(name);
                                                            return at == loads.nets.end() ? ext::ComputedValue() : ext::ComputedValue(at->second);
                                                        });
                                                }) &&
                   registry.add_property<InstanceId>({.name = "random_edits_note", .description = "Its note"},
                                                     [](ext::ExtensionContext &ctx, const ReadView &view, InstanceId id) -> ext::ComputedValue
                                                     {
                                                         const std::string &name = view.root().get_instance(id)->name;
                                                         return ctx.with_data<Loads>(
                                                             [&](const Loads &loads) -> ext::ComputedValue
                                                             {
                                                                 const auto at = loads.instances.find(name);
                                                                 return at == loads.instances.end() ? ext::ComputedValue() : ext::ComputedValue(at->second);
                                                             });
                                                     }) &&
                   registry.add_property<NetId>({.name = kSlack, .description = "This placement's slack"},
                                                [](ext::ExtensionContext &ctx, const ReadView &view, NetId id, const Occurrence &occurrence)
                                                { return slack(ctx, view, view.root().get_net(id)->name, occurrence); }) &&
                   registry.add_property<InstanceId>({.name = kSlack, .description = "This placement's slack"},
                                                     [](ext::ExtensionContext &ctx, const ReadView &view, InstanceId id, const Occurrence &occurrence)
                                                     { return slack(ctx, view, view.root().get_instance(id)->name, occurrence); });
        }();
        ASSERT_TRUE(registered);
    }

    // One object's property table as Tcl reads it: the count, then each
    // name and value.
    struct ShimTable
    {
        int (*count)(const char *);
        const char *(*name)(const char *, int);
        const char *(*value)(const char *, int);
    };

    const ShimTable &shim_table(const ObjectId &id)
    {
        static const ShimTable net{net_property_count, net_property_name, net_property_value};
        static const ShimTable instance{instance_property_count, instance_property_name, instance_property_value};
        static const ShimTable pin{pin_property_count, pin_property_name, pin_property_value};
        static const ShimTable port{port_property_count, port_property_name, port_property_value};
        static const ShimTable parasitics{net_parasitics_property_count, net_parasitics_property_name, net_parasitics_property_value};
        return std::holds_alternative<NetId>(id)        ? net
               : std::holds_alternative<InstanceId>(id) ? instance
               : std::holds_alternative<PinId>(id)      ? pin
               : std::holds_alternative<PortId>(id)     ? port
                                                        : parasitics;
    }

    using Rows = std::vector<std::pair<std::string, std::string>>;

    Rows rows_of(const std::vector<PropertyValue> &properties)
    {
        Rows rows;
        for (const PropertyValue &property : properties)
            rows.emplace_back(property.name, format_property_text(property));
        return rows;
    }

    std::string to_text(const Rows &rows)
    {
        std::string text;
        for (const auto &[name, value] : rows)
            text += "    " + name + " = '" + value + "'\n";
        return text;
    }

    // CELL and CELL_X2 are cells with pins A and Z; MID has two of them
    // between its ports I and O; TOP, the design edited, places MID twice.
    class World
    {
    public:
        explicit World(std::uint64_t seed) : rng_(seed), session_(std::make_unique<Session>())
        {
            attach();
            WriteView view = session_->write();
            const LibraryId library = view.create_library({.name = "lib"}).value();
            for (const char *name : {"CELL", "CELL_X2"})
            {
                const DesignId cell = view.create_design({.library = library, .name = name}).value();
                const AbstractId abstract = view.create_abstract({.design = cell}).value();
                view.create_terminal({.abstract = abstract, .name = "A", .direction = SignalDirection::INPUT}).value();
                view.create_terminal({.abstract = abstract, .name = "Z", .direction = SignalDirection::OUTPUT}).value();
            }
            const DesignId mid = view.create_design({.library = library, .name = "MID"}).value();
            const SchematicId mid_s = view.create_schematic({.design = mid}).value();
            const NetId i = view.create_net({.schematic = mid_s, .name = "i"}).value();
            const NetId m = view.create_net({.schematic = mid_s, .name = "m"}).value();
            const NetId o = view.create_net({.schematic = mid_s, .name = "o"}).value();
            view.create_port({.schematic = mid_s, .name = "I", .direction = SignalDirection::INPUT, .net = i}).value();
            view.create_port({.schematic = mid_s, .name = "O", .direction = SignalDirection::OUTPUT, .net = o}).value();
            place(view, mid_s, "c1", "CELL", {{"A", i}, {"Z", m}});
            place(view, mid_s, "c2", "CELL", {{"A", m}, {"Z", o}});
            const DesignId top = view.create_design({.library = library, .name = "TOP"}).value();
            const SchematicId top_s = view.create_schematic({.design = top}).value();
            std::vector<NetId> nets;
            for (const char *name : {"n0", "n1", "n2", "n3"})
                nets.push_back(view.create_net({.schematic = top_s, .name = name}).value());
            view.create_port({.schematic = top_s, .name = "in", .direction = SignalDirection::INPUT, .net = nets[0]}).value();
            place(view, top_s, "u0", "MID", {{"I", nets[0]}, {"O", nets[1]}});
            place(view, top_s, "u1", "MID", {{"I", nets[1]}, {"O", nets[2]}});
            place(view, top_s, "u2", "CELL", {{"A", nets[2]}, {"Z", nets[3]}});
            view.set_current_schematic(top_s).value();
            add_parasitics(view);
        }

        ~World() { set_session_handle(0); }

        // Makes one random change and says what it was.
        std::string step()
        {
            const std::uint64_t choice = below(100);
            if (choice < 12)
                return state_change();
            if (choice < 24)
                return undo_or_redo();
            if (choice < 29)
                return change_current();
            if (choice < 34)
                return change_units();
            if (choice < 36)
                return reload();
            return edit();
        }

        // Reads the object in focus: the one read before the change, most
        // of the time, since that's the one a saved value may be kept of.
        void read_focus()
        {
            read(focus_);
            // The same object in another placement: only the occurrence differs.
            if (const std::vector<InstanceId> placements = placements_beside(focus_.occurrence); !placements.empty() && chance(50))
            {
                Object beside = focus_;
                beside.occurrence.path.back() = any(placements);
                read(beside);
                if (chance(50))
                    focus_ = beside;
            }
            if (chance(30))
            {
                focus_ = any_object();
                read(focus_);
                read(focus_);
            }
        }

        // How many reads below the current Schematic had a slack to show.
        int shown_slacks() const { return shown_slacks_; }

    private:
        using Object = OccurrenceOf<ObjectId>;

        std::uint64_t below(std::uint64_t count) { return rng_() % count; }
        bool chance(std::uint64_t percent) { return below(100) < percent; }
        template <typename T>
        T any(const std::vector<T> &from)
        {
            return from.empty() ? T{} : from[below(from.size())];
        }

        void attach() { set_session_handle(static_cast<long long>(reinterpret_cast<std::uintptr_t>(session_->handle()))); }
        ext::ExtensionContext extension() const { return ext::ExtensionContext(session_->handle(), kExtension); }

        static DesignId design(const Root &root, const std::string &name)
        {
            for (const DesignId id : root.get_design_ids())
                if (root.get_design(id)->name == name)
                    return id;
            return {};
        }

        static std::expected<InstanceId, std::string> place(WriteView &view, SchematicId schematic, const std::string &name, const std::string &of,
                                                            const std::vector<std::pair<std::string, NetId>> &pins)
        {
            const auto instance = view.create_instance({.schematic = schematic, .name = name, .reference_design = design(view.root(), of)});
            if (instance)
                for (const auto &[pin, net] : pins)
                    (void)view.create_pin({.instance = *instance, .name = pin, .net = net});
            return instance;
        }

        // Parasitics, whose values are shown in the user's units. Not saved
        // by write_db.
        void add_parasitics(WriteView &view)
        {
            const RcCornerId corner = view.create_rc_corner({.name = "typical"}).value();
            const std::vector<NetId> nets = view.root().get_net_ids();
            if (!nets.empty())
                (void)view.create_net_parasitics({.rc_corner = corner, .net = {.id = nets.front()}, .source = "test", .node_count = 1, .c1 = 2e-15});
        }

        Object any_object()
        {
            const ReadView view = session_->read();
            const Root &root = view.root();
            Object object;
            SchematicId in;
            switch (below(8))
            {
            case 0:
            case 1:
                object.id = any(root.get_net_ids());
                if (const NetData *net = root.get_net(std::get<NetId>(object.id)))
                    in = net->schematic;
                break;
            case 2:
            case 3:
                object.id = any(root.get_instance_ids());
                if (const InstanceData *instance = root.get_instance(std::get<InstanceId>(object.id)))
                    in = instance->schematic;
                break;
            case 4:
            case 5:
                object.id = any(root.get_pin_ids());
                if (const PinData *pin = root.get_pin(std::get<PinId>(object.id)))
                    if (const InstanceData *instance = root.get_instance(pin->instance))
                        in = instance->schematic;
                break;
            case 6:
                object.id = any(root.get_port_ids());
                if (const PortData *port = root.get_port(std::get<PortId>(object.id)))
                    in = port->schematic;
                break;
            default:
                object.id = any(root.get_net_parasitics_ids());
                break;
            }
            // In one of the placements of its Schematic, when it's below
            // the current one.
            std::vector<InstanceId> placements;
            if (in != view.current_schematic())
                for (const InstanceId id : root.get_schematic_instances(view.current_schematic()))
                    if (root.get_design_schematic(root.get_instance(id)->reference_design) == in && in.valid())
                        placements.push_back(id);
            if (!placements.empty())
                object.occurrence.path = {any(placements)};
            return object;
        }

        // The Instances of the same Design beside the last one `occurrence`
        // walks; none for an empty or stale one.
        std::vector<InstanceId> placements_beside(const Occurrence &occurrence) const
        {
            const ReadView view = session_->read();
            const Root &root = view.root();
            const InstanceData *last = occurrence.empty() ? nullptr : root.get_instance(occurrence.path.back());
            std::vector<InstanceId> placements;
            if (last)
                for (const InstanceId id : root.get_schematic_instances(last->schematic))
                    if (id != occurrence.path.back() && root.get_instance(id)->reference_design == last->reference_design)
                        placements.push_back(id);
            return placements;
        }

        // Reads `object`'s table through the shim, as Tcl does, and expects
        // what its properties are now.
        void read(const Object &object)
        {
            std::string token;
            Rows expected;
            {
                const ReadView view = session_->read();
                token = view.format_token(object.id, object.occurrence);
                const auto named = view.resolve_occurrence_token(token);
                if (!named)
                    return; // deleted, or not below the current Schematic
                expected = rows_of(view.properties(named->id, named->occurrence));
            }
            // The per-placement property, from the state itself: a value for
            // another placement would be in both tables.
            if (std::holds_alternative<NetId>(object.id) || std::holds_alternative<InstanceId>(object.id))
            {
                const std::string want = extension().with_data<Loads>(
                    [&](const Loads &loads)
                    {
                        const auto at = loads.slacks.find(token.substr(token.find(':') + 1));
                        return at == loads.slacks.end() ? std::string() : std::to_string(at->second);
                    });
                const auto row = std::ranges::find(expected, kSlack, &Rows::value_type::first);
                EXPECT_EQ(row == expected.end() ? std::string() : row->second, want) << token << "'s slack";
                shown_slacks_ += !want.empty() && token.find('/') != std::string::npos;
            }
            const ShimTable &table = shim_table(object.id);
            Rows shown;
            const int count = table.count(token.c_str());
            for (int row = 0; row < count; ++row)
            {
                std::string name = table.name(token.c_str(), row);
                shown.emplace_back(std::move(name), table.value(token.c_str(), row));
            }
            EXPECT_EQ(shown, expected) << token << " shows\n" << to_text(shown) << "  but is\n" << to_text(expected);
        }

        std::string state_change()
        {
            std::string net, instance;
            if (chance(40))
            {
                const std::string token = session_->read().format_token(focus_.id, focus_.occurrence);
                const std::string path = token.substr(token.find(':') + 1);
                const int64_t value = static_cast<int64_t>(below(1000));
                extension().with_data<Loads>([&](Loads &loads) { loads.slacks[path] = value; });
                return std::format("extension state of {}: slack {}", token, value);
            }
            {
                const ReadView view = session_->read();
                const Root &root = view.root();
                // The object in focus, most often: a change to another
                // doesn't show.
                const NetId *net_id = std::get_if<NetId>(&focus_.id);
                const InstanceId *instance_id = std::get_if<InstanceId>(&focus_.id);
                if (const NetData *data = root.get_net(net_id && chance(80) ? *net_id : any(root.get_net_ids())))
                    net = data->name;
                if (const InstanceData *data = root.get_instance(instance_id && chance(80) ? *instance_id : any(root.get_instance_ids())))
                    instance = data->name;
            }
            const bool clear = chance(25);
            const int value = static_cast<int>(below(1000));
            const bool on_net = std::holds_alternative<InstanceId>(focus_.id) ? chance(20) : chance(80);
            extension().with_data<Loads>(
                [&](Loads &loads)
                {
                    if (clear && on_net)
                        loads.nets.erase(net);
                    else if (clear)
                        loads.instances.erase(instance);
                    else if (on_net)
                        loads.nets[net] = value * 1e-15;
                    else
                        loads.instances[instance] = value;
                });
            return std::format("extension state of {}: {}", on_net ? "net " + net : "instance " + instance, clear ? "cleared" : std::to_string(value));
        }

        std::string undo_or_redo()
        {
            WriteView view = session_->write();
            const bool undo = chance(60);
            const auto done = undo ? view.undo() : view.redo();
            return std::format("{}: {}", undo ? "undo" : "redo", done ? (*done ? "done" : "nothing to do") : done.error());
        }

        std::string change_current()
        {
            WriteView view = session_->write();
            const SchematicId schematic = any(view.root().get_schematic_ids());
            const SchematicData *data = view.root().get_schematic(schematic);
            if (!data || !view.set_current_schematic(schematic))
                return "current schematic: refused";
            return "current schematic: " + view.root().get_design(data->design)->name;
        }

        std::string change_units()
        {
            UserUnits units;
            units.capacitance = chance(50) ? 1e-15 : 1e-12;
            session_->write().set_user_units(units);
            return std::format("capacitance unit: {}", units.capacitance);
        }

        // Every Net's, Instance's, Pin's and Port's table by token, each
        // value's words sorted: a list's order may differ after a reload.
        std::map<std::string, Rows> everything() const
        {
            const ReadView view = session_->read();
            const Root &root = view.root();
            std::map<std::string, Rows> tables;
            const auto add = [&](const auto &ids)
            {
                for (const auto id : ids)
                {
                    const std::string token = view.format_token(id);
                    const auto named = view.resolve_token(token);
                    if (!named || *named != ObjectId(id))
                        continue;
                    Rows rows = rows_of(view.properties(id));
                    for (auto &[name, value] : rows)
                    {
                        std::istringstream text(value);
                        std::multiset<std::string> words;
                        for (std::string word; text >> word;)
                            words.insert(word);
                        value.clear();
                        for (const std::string &word : words)
                            value += (value.empty() ? "" : " ") + word;
                    }
                    tables.emplace(token, std::move(rows));
                }
            };
            add(root.get_net_ids());
            add(root.get_instance_ids());
            add(root.get_pin_ids());
            add(root.get_port_ids());
            return tables;
        }

        std::string reload()
        {
            const std::string path = le::test::scratch_path("random_edits.led");
            {
                const auto written = session_->write().write_db(path, /*with_session=*/true);
                EXPECT_TRUE(written) << (written ? "" : written.error());
            }
            const std::map<std::string, Rows> before = everything();
            const Loads loads = extension().with_data<Loads>([](const Loads &state) { return state; });
            const UserUnits units = session_->read().user_units();
            // The old session outlives the new one's creation, so their
            // Roots never share an address: a process has one session, and
            // saved values tell databases apart by it.
            auto next = std::make_unique<Session>();
            {
                const auto loaded = next->write().read_db(path, /*with_session=*/true);
                EXPECT_TRUE(loaded) << (loaded ? "" : loaded.error());
            }
            std::swap(session_, next);
            attach();
            next.reset(); // a later Session may take its address
            extension().with_data<Loads>([&](Loads &state) { state = loads; });
            session_->write().set_user_units(units);
            const std::map<std::string, Rows> after = everything();
            EXPECT_EQ(before.size(), after.size());
            for (const auto &[token, rows] : before)
            {
                const auto at = after.find(token);
                if (at == after.end())
                    ADD_FAILURE() << token << " is gone after a reload";
                else
                    EXPECT_EQ(rows, at->second) << token << " was\n" << to_text(rows) << "  and after a reload is\n" << to_text(at->second);
            }
            {
                WriteView view = session_->write();
                add_parasitics(view);
            }
            focus_ = any_object();
            return "save and reload";
        }

        // One random database edit, an undo step of its own; one in ten is
        // rolled back.
        std::string edit()
        {
            WriteView view = session_->write("random edit");
            const Root &root = view.root();
            const SchematicId schematic = any(root.get_schematic_ids());
            const std::vector<NetId> nets = root.get_schematic_nets(schematic);
            const std::vector<InstanceId> instances = root.get_schematic_instances(schematic);
            const NetId *focus_net = std::get_if<NetId>(&focus_.id);
            const InstanceId *focus_instance = std::get_if<InstanceId>(&focus_.id);
            const NetId net = focus_net && root.get_net(*focus_net) && chance(50) ? *focus_net : any(nets);
            const InstanceId instance = focus_instance && root.get_instance(*focus_instance) && chance(50) ? *focus_instance : any(instances);
            const PinId pin = root.get_instance(instance) ? any(root.get_instance_pins(instance)) : PinId{};
            // Few names, so edits collide and undo brings names back.
            const std::string net_name = std::format("n{}", below(8)), instance_name = std::format("u{}", below(8));
            const auto done = [](const auto &result) { return result ? std::string() : " (refused: " + result.error() + ")"; };
            std::string what;
            switch (below(18))
            {
            case 0:
                what = "create net " + net_name + done(view.create_net({.schematic = schematic, .name = net_name}));
                break;
            case 1:
            case 2:
                what = "rename a net to " + net_name + done(view.update_net(net, {.name = net_name}));
                break;
            case 3:
                what = chance(50) ? "make a net a supply" + done(view.update_net(net, {.use = SignalUse::POWER})) : "clear a net's use" + done(view.update_net(net, {.clear_use = true}));
                break;
            case 4:
                what = "delete a net" + done(view.delete_net(net));
                break;
            case 5:
            {
                const bool mid = chance(30);
                what = std::string("place ") + (mid ? "MID" : "CELL") + " as " + instance_name +
                       done(place(view, schematic, instance_name, mid ? "MID" : "CELL", {{mid ? "I" : "A", any(nets)}, {mid ? "O" : "Z", any(nets)}}));
                break;
            }
            case 6:
            case 7:
                if (chance(30))
                    what = "mark an instance" + done(view.update_instance(instance, {.dont_touch = chance(50), .size_only = chance(50)}));
                else
                    what = "rename an instance to " + instance_name + done(view.update_instance(instance, {.name = instance_name}));
                break;
            case 8:
            {
                const char *to = chance(20) ? "MID" : chance(50) ? "CELL" : "CELL_X2";
                what = std::string("swap an instance to ") + to + done(view.update_instance(instance, {.reference_design = design(root, to)}));
                break;
            }
            case 9:
                what = "delete an instance" + done(view.delete_instance(instance));
                break;
            case 10:
            case 11:
                what = "reconnect a pin" + done(view.update_pin(pin, {.net = any(nets)}));
                break;
            case 12:
            case 13:
                what = chance(30) ? "part a net from the one it's joined to" + done(view.update_net(net, {.joined_to = NetId{}}))
                                  : "join two nets" + done(view.update_net(net, {.joined_to = any(nets)}));
                break;
            case 14:
                what = chance(70) ? "shield a net with " + net_name + done(view.update_net(net, {.shield_nets = CompactVector<std::string>{net_name, "VSS"}}))
                                  : "clear a net's shields" + done(view.update_net(net, {.shield_nets = CompactVector<std::string>{}}));
                break;
            case 15:
            case 16:
            {
                // What the pins of a cell's Instances are.
                const AbstractId abstract = root.get_design_abstract(design(root, chance(70) ? "CELL" : "CELL_X2"));
                const TerminalId terminal = any(root.get_abstract_terminals(abstract));
                const std::string name = chance(50) ? "A" : "Z";
                const SignalDirection direction = chance(50) ? SignalDirection::INPUT : SignalDirection::OUTPUT;
                switch (below(4))
                {
                case 0:
                    what = "create terminal " + name + done(view.create_terminal({.abstract = abstract, .name = name, .direction = direction}));
                    break;
                case 1:
                    what = "delete a terminal" + done(view.delete_terminal(terminal));
                    break;
                case 2:
                    what = "rename a terminal to " + name + done(view.update_terminal(terminal, {.name = name}));
                    break;
                default:
                    what = "change a terminal's direction and use" +
                           done(view.update_terminal(terminal, {.direction = direction, .use = chance(50) ? SignalUse::POWER : SignalUse::SIGNAL}));
                    break;
                }
                break;
            }
            default:
            {
                const std::vector<PortId> ports = root.get_schematic_ports(schematic);
                if (!ports.empty() && chance(50))
                    what = "reconnect a port" + done(view.update_port(any(ports), {.net = any(nets)}));
                else
                    what = "create a port" + done(view.create_port({.schematic = schematic, .name = std::format("p{}", below(4)), .direction = SignalDirection::INPUT, .net = any(nets)}));
                break;
            }
            }
            if (chance(10))
            {
                // Read inside the step, so a value is saved that the
                // rollback then changes.
                (void)view.format_token(focus_.id, focus_.occurrence);
                view.fail();
                what += ", rolled back";
            }
            return what;
        }

        std::mt19937_64 rng_;
        std::unique_ptr<Session> session_;
        Object focus_;
        int shown_slacks_ = 0;
    };

    std::uint64_t setting(const char *name, std::uint64_t otherwise)
    {
        const char *value = std::getenv(name);
        return value && *value ? std::strtoull(value, nullptr, 10) : otherwise;
    }

    // Turns the saved-value checks on, reporting to GTest rather than
    // aborting, so a failure prints its seed and steps.
    struct CheckSavedValues
    {
#ifndef NDEBUG
        bool before = saved_values::enabled();
        CheckSavedValues()
        {
            saved_values::set_failure_handler([](const std::string &message) { ADD_FAILURE() << message; });
            saved_values::set_enabled(true);
        }
        ~CheckSavedValues()
        {
            saved_values::set_enabled(before);
            saved_values::set_failure_handler(nullptr);
        }
#endif
    };
}

TEST(RandomEdits, EveryReadIsCurrent)
{
    register_extension();
    const CheckSavedValues checks;
    spdlog::set_level(spdlog::level::err); // a line per save and reload would bury a failure
    const std::uint64_t first = setting("LE_RANDOM_SEED", 1);
    const std::uint64_t seeds = setting("LE_RANDOM_SEEDS", std::getenv("LE_RANDOM_SEED") ? 1 : 10);
    const std::uint64_t steps = setting("LE_RANDOM_STEPS", 200);
    int shown_slacks = 0;
    for (std::uint64_t seed = first; seed < first + seeds; ++seed)
    {
        World world(seed);
        std::string log;
        for (std::uint64_t step = 0; step < steps; ++step)
        {
            log += std::format("  {}: {}\n", step, world.step());
            world.read_focus();
            if (HasFailure())
                FAIL() << "seed " << seed << " failed at step " << step << ". Run it again with LE_RANDOM_SEED=" << seed << " LE_RANDOM_STEPS=" << step + 1
                       << ". Its steps:\n" << log;
        }
        shown_slacks += world.shown_slacks();
    }
    if (seeds >= 10 && steps >= 200)
        EXPECT_GT(shown_slacks, 0) << "no read showed a value of one placement";
}

// A new database at a closed one's address, with as many edits, isn't
// mistaken for it.
TEST(PropertyTable, IsNotKeptForAnotherDatabaseAtTheSameAddress)
{
    std::optional<LeHandle> handle;
    const auto direction = [&](SignalDirection of)
    {
        handle.emplace();
        set_session_handle(static_cast<long long>(reinterpret_cast<std::uintptr_t>(&*handle)));
        {
            WriteView view(&*handle);
            const DesignId top = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "TOP"}).value();
            const SchematicId schematic = view.create_schematic({.design = top}).value();
            EXPECT_TRUE(view.create_port({.schematic = schematic, .name = "p", .direction = of}));
            EXPECT_TRUE(view.set_current_schematic(schematic));
        }
        const int count = port_property_count("port:p");
        std::string shown;
        for (int row = 0; row < count; ++row)
            if (std::string_view(port_property_name("port:p", row)) == "direction")
                shown = port_property_value("port:p", row);
        return std::pair(shown, handle->root.mutation_version());
    };
    const auto first = direction(SignalDirection::INPUT);
    const auto second = direction(SignalDirection::OUTPUT);
    set_session_handle(0);
    ASSERT_EQ(first.second, second.second) << "the edit count tells them apart";
    EXPECT_EQ(first.first, "INPUT");
    EXPECT_EQ(second.first, "OUTPUT");
}

#ifndef NDEBUG
TEST(RandomEdits, APropertyTableLeftBehindIsReported)
{
    std::vector<std::string> reports;
    const CheckSavedValues checks;
    saved_values::set_failure_handler([&](const std::string &message) { reports.push_back(message); });
    Session session;
    set_session_handle(static_cast<long long>(reinterpret_cast<std::uintptr_t>(session.handle())));
    PortId port;
    {
        WriteView view = session.write();
        const DesignId top = view.create_design({.library = view.create_library({.name = "lib"}).value(), .name = "TOP"}).value();
        const SchematicId schematic = view.create_schematic({.design = top}).value();
        port = view.create_port({.schematic = schematic, .name = "p", .direction = SignalDirection::INPUT}).value();
        ASSERT_TRUE(view.set_current_schematic(schematic));
    }
    ASSERT_GT(port_property_count("port:p"), 0);
    ASSERT_GT(port_property_count("port:p"), 0);
    EXPECT_TRUE(reports.empty());

    // Changed without moving the database version the table is kept by.
    const_cast<Root &>(session.read().root()).get_port(port)->direction = SignalDirection::OUTPUT;
    (void)port_property_count("port:p");
    set_session_handle(0);
    EXPECT_EQ(reports, std::vector<std::string>{"stale saved value: an object's property table: direction 'INPUT' is now direction 'OUTPUT'"});
}
#endif
