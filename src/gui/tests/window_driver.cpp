#include "window_driver.hpp"

#include "le_handle.hpp"

#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest.h>
#include <tcl.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    // The widgets of the frame being drawn, and of the last whole one.
    std::vector<le::gui::test::Widget> g_drawing;
    std::vector<le::gui::test::Widget> g_drawn;
}

// What Dear ImGui calls, built with IMGUI_ENABLE_TEST_ENGINE, as it draws
// each widget: its place first, then its label and state.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext *ctx, ImGuiID id, const ImRect &bb, const ImGuiLastItemData *item_data)
{
    ImGuiWindow *const window = ctx->CurrentWindow;
    le::gui::test::Widget widget{.id = id, .window = window->RootWindow->Name, .rect = bb, .visible = window->ClipRect, .in = window};
    widget.disabled = ((item_data != nullptr ? item_data->ItemFlags : ctx->CurrentItemFlags) & ImGuiItemFlags_Disabled) != 0;
    g_drawing.push_back(std::move(widget));
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext *, ImGuiID id, const char *label, ImGuiItemStatusFlags flags)
{
    const auto widget = std::find_if(g_drawing.rbegin(), g_drawing.rend(), [&](const auto &w) { return w.id == id; });
    if (widget == g_drawing.rend())
        return;
    widget->label = label != nullptr ? label : "";
    widget->checked = (flags & ImGuiItemStatusFlags_Checked) != 0;
    widget->open = (flags & ImGuiItemStatusFlags_Opened) != 0;
}

void ImGuiTestEngineHook_Log(ImGuiContext *, const char *, ...) {}
const char *ImGuiTestEngine_FindItemDebugLabel(ImGuiContext *, ImGuiID) { return nullptr; }

namespace le::gui::test
{
    namespace
    {
        // The text a label shows; for one that shows none (an icon's button),
        // its "##id".
        std::string_view shown(std::string_view label)
        {
            if (label.starts_with("##"))
                label.remove_prefix(std::min(label.find_first_not_of('#'), label.size()));
            return label.substr(0, label.find("##"));
        }

        // The id a label names whatever it shows: "###id".
        std::string_view fixed_id(std::string_view label)
        {
            const size_t at = label.find("###");
            return at == std::string_view::npos ? std::string_view{} : label.substr(at + 3);
        }

        bool is_menu(std::string_view window) { return window.find("###Menu_") != std::string_view::npos || window.starts_with("##Popup_"); }

        bool is_in(const Widget &widget, const std::string &window)
        {
            return window == kMenu ? is_menu(widget.window) : widget.window == window || shown(widget.window) == window;
        }
    }

    WindowDriver::WindowDriver(ImVec2 size)
    {
        // The user's own settings are neither read nor written.
        ::setenv("HOME", le::test::scratch_path("home").c_str(), 1);

        Tcl_FindExecutable(nullptr);
        interp_ = Tcl_CreateInterp();
        const std::string setup = std::string("load {") + LE_TCL_MODULE_PATH + "} le_tcl\n" +
                                  "set_session_handle " + std::to_string(reinterpret_cast<int64_t>(session_.handle())) + "\n" +
                                  "source {" + LE_TCL_PROCS_PATH + "}\n_trace_rollback_commands\n" +
                                  // le_repl_eval, which doesn't tell an error from a result.
                                  "proc window_driver_eval {line} {\n"
                                  "  begin_command $line\n"
                                  "  set code [catch {uplevel #0 $line} result]\n"
                                  "  end_command 1\n"
                                  "  return -code $code $result\n"
                                  "}\n";
        if (Tcl_Init(interp_) != TCL_OK || Tcl_Eval(interp_, setup.c_str()) != TCL_OK)
            ADD_FAILURE() << "Tcl: " << Tcl_GetStringResult(interp_);

        window_ = std::make_unique<MainWindow>(session_.handle(), [](const RenderMailbox &) { return ImTextureID{1}; });
        context_ = ImGui::CreateContext();
        set_up_imgui();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = size;
        io.DeltaTime = 1.0f / 60.0f;
        unsigned char *pixels = nullptr;
        int width = 0;
        int height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        context_->TestEngineHookItems = true;
        g_drawing.clear();
        g_drawn.clear();
        settle();
    }

    WindowDriver::~WindowDriver()
    {
        ImGui::DestroyContext(context_);
        window_.reset();
        Tcl_DeleteInterp(interp_);
    }

    void WindowDriver::fail(const std::string &what, const std::string &window) const
    {
        std::string message = what;
        if (!window.empty())
        {
            message += "\n" + window + " shows:";
            for (const Widget &w : widgets(window))
                if (!w.label.empty())
                    message += " [" + w.label + "]";
            message += "\nwindows:";
            for (const ImGuiWindow *w : context_->Windows)
                if (w->WasActive && w->RootWindow == w)
                    message += std::string(" [") + w->Name + "]";
        }
        ADD_FAILURE() << message;
    }

    std::string WindowDriver::tcl(const std::string &line)
    {
        Tcl_SetVar(interp_, "window_driver_line", line.c_str(), TCL_GLOBAL_ONLY);
        const int code = Tcl_Eval(interp_, "window_driver_eval $window_driver_line");
        const std::string result = Tcl_GetStringResult(interp_);
        if (code != TCL_OK)
            fail("`" + line + "`: " + result);
        settle();
        return result;
    }

    bool WindowDriver::run_queued_commands()
    {
        bool ran = false;
        if (rendering_)
            return false;
        while (const std::optional<std::string> command = session_.requests().take_next_tcl_command())
        {
            ran = true;
            Tcl_SetVar(interp_, "window_driver_line", command->c_str(), TCL_GLOBAL_ONLY);
            if (Tcl_Eval(interp_, "window_driver_eval $window_driver_line") != TCL_OK)
                fail("the window ran `" + *command + "`: " + Tcl_GetStringResult(interp_));
        }
        return ran;
    }

    // What le_gui.cpp's render thread does, between two frames.
    bool WindowDriver::render_if_needed()
    {
        if (rendering_)
            return false;
        LeHandle *const handle = session_.handle();
        {
            const std::lock_guard<std::mutex> lock(handle->render_needed_mutex_);
            if (!window_->view_is_sized() || !handle->render_needed_ || handle->renders_held_)
                return false;
            handle->render_needed_ = false;
        }
        // The design view tells the session where the mouse is on every frame
        // it is over it, which asks for a render that changes nothing.
        const RenderedFrame rendered = session_.renderer().render();
        if (rendered.pixels == last_render_)
            return false;
        last_render_ = rendered.pixels;
        window_->mailbox().publish(rendered);
        return true;
    }

    void WindowDriver::frame()
    {
        g_drawing.clear();
        ImGui::NewFrame();
        window_->frame(1.0f, 1.0f);
        ImGui::Render();
        g_drawn = g_drawing;
    }

    void WindowDriver::settle()
    {
        // A new size of the design view is set once steady for 0.15 s, which
        // is 9 frames.
        constexpr int kQuietFrames = 12;
        constexpr int kMostFrames = 2000;
        int quiet = 0;
        for (int i = 0; i < kMostFrames; ++i)
        {
            const bool ran = run_queued_commands();
            const bool rendered = render_if_needed();
            frame();
            // Only a large schematic is placed on another thread.
            const bool placing = window_->provider().schematic_view().placing;
            if (placing)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            quiet = ran || rendered || placing ? 0 : quiet + 1;
            if (quiet == kQuietFrames)
                return;
        }
        fail("the window never settles");
    }

    std::vector<Widget> WindowDriver::widgets(const std::string &window, const std::string &label) const
    {
        std::vector<Widget> found;
        for (const Widget &w : g_drawn)
            if (is_in(w, window) && (label.empty() || w.label == label || shown(w.label) == label || fixed_id(w.label) == label))
                found.push_back(w);
        return found;
    }

    std::optional<Widget> WindowDriver::widget(const std::string &window, const std::string &label)
    {
        const std::vector<Widget> found = widgets(window, label);
        if (found.size() == 1)
            return found.front();
        fail(window + " has " + std::to_string(found.size()) + " of [" + label + "]", window);
        return std::nullopt;
    }

    void WindowDriver::move_to(ImVec2 at)
    {
        ImGui::GetIO().AddMousePosEvent(at.x, at.y);
        settle();
    }

    void WindowDriver::click_at(ImVec2 at, ImGuiMouseButton button)
    {
        move_to(at);
        ImGui::GetIO().AddMouseButtonEvent(button, true);
        frame();
        ImGui::GetIO().AddMouseButtonEvent(button, false);
        frame();
        settle();
        // Two clicks in one place aren't a double-click.
        for (int i = 0; i < 20; ++i)
            frame();
    }

    void WindowDriver::drag(ImVec2 from, ImVec2 to, ImGuiMouseButton button)
    {
        move_to(from);
        ImGui::GetIO().AddMouseButtonEvent(button, true);
        frame();
        settle();
        for (int step = 1; step <= 4; ++step)
            move_to(ImLerp(from, to, static_cast<float>(step) / 4.0f));
        ImGui::GetIO().AddMouseButtonEvent(button, false);
        frame();
        settle();
    }

    void WindowDriver::press(ImGuiKey key, ImGuiKeyChord modifiers)
    {
        ImGuiIO &io = ImGui::GetIO();
        const auto hold = [&](bool down)
        {
            for (const ImGuiKey mod : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt})
                if ((modifiers & mod) != 0)
                    io.AddKeyEvent(mod, down);
            frame();
        };
        hold(true);
        io.AddKeyEvent(key, true);
        frame();
        io.AddKeyEvent(key, false);
        frame();
        hold(false);
        settle();
    }

    void WindowDriver::click(const std::string &window, const std::string &label)
    {
        std::optional<Widget> w = widget(window, label);
        // The wheel, over the window, until the widget's middle shows.
        for (int turns = 0; w && turns < 200 && !w->visible.Contains(w->rect.GetCenter()); ++turns)
        {
            move_to(w->visible.GetCenter());
            ImGui::GetIO().AddMouseWheelEvent(0.0f, w->rect.GetCenter().y > w->visible.Max.y ? -1.0f : 1.0f);
            settle();
            w = widget(window, label);
        }
        if (!w)
            return;
        const ImVec2 middle = w->rect.GetCenter();
        if (w->disabled)
            return fail("[" + label + "] is disabled");
        if (!w->visible.Contains(middle))
            return fail("can't scroll to [" + label + "]");
        move_to(middle);
        if (context_->HoveredId != w->id)
            return fail("the mouse isn't on [" + label + "] but in " + (context_->HoveredWindow != nullptr ? context_->HoveredWindow->Name : "no window"));
        click_at(middle);
    }

    void WindowDriver::choose(const std::vector<std::string> &path)
    {
        for (size_t i = 0; i < path.size(); ++i)
            click(i == 0 ? kMenuBar : kMenu, path[i]);
    }

    bool WindowDriver::is_checked(const std::string &window, const std::string &label)
    {
        const std::optional<Widget> w = widget(window, label);
        return w && w->checked;
    }

    void WindowDriver::show_panel(const std::string &title)
    {
        ImGuiWindow *panel = nullptr;
        for (ImGuiWindow *w : context_->Windows)
            if (shown(w->Name) == title && w->DockNode != nullptr)
                panel = w;
        if (panel == nullptr || !panel->WasActive)
            return fail("no panel " + title + " is open");
        // Tabs that don't fit are reached with the arrow beside them.
        const auto tab = [&]
        {
            const ImGuiTabBar &bar = *panel->DockNode->TabBar;
            ImRect rect = panel->DC.DockTabItemRect;
            rect.Min.x = std::max(rect.Min.x, bar.ScrollingRectMinX);
            rect.Max.x = std::min(rect.Max.x, bar.ScrollingRectMaxX);
            return rect;
        };
        constexpr float kEnoughToClick = 8.0f;
        for (int i = 0; i < 20 && tab().GetWidth() < kEnoughToClick; ++i)
        {
            const char *const arrow = panel->DC.DockTabItemRect.Min.x < panel->DockNode->TabBar->ScrollingRectMinX ? "##<" : "##>";
            for (const Widget &w : g_drawn)
                if (w.label == arrow && panel->DockNode->Rect().Contains(w.rect.GetCenter()))
                {
                    click_at(w.rect.GetCenter());
                    break;
                }
        }
        if (tab().GetWidth() < kEnoughToClick)
            return fail("can't reach the tab of " + title);
        click_at(tab().GetCenter());
        if (panel->DockNode->VisibleWindow != panel)
            fail("the tab of " + title + " doesn't bring it to the front");
    }

    void WindowDriver::during_render(const std::function<void()> &steps)
    {
        rendering_ = session_.handle()->is_rendering_ = true;
        steps();
        rendering_ = session_.handle()->is_rendering_ = false;
        settle();
    }

    ImVec2 WindowDriver::on_design(double x_um, double y_um)
    {
        // The view's scale and origin, from where two of its pixels are.
        const auto [at0, um0] = window_->provider().design_point(0, 0);
        const auto [at1, um1] = window_->provider().design_point(1000, 1000);
        if (!um0 || !um1)
        {
            fail("no design is shown");
            return {};
        }
        const ImVec2 origin = window_->view_position();
        return {static_cast<float>(origin.x + 1000.0 * (x_um - um0->x) / (um1->x - um0->x)),
                static_cast<float>(origin.y + 1000.0 * (y_um - um0->y) / (um1->y - um0->y))};
    }
}
