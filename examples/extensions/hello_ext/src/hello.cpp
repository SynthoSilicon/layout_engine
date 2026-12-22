#include "hello_ext/hello.hpp"

#include <algorithm>
#include <cmath>

#include <le/extension_overlay.hpp>

static_assert(LE_EXTENSION_API_VERSION == 1, "hello_ext targets extension API v1");

namespace hello
{
    int library_count(le::ext::ExtensionContext &ctx)
    {
        const le::ext::ReadView view = ctx.read();
        return static_cast<int>(view.root().get_library_ids().size());
    }

    bool add_library(le::ext::ExtensionContext &ctx, const std::string &name)
    {
        le::ext::WriteView view = ctx.write("hello_add_library " + name);
        if (name.empty())
        {
            view.fail();
            return false;
        }
        const auto library = view.create_library({.name = "hello_" + name});
        if (!library)
        {
            view.fail();
            return false;
        }
        ctx.with_data<State>(
            [&](State &state)
            {
                ++state.libraries_added;
                state.added.push_back(*library);
            });
        return true;
    }

    void forget_added(le::ext::ExtensionContext &ctx)
    {
        ctx.with_data<State>([](State &state) { state.added.clear(); });
    }

    bool add_marker(le::ext::ExtensionContext &ctx, const std::string &name)
    {
        le::ext::WriteView view = ctx.write("hello_add_marker " + name);
        if (name.empty() || !view.create_hello_marker({.layout = view.current_layout(), .name = name}))
        {
            view.fail();
            return false;
        }
        return true;
    }
}

namespace hello
{
    std::vector<std::string> notes_on(le::ext::ExtensionContext &ctx, const std::string &library)
    {
        const le::ext::ReadView view = ctx.read();
        const le::Root &root = view.root();
        std::vector<std::string> texts;
        const le::LibraryId id = root.get_library_by_name(library);
        if (!root.get_library(id))
            return texts;
        for (const le::HelloNoteId note : root.get_library_hello_notes(id))
            texts.push_back(root.get_hello_note(note)->body);
        return texts;
    }
}

namespace
{
    // hello_ext's section of settings.json: {"version": 1, "library_name": "..."}.
    nlohmann::json save_settings(le::ext::ExtensionContext &ctx)
    {
        return {{"library_name", ctx.with_data<hello::State>([](const hello::State &state) { return state.library_name; })}};
    }

    void load_settings(le::ext::ExtensionContext &ctx, const nlohmann::json &section, int /*version*/)
    {
        if (section.contains("library_name") && section["library_name"].is_string())
            ctx.with_data<hello::State>([&](hello::State &state) { state.library_name = section["library_name"].get<std::string>(); });
    }

    // Marks the design's origin (0, 0) with a ring, when it's in view.
    void draw_origin(le::ext::OverlayContext &ctx)
    {
        if (!ctx.with_data<hello::State>([](const hello::State &state) { return state.show_origin; }))
            return;
        const le::Rect area = ctx.visible_area();
        if (area.ll.x > 0 || area.ll.y > 0 || area.ur.x < 0 || area.ur.y < 0)
            return;
        const BLPoint origin = ctx.to_pixel(le::Point{0, 0});
        ctx.canvas().set_stroke_style(BLRgba32(0xFFFFC040));
        ctx.canvas().set_stroke_width(2.0);
        ctx.canvas().stroke_circle(origin.x, origin.y, 8.0);
    }

    // The hello_mark mode's rectangle while it's dragged.
    void draw_mark_preview(le::ext::OverlayContext &ctx)
    {
        const std::optional<le::Rect> preview = ctx.with_data<hello::State>([](const hello::State &state) { return state.mark_preview; });
        if (!preview)
            return;
        const BLPoint a = ctx.to_pixel(preview->ll);
        const BLPoint b = ctx.to_pixel(preview->ur);
        ctx.canvas().set_stroke_style(BLRgba32(0xFFFFAA00));
        ctx.canvas().set_stroke_width(1.0);
        ctx.canvas().stroke_rect(BLRect(std::min(a.x, b.x), std::min(a.y, b.y), std::abs(b.x - a.x), std::abs(b.y - a.y)));
    }
}

namespace
{
    // hello_ext's own rules for its results, run by every create/update/
    // delete, from C++ or Tcl.
    std::optional<std::string> check_result_create(const le::Root &, const le::HelloResultData &data)
    {
        if (data.note == "bad")
            return std::string("a result's note can't be \"bad\"");
        return std::nullopt;
    }

    std::optional<std::string> check_result_update(const le::Root &, const le::HelloResultData &, const le::HelloResultChanges &changes)
    {
        if (changes.note && *changes.note == "bad")
            return std::string("a result's note can't be \"bad\"");
        return std::nullopt;
    }

    std::optional<std::string> check_result_delete(const le::Root &root, le::HelloResultId id)
    {
        if (const le::HelloResultData *result = root.get_hello_result(id); result && result->note == "keep")
            return std::string("this result is marked \"keep\"");
        return std::nullopt;
    }
}

namespace
{
    // Library's `hello_added_order`: its place among the libraries
    // hello_add_library added this session, from this extension's state.
    le::ext::ComputedValue added_order(le::ext::ExtensionContext &ctx, const le::ext::ReadView &, le::LibraryId id)
    {
        return ctx.with_data<hello::State>(
            [&](const hello::State &state) -> le::ext::ComputedValue
            {
                const auto found = std::ranges::find(state.added, id);
                if (found == state.added.end())
                    return std::monostate{};
                return static_cast<int64_t>(found - state.added.begin()) + 1;
            });
    }
}

namespace
{
    // Pin's `hello_via`: the name of the outermost instance its token walks
    // through (`u1` for `pin:u1/a/Y`), no value in the current schematic. One
    // Pin has a value for each place its Schematic is instantiated.
    le::ext::ComputedValue via(le::ext::ExtensionContext &, const le::ext::ReadView &view, le::PinId, const le::Occurrence &occurrence)
    {
        if (occurrence.empty())
            return std::monostate{};
        return view.root().get_instance(occurrence.path.front())->name;
    }
}

void le_ext_hello_ext_register(le::ext::Registry &registry)
{
    registry.add_property<le::PinId>({.name = "hello_via", .description = "The outermost instance it is reached through"}, via);
    registry.add_property<le::LibraryId>({.name = "hello_added_order", .description = "Its place among the libraries hello_add_library added"},
                                         added_order);
    registry.add_create_check<le::HelloResultData>(check_result_create);
    registry.add_update_check<le::HelloResultData, le::HelloResultChanges>(check_result_update);
    registry.add_delete_check<le::HelloResultId>(check_result_delete);
    registry.add_settings({.version = 1, .save = save_settings, .load = load_settings});
    registry.add_overlay(draw_origin);
    registry.add_overlay(draw_mark_preview);
    // A mode of its own: `set_mode hello_mark` in Tcl; its button and mouse
    // handling are the GUI's (gui/hello_gui.cpp).
    registry.add_mode({.name = "hello_mark", .description = "Drag a rectangle to add a marker over it (hello_ext)"});
}
