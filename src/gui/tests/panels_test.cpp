#include "panels.hpp"

#include "gui_provider.hpp"
#include "components/design_saver.hpp"
#include "components/icon.hpp"
#include "components/library_browser.hpp"
#include "components/reports_panel.hpp"
#include "components/settings_panel.hpp"
#include "theme.hpp"

#include <gtest/gtest.h>
#include "../../test_support/scratch_dir.hpp"
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <unistd.h>
#include <string>
#include <thread>
#include <vector>

namespace
{
    using le::gui::DockSlot;
    using le::gui::Panel;
    using le::gui::PanelList;

    // A Dear ImGui context with no backend: frames run, nothing is shown.
    struct HeadlessImGui
    {
        HeadlessImGui()
        {
            ImGui::CreateContext();
            ImGuiIO &io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
            io.DisplaySize = ImVec2(800, 600);
            io.DeltaTime = 1.0f / 60.0f;
            unsigned char *pixels = nullptr;
            int width = 0;
            int height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        }
        ~HeadlessImGui() { ImGui::DestroyContext(); }

        template <class F>
        void frame(F &&body)
        {
            ImGui::NewFrame();
            body();
            ImGui::Render();
        }
    };

    struct Session
    {
        le::Session session;
        LeHandle *handle = session.handle();

        void create_library(const std::string &name)
        {
            ASSERT_TRUE(session.write().create_library(le::LibraryData{.name = name}).has_value());
        }
        void write_db(const std::string &path)
        {
            ASSERT_TRUE(session.write().write_db(path, true).has_value());
        }
        std::string queued() { return session.requests().take_next_tcl_command().value_or(""); }
    };

    struct Counter
    {
        int frames = 0;
    };
}

TEST(Panels, ImGuiNameAddsTheIdOnlyWhenItDiffers)
{
    EXPECT_EQ((Panel{"Browser", "Browser"}.imgui_name()), "Browser");
    EXPECT_EQ((Panel{"Hello", "ext.hello_ext.Hello"}.imgui_name()), "Hello###ext.hello_ext.Hello");
}

TEST(Panels, OnlyOpenPanelsAreDrawn)
{
    HeadlessImGui imgui;
    int a = 0;
    int b = 0;
    PanelList panels;
    panels.add({"A", "A", DockSlot::LEFT, [&] { ++a; }});
    panels.add({"B", "B", DockSlot::RIGHT, [&] { ++b; }, false});
    imgui.frame([&] { panels.draw(); });
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 0);

    panels.find("A")->open = false;
    panels.find("B")->open = true;
    imgui.frame([&] { panels.draw(); });
    EXPECT_EQ(a, 1);
    EXPECT_EQ(b, 1);
    EXPECT_TRUE(panels.any_in(DockSlot::RIGHT));
    EXPECT_FALSE(panels.any_in(DockSlot::BOTTOM));
}

TEST(Panels, APanelTheSavedLayoutHasNeverSeenDocksBesideItsSlot)
{
    constexpr ImGuiID kDockSpace = 0x1234;
    const auto saved_dock = [](const char *name)
    {
        const ImGuiWindowSettings *settings = ImGui::FindWindowSettingsByID(ImHashStr(name));
        return settings != nullptr ? settings->DockId : 0u;
    };

    // A layout saved by a build without the Hello and Strip panels.
    std::string ini;
    ImGuiID right = 0;
    ImGuiID center = 0;
    {
        HeadlessImGui imgui;
        imgui.frame([&]
                    {
                        ImGui::DockBuilderAddNode(kDockSpace, ImGuiDockNodeFlags_DockSpace);
                        ImGui::DockBuilderSetNodeSize(kDockSpace, ImVec2(800, 600));
                        center = kDockSpace;
                        right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.3f, nullptr, &center);
                        ImGui::DockBuilderDockWindow("Properties", right);
                        ImGui::DockBuilderDockWindow("Layout", center);
                        ImGui::DockBuilderFinish(kDockSpace); });
        for (int i = 0; i < 3; ++i)
            imgui.frame([]
                        {
                            ImGui::DockSpaceOverViewport(kDockSpace);
                            ImGui::Begin("Properties");
                            ImGui::End();
                            ImGui::Begin("Layout");
                            ImGui::End(); });
        ini = ImGui::SaveIniSettingsToMemory();
    }

    HeadlessImGui imgui;
    ImGui::LoadIniSettingsFromMemory(ini.c_str());
    PanelList panels;
    panels.add({"Properties", "Properties", DockSlot::RIGHT, nullptr});
    panels.add({"Hello", "ext.hello_ext.Hello", DockSlot::RIGHT, nullptr});
    panels.add({"Strip", "ext.acme.Strip", DockSlot::BOTTOM, nullptr});
    imgui.frame([&]
                {
                    panels.dock_panels_missing_from_saved_layout("Layout");
                    EXPECT_EQ(saved_dock("Hello###ext.hello_ext.Hello"), right);
                    EXPECT_EQ(saved_dock("Strip###ext.acme.Strip"), center);
                    EXPECT_EQ(saved_dock("Properties"), right); });
}

TEST(Panels, OpenStateRoundTripsThroughTheIniAndKeepsUnknownPanels)
{
    PanelList panels;
    panels.add({"A", "A", DockSlot::LEFT, nullptr});
    panels.add({"B", "B", DockSlot::RIGHT, nullptr});
    panels.read_ini_line("A=0");
    panels.read_ini_line("ext.gone.Window=1");
    panels.read_ini_line("garbage");
    EXPECT_FALSE(panels.find("A")->open);
    EXPECT_TRUE(panels.find("B")->open);
    EXPECT_EQ(panels.ini_section(), "[LayoutEngine][Panels]\nA=0\nB=1\next.gone.Window=1\n\n");
}

TEST(ExtensionGui, RegistrationsCarryTheirExtension)
{
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry registry("acme");
    registry.add_window({.title = "Router", .dock = le::ext::Dock::BOTTOM, .draw = [](le::ext::ExtGuiContext &) {}});
    registry.add_menu_item({.label = "Route", .action = [](le::ext::ExtGuiContext &) {}});
    ASSERT_EQ(le::gui::extension_windows().size(), 1u);
    EXPECT_EQ(le::gui::extension_windows()[0].extension, "acme");
    EXPECT_EQ(le::gui::extension_windows()[0].window.title, "Router");
    EXPECT_EQ(le::gui::dock_slot(le::gui::extension_windows()[0].window.dock), DockSlot::BOTTOM);
    ASSERT_EQ(le::gui::extension_menu_items().size(), 1u);
    EXPECT_EQ(le::gui::extension_menu_items()[0].extension, "acme");
    le::gui::clear_extension_gui_registrations();
    EXPECT_TRUE(le::gui::extension_windows().empty());
}

TEST(ExtensionGui, MenuItemsAreGroupedPerExtensionInRegistrationOrder)
{
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry acme("acme");
    le::ext::GuiRegistry beta("beta");
    acme.add_menu_item({.label = "Route", .action = [](le::ext::ExtGuiContext &) {}});
    beta.add_menu_item({.label = "Check", .action = [](le::ext::ExtGuiContext &) {}});
    acme.add_menu_item({.label = "Unroute", .action = [](le::ext::ExtGuiContext &) {}});
    const std::vector<le::gui::ExtensionMenu> menus = le::gui::extension_menus();
    ASSERT_EQ(menus.size(), 2u);
    EXPECT_EQ(menus[0].extension, "acme");
    ASSERT_EQ(menus[0].items.size(), 2u);
    EXPECT_EQ(menus[0].items[0]->label, "Route");
    EXPECT_EQ(menus[0].items[1]->label, "Unroute");
    EXPECT_EQ(menus[1].extension, "beta");
    ASSERT_EQ(menus[1].items.size(), 1u);
    le::gui::clear_extension_gui_registrations();
}

TEST(ExtensionGui, ContextSharesStateWithTheExtensionAndNeverWaitsToRead)
{
    Session session;
    le::gui::GuiProvider provider(session.handle);
    provider.refresh();
    le::ext::ExtGuiContext gui(provider, session.handle, "acme");
    le::ext::ExtensionContext core(session.handle, "acme");
    core.data<Counter>().frames = 3;
    EXPECT_EQ(gui.data<Counter>().frames, 3);
    EXPECT_FALSE(gui.is_busy());
    EXPECT_EQ(gui.selection_count(), 0);

    session.create_library("lib1");
    {
        const le::ext::ReadView view = gui.read();
        ASSERT_TRUE(view.valid());
        EXPECT_EQ(view.root().get_library_ids().size(), 1u);
    }

    // Another thread holds the database for an edit: read() gives up at once.
    std::atomic<bool> holding{false};
    std::atomic<bool> release{false};
    std::thread writer([&]
                       {
                           le::ext::WriteView view = core.write();
                           holding = true;
                           while (!release)
                               std::this_thread::yield(); });
    while (!holding)
        std::this_thread::yield();
    EXPECT_FALSE(gui.read().valid());
    release = true;
    writer.join();
    EXPECT_TRUE(gui.read().valid());
}

// DesignSaver: Save asks before replacing an existing file unless the
// confirm_overwrite setting is off, and writes straight away otherwise.
class DesignSaverTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        session.create_library("lib");
        path = le::test::scratch_path("design_saver.led");
        std::filesystem::remove(path);
    }
    void TearDown() override { std::filesystem::remove(path); }

    void refresh() { provider.refresh(); }

    Session session;
    le::gui::GuiProvider provider{session.handle};
    HeadlessImGui imgui;
    std::string path;
};

TEST_F(DesignSaverTest, SaveAsksBeforeOverwritingAnExistingFile)
{
    session.write_db(path); // the design's file now exists
    session.create_library("edited");
    refresh();
    le::gui::DesignSaver saver(true);
    imgui.frame([&] {
        saver.save(provider);
        saver.draw(provider);
    });
    EXPECT_TRUE(saver.busy()) << "waiting for the overwrite answer";
    EXPECT_TRUE(saver.status().empty()) << "nothing written yet";
    EXPECT_TRUE(provider.has_unsaved_design());
}

TEST_F(DesignSaverTest, SaveWritesStraightAwayWhenTheQuestionIsOff)
{
    session.write_db(path);
    session.create_library("edited");
    session.session.write().set_confirm_overwrite(false);
    refresh();
    le::gui::DesignSaver saver(true);
    imgui.frame([&] {
        saver.save(provider);
        saver.draw(provider);
    });
    EXPECT_FALSE(saver.busy());
    EXPECT_EQ(saver.status(), "Saved to " + path);
    EXPECT_FALSE(provider.has_unsaved_design());
}

TEST_F(DesignSaverTest, TheMenusSaverQueuesWriteDb)
{
    session.write_db(path);
    std::filesystem::remove(path); // nothing to overwrite now
    refresh();
    le::gui::DesignSaver saver(false);
    imgui.frame([&] { saver.save(provider); });
    const std::string command = session.queued();
    EXPECT_EQ(command.rfind("write_db ", 0), 0u) << command;
}

TEST(ExtensionGui, KeyBindingsOnCoreKeysOrTakenCombinationsAreRefused)
{
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry acme("acme");
    le::ext::GuiRegistry beta("beta");
    acme.add_key_binding({.key = ImGuiKey_Z, .action = [](le::ext::ExtGuiContext &) {}});              // core key
    acme.add_key_binding({.key = ImGuiKey_M, .ctrl = true, .action = [](le::ext::ExtGuiContext &) {}}); // core, any modifiers
    acme.add_key_binding({.key = ImGuiKey_H, .action = [](le::ext::ExtGuiContext &) {}});
    beta.add_key_binding({.key = ImGuiKey_H, .action = [](le::ext::ExtGuiContext &) {}});              // taken by acme
    beta.add_key_binding({.key = ImGuiKey_H, .shift = true, .action = [](le::ext::ExtGuiContext &) {}});
    ASSERT_EQ(le::gui::extension_key_bindings().size(), 2u);
    EXPECT_EQ(le::gui::extension_key_bindings()[0].extension, "acme");
    EXPECT_EQ(le::gui::extension_key_bindings()[1].extension, "beta");
    EXPECT_TRUE(le::gui::extension_key_bindings()[1].binding.shift);
    le::gui::clear_extension_gui_registrations();
}

TEST(ExtensionGui, ToolbarButtonsAndSettingsPanelsCarryTheirExtension)
{
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry acme("acme");
    acme.add_toolbar_button({.icon = le::Icon::Move, .label = "Acme", .modes = le::ext::TOOLBAR_EDIT, .action = [](le::ext::ExtGuiContext &) {}});
    acme.add_settings_panel([](le::ext::ExtGuiContext &) {});
    ASSERT_EQ(le::gui::extension_toolbar_buttons().size(), 1u);
    EXPECT_EQ(le::gui::extension_toolbar_buttons()[0].extension, "acme");
    EXPECT_EQ(le::gui::extension_toolbar_buttons()[0].button.modes, static_cast<uint32_t>(le::ext::TOOLBAR_EDIT));
    EXPECT_EQ(le::gui::extension_toolbar_buttons()[0].button.icon, le::Icon::Move);
    ASSERT_EQ(le::gui::extension_settings_panels().size(), 1u);
    EXPECT_EQ(le::gui::extension_settings_panels()[0].extension, "acme");
    le::gui::clear_extension_gui_registrations();
}

namespace
{
    // Core modes for the GUI tests, registered once for the process as
    // register_all would: acme_region (given a GUI below) and acme_other.
    void register_core_modes()
    {
        static const bool registered = []
        {
            le::ext::registry().add(le::ext::ExtensionInfo{.name = "acme", .version = "1"});
            le::ext::registry().add_mode({.name = "acme_region", .description = "Drag a region"});
            le::ext::registry().add_mode({.name = "acme_other", .description = "Another"});
            return true;
        }();
        (void)registered;
    }

    // What the test mode's handlers were called with, in order.
    std::vector<std::string> &mode_log()
    {
        static std::vector<std::string> log;
        return log;
    }

    std::string describe(const char *what, const le::ext::ModeEvent &event)
    {
        return std::string(what) + " " + std::to_string(event.dbu.x) + "," + std::to_string(event.dbu.y) + " from " + std::to_string(event.start_dbu.x) +
               "," + std::to_string(event.start_dbu.y) + (event.is_click ? " click" : "") + (event.shift ? " shift" : "");
    }

    le::ext::GuiMode logging_mode(std::string name)
    {
        return le::ext::GuiMode{
            .name = std::move(name),
            .label = "Region",
            .icon = le::Icon::Move,
            .on_enter = [](le::ext::ExtGuiContext &) { mode_log().push_back("enter"); },
            .on_exit = [](le::ext::ExtGuiContext &) { mode_log().push_back("exit"); },
            .on_press = [](le::ext::ExtGuiContext &, const le::ext::ModeEvent &e) { mode_log().push_back(describe("press", e)); },
            .on_drag = [](le::ext::ExtGuiContext &, const le::ext::ModeEvent &e) { mode_log().push_back(describe("drag", e)); },
            .on_release = [](le::ext::ExtGuiContext &, const le::ext::ModeEvent &e) { mode_log().push_back(describe("release", e)); },
            .on_cancel = [](le::ext::ExtGuiContext &) { mode_log().push_back("cancel"); },
            .on_hover = [](le::ext::ExtGuiContext &, const le::ext::ModeEvent &e) { mode_log().push_back(describe("hover", e)); },
        };
    }

    // 10 dbu per pixel, 0.01 um per dbu.
    le::gui::DesignPoint ten_dbu_per_pixel(int32_t x, int32_t y)
    {
        return {le::Point{x * 10, y * 10}, le::PointUm{x * 0.1, y * 0.1}};
    }

    le::gui::DesignViewInput hover_at(int32_t x, int32_t y) { return {.hovered = true, .x_px = x, .y_px = y}; }
}

TEST(ExtensionGui, AModesGuiNeedsTheExtensionsOwnCoreModeAndIsGivenOnce)
{
    register_core_modes();
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry acme("acme");
    le::ext::GuiRegistry beta("beta");
    acme.add_mode({.name = "no_such_mode"}); // never registered
    beta.add_mode({.name = "acme_region"});  // acme's, not beta's
    acme.add_mode({.name = "acme_region", .label = "Region"});
    acme.add_mode({.name = "acme_region", .label = "Again"}); // already has a GUI
    ASSERT_EQ(le::gui::extension_modes().size(), 1u);
    EXPECT_EQ(le::gui::extension_modes()[0].extension, "acme");
    ASSERT_NE(le::gui::find_extension_mode("acme_region"), nullptr);
    EXPECT_EQ(le::gui::find_extension_mode("acme_region")->mode.label, "Region");
    EXPECT_EQ(le::gui::find_extension_mode("acme_other"), nullptr);
    le::gui::clear_extension_gui_registrations();
    EXPECT_TRUE(le::gui::extension_modes().empty());
}

TEST(ExtensionGui, ToolbarButtonsAndKeysFollowTheMode)
{
    using le::InteractionMode;
    const le::ext::GuiToolbarButton everywhere{};
    const le::ext::GuiToolbarButton edit_only{.modes = le::ext::TOOLBAR_EDIT};
    const le::ext::GuiToolbarButton any_extension_mode{.modes = le::ext::TOOLBAR_EXTENSION_MODES};
    const le::ext::GuiToolbarButton region_only{.modes = le::ext::TOOLBAR_SELECT, .mode = "acme_region"};
    EXPECT_TRUE(le::gui::toolbar_button_shown(everywhere, InteractionMode::RULER, ""));
    EXPECT_TRUE(le::gui::toolbar_button_shown(everywhere, InteractionMode::EXTENSION, "acme_region"));
    EXPECT_TRUE(le::gui::toolbar_button_shown(edit_only, InteractionMode::EDIT, ""));
    EXPECT_FALSE(le::gui::toolbar_button_shown(edit_only, InteractionMode::EXTENSION, "acme_region"));
    EXPECT_TRUE(le::gui::toolbar_button_shown(any_extension_mode, InteractionMode::EXTENSION, "acme_other"));
    EXPECT_FALSE(le::gui::toolbar_button_shown(any_extension_mode, InteractionMode::SELECT, ""));
    // A named mode overrides `modes`.
    EXPECT_TRUE(le::gui::toolbar_button_shown(region_only, InteractionMode::EXTENSION, "acme_region"));
    EXPECT_FALSE(le::gui::toolbar_button_shown(region_only, InteractionMode::EXTENSION, "acme_other"));
    EXPECT_FALSE(le::gui::toolbar_button_shown(region_only, InteractionMode::SELECT, ""));

    const le::ext::GuiKeyBinding always{.key = ImGuiKey_H};
    const le::ext::GuiKeyBinding in_region{.key = ImGuiKey_H, .mode = "acme_region"};
    EXPECT_TRUE(le::gui::key_binding_live(always, ""));
    EXPECT_TRUE(le::gui::key_binding_live(always, "acme_region"));
    EXPECT_TRUE(le::gui::key_binding_live(in_region, "acme_region"));
    EXPECT_FALSE(le::gui::key_binding_live(in_region, ""));
    EXPECT_FALSE(le::gui::key_binding_live(in_region, "acme_other"));

    // Two modes may share a key; a key every mode has can't be shared.
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry acme("acme");
    acme.add_key_binding({.key = ImGuiKey_H, .mode = "acme_region", .action = [](le::ext::ExtGuiContext &) {}});
    acme.add_key_binding({.key = ImGuiKey_H, .mode = "acme_other", .action = [](le::ext::ExtGuiContext &) {}});
    acme.add_key_binding({.key = ImGuiKey_H, .action = [](le::ext::ExtGuiContext &) {}});                       // clashes with both
    acme.add_key_binding({.key = ImGuiKey_H, .mode = "acme_region", .action = [](le::ext::ExtGuiContext &) {}}); // clashes
    EXPECT_EQ(le::gui::extension_key_bindings().size(), 2u);
    le::gui::clear_extension_gui_registrations();
}

TEST(ExtensionGui, ModeInputCallsTheCurrentModesHandlers)
{
    register_core_modes();
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry("acme").add_mode(logging_mode("acme_region"));
    Session session;
    le::gui::GuiProvider provider(session.handle);
    le::gui::ExtensionModeInput input;
    mode_log().clear();
    const auto frame = [&](const std::string &mode, const le::gui::DesignViewInput &mouse)
    { return input.frame(provider, session.handle, mode, mouse, ten_dbu_per_pixel); };

    // A core mode: nothing is called and the core keeps the left button.
    EXPECT_FALSE(frame("", hover_at(1, 1)).takes_left_button);
    EXPECT_TRUE(mode_log().empty());

    // Entering calls on_enter, then this frame's hover; hovering in place calls nothing more.
    EXPECT_TRUE(frame("acme_region", hover_at(1, 2)).takes_left_button);
    frame("acme_region", hover_at(1, 2));
    // Press, drag (only when the mouse moves), release far away: a drag.
    frame("acme_region", {.hovered = true, .x_px = 3, .y_px = 4, .left_pressed = true, .left_down = true});
    frame("acme_region", {.hovered = true, .x_px = 3, .y_px = 4, .left_down = true});
    frame("acme_region", {.hovered = false, .x_px = 30, .y_px = 4, .left_down = true, .shift = true}); // off the view, still dragging
    frame("acme_region", {.hovered = true, .x_px = 20, .y_px = 4, .left_released = true});
    // A press and release within 4 px: a click, even in one frame.
    frame("acme_region", {.hovered = true, .x_px = 5, .y_px = 5, .left_pressed = true, .left_released = true});
    EXPECT_EQ(mode_log(), (std::vector<std::string>{
                              "enter",
                              "hover 10,20 from 10,20",
                              "press 30,40 from 30,40",
                              "drag 300,40 from 30,40 shift",
                              "release 200,40 from 30,40",
                              "press 50,50 from 50,50",
                              "release 50,50 from 50,50 click",
                          }));

    // Escape cancels a press and is consumed; so is a release lost to another window.
    mode_log().clear();
    frame("acme_region", {.hovered = true, .x_px = 5, .y_px = 5, .left_pressed = true, .left_down = true});
    const le::gui::ExtensionModeInput::Result escaped = frame("acme_region", {.hovered = true, .x_px = 6, .y_px = 5, .left_down = true, .escape_pressed = true});
    EXPECT_TRUE(escaped.escape_consumed);
    EXPECT_FALSE(frame("acme_region", {.hovered = true, .x_px = 6, .y_px = 5, .escape_pressed = true}).escape_consumed); // no press under way
    frame("acme_region", {.hovered = true, .x_px = 5, .y_px = 5, .left_pressed = true, .left_down = true});
    frame("acme_region", hover_at(5, 5)); // button up, no release seen
    EXPECT_EQ(mode_log(), (std::vector<std::string>{"press 50,50 from 50,50", "cancel", "press 50,50 from 50,50", "cancel"}));

    // Leaving mid-press cancels, then exits; a mode with no GUI still keeps the left button from the core.
    mode_log().clear();
    frame("acme_region", {.hovered = true, .x_px = 5, .y_px = 5, .left_pressed = true, .left_down = true});
    EXPECT_TRUE(frame("acme_other", {.hovered = true, .x_px = 5, .y_px = 5, .left_down = true}).takes_left_button);
    EXPECT_FALSE(frame("", hover_at(5, 5)).takes_left_button);
    EXPECT_EQ(mode_log(), (std::vector<std::string>{"press 50,50 from 50,50", "cancel", "exit"}));
    le::gui::clear_extension_gui_registrations();
}

// A mode's cursor over the design view: its GuiMode::cursor, else what its
// handlers set, until they reset it or the mode is left.
TEST(ExtensionGui, ModeCursorsFollowTheModeAndItsHandlers)
{
    register_core_modes();
    le::gui::clear_extension_gui_registrations();
    le::ext::GuiRegistry gui("acme");
    gui.add_mode({.name = "acme_region",
                  .on_hover = [](le::ext::ExtGuiContext &context, const le::ext::ModeEvent &event)
                  {
                      if (event.dbu.x > 100)
                          context.set_cursor(ImGuiMouseCursor_ResizeAll);
                      else
                          context.reset_cursor();
                  },
                  .cursor = ImGuiMouseCursor_Hand});
    gui.add_mode({.name = "acme_other"});
    Session session;
    le::gui::GuiProvider provider(session.handle);
    le::gui::ExtensionModeInput input;
    const auto cursor = [&](const std::string &mode, int32_t x)
    { return input.frame(provider, session.handle, mode, hover_at(x, 1), ten_dbu_per_pixel).cursor; };

    EXPECT_EQ(cursor("", 1), std::nullopt) << "a core mode's cursor is the core's";
    EXPECT_EQ(cursor("acme_region", 1), ImGuiMouseCursor_Hand);
    EXPECT_EQ(cursor("acme_region", 20), ImGuiMouseCursor_ResizeAll) << "set by on_hover";
    EXPECT_EQ(cursor("acme_region", 20), ImGuiMouseCursor_ResizeAll) << "kept while the mouse is still";
    EXPECT_EQ(cursor("acme_region", 2), ImGuiMouseCursor_Hand) << "reset by on_hover";
    cursor("acme_region", 20);
    EXPECT_EQ(cursor("acme_other", 20), ImGuiMouseCursor_Arrow) << "another mode starts from its own";
    le::gui::clear_extension_gui_registrations();
}

TEST(ExtensionGui, FontsLoadIntoTheAtlasAndAreFoundByName)
{
    le::gui::clear_extension_gui_registrations();
    const std::string font = std::string(LE_FONT_DIR) + "/Quicksand-Medium.ttf";
    le::ext::GuiRegistry acme("acme");
    acme.add_font("heading", font, 24.0f);
    acme.add_font("missing", "no/such/font.ttf", 12.0f);

    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImFontConfig base_config;
    base_config.SizePixels = 13.0f;
    ImFont *base = io.Fonts->AddFontDefault(&base_config);
    const int fonts_before = io.Fonts->Fonts.Size;
    le::gui::add_extension_fonts(io.Fonts);
    EXPECT_EQ(io.Fonts->Fonts.Size, fonts_before + 1) << "a missing font file is skipped";
    unsigned char *pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    Session session;
    le::gui::GuiProvider provider(session.handle);
    le::ext::ExtGuiContext ctx(provider, session.handle, "acme");
    io.DisplaySize = ImVec2(100, 100);
    ImGui::NewFrame();
    EXPECT_NE(ctx.font("heading"), base);
    EXPECT_EQ(ctx.font("missing"), ImGui::GetFont()) << "falls back to the current font";
    ImGui::Render();
    ImGui::DestroyContext();
    le::gui::clear_extension_gui_registrations();
}

// Every icon has geometry inside its viewBox, so it draws within its square.
TEST(Icons, EveryIconHasGeometryInsideItsViewBox)
{
    for (int i = 0; i < le::kIconCount; ++i)
    {
        const le::icon_data::IconEntry &entry = le::icon_data::entry(static_cast<le::Icon>(i));
        SCOPED_TRACE(std::string(entry.name));
        ASSERT_GT(entry.polyline_count, 0);
        for (uint16_t p = 0; p < entry.polyline_count; ++p)
        {
            const le::icon_data::Polyline &polyline = le::icon_data::kPolylines[entry.first_polyline + p];
            EXPECT_GE(polyline.point_count, polyline.filled ? 3 : 2);
            for (uint16_t k = 0; k < polyline.point_count; ++k)
            {
                const le::icon_data::Point &point = le::icon_data::kPoints[polyline.first_point + k];
                EXPECT_TRUE(point.x >= 0.0f && point.x <= le::icon_data::kViewBoxSize && point.y >= 0.0f && point.y <= le::icon_data::kViewBoxSize);
            }
        }
    }
}

// le::ext::icon takes a square item of the requested size (the font size by
// default) and draws the icon's faint parts at a fraction of the text alpha.
TEST(Icons, AnExtensionsIconSetDrawsLikeTheBuiltInOne)
{
    // One stroked square in a 16-unit viewBox, as a GUI_ICONS header would hold it.
    static constexpr le::icon_data::Point kPoints[] = {{2, 2}, {14, 2}, {14, 14}, {2, 14}};
    static constexpr le::icon_data::Polyline kPolylines[] = {{0, 4, true, false, 1.0f}};
    static constexpr le::icon_data::IconEntry kEntries[] = {{"square", 0, 1, 1.0f}};
    static constexpr le::ext::IconSet kSet{kPoints, kPolylines, kEntries, 16.0f};
    const le::ext::IconRef square(kSet, 0);
    EXPECT_EQ(square.entry().name, "square");
    EXPECT_EQ(le::ext::IconRef(kSet, 5).entry().polyline_count, 0); // out of range: draws nothing
    EXPECT_EQ(le::ext::IconRef(le::Icon::Move), le::Icon::Move);
    EXPECT_NE(square, le::ext::IconRef(le::Icon::Select));

    ImGui::CreateContext();
    ImGui::GetIO().DisplaySize = ImVec2(200, 200);
    ImGui::GetIO().IniFilename = nullptr;
    unsigned char *pixels = nullptr;
    int width = 0, height = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    ImGui::NewFrame();
    ImGui::Begin("icons");
    ImDrawList *draw_list = ImGui::GetWindowDrawList();
    draw_list->VtxBuffer.clear();
    // Scaled from its 16-unit viewBox into 32 px: the square spans 4..28,
    // widened by its 2 px stroke and anti-aliasing fringe. (Read as a 32-unit
    // viewBox it would span 2..14.)
    le::gui::draw_icon(draw_list, square, ImVec2(0, 0), 32.0f, IM_COL32(255, 255, 255, 255));
    ASSERT_GT(draw_list->VtxBuffer.Size, 0);
    float min_x = 1e9f, max_x = -1e9f;
    for (const ImDrawVert &vertex : draw_list->VtxBuffer)
    {
        min_x = std::min(min_x, vertex.pos.x);
        max_x = std::max(max_x, vertex.pos.x);
    }
    EXPECT_NEAR(min_x, 4.0f, 2.5f);
    EXPECT_NEAR(max_x, 28.0f, 2.5f);
    ImGui::End();
    ImGui::Render();
    ImGui::DestroyContext();
}

TEST(Icons, ExtIconIsAnItemThatDrawsTheIcon)
{
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(200, 200);
    unsigned char *pixels = nullptr;
    int width = 0, height = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    ImGui::NewFrame();
    ImGui::Begin("icons");
    ImDrawList *draw_list = ImGui::GetWindowDrawList();

    const int vertices_before = draw_list->VtxBuffer.Size;
    le::ext::icon(le::Icon::ZoomFit, 24.0f);
    EXPECT_EQ(ImGui::GetItemRectSize().x, 24.0f);
    EXPECT_EQ(ImGui::GetItemRectSize().y, 24.0f);
    EXPECT_GT(draw_list->VtxBuffer.Size, vertices_before);

    le::ext::icon(le::Icon::Move);
    EXPECT_EQ(ImGui::GetItemRectSize().x, ImGui::GetFontSize());

    // ZoomFit's frame is opaque and its inner square faint.
    draw_list->VtxBuffer.clear();
    le::gui::draw_icon(draw_list, le::Icon::ZoomFit, ImVec2(0, 0), 32.0f, IM_COL32(255, 255, 255, 200));
    ImU32 max_alpha = 0, min_alpha = 255;
    for (const ImDrawVert &vertex : draw_list->VtxBuffer)
    {
        const ImU32 alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xFF;
        if (alpha == 0)
            continue; // anti-aliasing fringe
        max_alpha = std::max(max_alpha, alpha);
        min_alpha = std::min(min_alpha, alpha);
    }
    EXPECT_EQ(max_alpha, 200u);
    EXPECT_EQ(min_alpha, 80u);

    ImGui::End();
    ImGui::Render();
    ImGui::DestroyContext();
}

namespace
{
    using le::gui::design_shown_in_browser;
    using le::gui::ViewKinds;
    constexpr ViewKinds kNoKinds{.layout = false, .schematic = false, .abstract = false};
    constexpr ViewKinds kOnlyLayout{.layout = true, .schematic = false, .abstract = false};
    constexpr ViewKinds kOnlySchematic{.layout = false, .schematic = true, .abstract = false};
    constexpr ViewKinds kOnlyAbstract{.layout = false, .schematic = false, .abstract = true};
}

TEST(LibraryBrowser, ListsDesignsWithAViewOfACheckedKind)
{
    const le::gui::GuiProvider::DesignEntry layout{.id = {}, .name = "chip", .has_layout = true};
    const le::gui::GuiProvider::DesignEntry schematic{.id = {}, .name = "fifo", .has_schematic = true};
    const le::gui::GuiProvider::DesignEntry abstract{.id = {}, .name = "INV_X1", .has_abstract = true};
    const le::gui::GuiProvider::DesignEntry both{.id = {}, .name = "core", .has_layout = true, .has_schematic = true};
    const le::gui::GuiProvider::DesignEntry none{.id = {}, .name = "empty"};

    for (const auto *design : {&layout, &schematic, &abstract, &both})
    {
        EXPECT_TRUE(design_shown_in_browser(*design, "", ViewKinds{})) << design->name;
        EXPECT_FALSE(design_shown_in_browser(*design, "", kNoKinds)) << design->name;
        EXPECT_EQ(design_shown_in_browser(*design, "", kOnlyLayout), design->has_layout) << design->name;
        EXPECT_EQ(design_shown_in_browser(*design, "", kOnlySchematic), design->has_schematic) << design->name;
        EXPECT_EQ(design_shown_in_browser(*design, "", kOnlyAbstract), design->has_abstract) << design->name;
    }
    EXPECT_FALSE(design_shown_in_browser(none, "", ViewKinds{}));
}

TEST(LibraryBrowser, TheFilterMatchesNamesAndCheckedKinds)
{
    const le::gui::GuiProvider::DesignEntry design{.id = {}, .name = "fifo", .has_layout = true, .has_schematic = true};

    EXPECT_TRUE(design_shown_in_browser(design, "FIF", ViewKinds{}));
    EXPECT_FALSE(design_shown_in_browser(design, "inv", ViewKinds{}));
    EXPECT_FALSE(design_shown_in_browser(design, "fifo", kOnlyAbstract));
    EXPECT_TRUE(design_shown_in_browser(design, "layout", ViewKinds{}));
    EXPECT_TRUE(design_shown_in_browser(design, "schem", ViewKinds{}));
    EXPECT_FALSE(design_shown_in_browser(design, "abstract", ViewKinds{})) << "it has none";
    EXPECT_FALSE(design_shown_in_browser(design, "layout", kOnlySchematic)) << "not a checked kind";
    EXPECT_TRUE(design_shown_in_browser(design, "layout", kOnlyLayout));
}

namespace
{
    // The Browser at the screen's corner, over a library named as a kind of
    // view, with a design that has an Abstract and a Layout.
    struct BrowserTest : ::testing::Test
    {
        HeadlessImGui imgui;
        Session session;
        le::gui::GuiProvider provider{session.handle};
        le::gui::LibraryBrowser browser;
        float width = 400;

        BrowserTest()
        {
            le::WriteView view = session.session.write();
            const auto library = view.create_library(le::LibraryData{.name = "Layout"});
            const auto design = view.create_design(le::DesignData{.library = *library, .name = "chip"});
            EXPECT_TRUE(design.has_value());
            EXPECT_TRUE(view.create_abstract(le::AbstractData{.design = *design}).has_value());
            EXPECT_TRUE(view.create_layout(le::LayoutData{.design = *design}).has_value());
        }

        // A frame's text, one item on a line.
        std::string draw()
        {
            std::string text;
            imgui.frame([&]
                        {
                ImGui::SetNextWindowPos({0, 0});
                ImGui::SetNextWindowSize({width, 500});
                ImGui::Begin("Browser", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
                ImGui::LogToBuffer(0); // opens no tree node itself
                browser.draw(provider);
                text = ImGui::GetCurrentContext()->LogBuffer.c_str();
                ImGui::LogFinish();
                ImGui::End(); });
            return text;
        }
        void click(float x, float y)
        {
            ImGuiIO &io = ImGui::GetIO();
            io.AddMousePosEvent(x, y);
            draw();
            io.AddMouseButtonEvent(0, true);
            draw();
            io.AddMouseButtonEvent(0, false);
            draw();
        }
        // The box of the checkbox after those named `before`.
        void click_box(const std::vector<const char *> &before)
        {
            const ImGuiStyle &style = ImGui::GetStyle();
            const float box = ImGui::GetFontSize() + 2 * style.FramePadding.y;
            float x = style.WindowPadding.x + box / 2;
            for (const char *label : before)
                x += box + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x + style.ItemSpacing.x;
            click(x, style.WindowPadding.y + box / 2);
        }
        static bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }
    };
}

TEST_F(BrowserTest, UncheckingAKindHidesItsViews)
{
    draw();
    std::string text = draw();
    EXPECT_TRUE(has(text, "[x] Layout")) << text;
    EXPECT_TRUE(has(text, "[x] Schematic")) << text;
    EXPECT_TRUE(has(text, "[x] Abstract")) << text;
    EXPECT_FALSE(has(text, "chip")) << "libraries start closed\n" << text;

    // Open the library, then the design.
    const ImGuiStyle &style = ImGui::GetStyle();
    const float line = ImGui::GetFontSize() + style.ItemSpacing.y;
    const float tree = style.WindowPadding.y + 2 * (ImGui::GetFontSize() + 2 * style.FramePadding.y + style.ItemSpacing.y);
    click(60, tree + line / 2);
    text = draw();
    ASSERT_TRUE(has(text, "chip")) << text;
    EXPECT_TRUE(has(text, "[x] Layout")) << "the library of that name is another item\n" << text;
    click(80, tree + line * 1.5f);
    const std::string open = draw();
    const auto views = [](const std::string &all)
    { return all.find("chip") == std::string::npos ? std::string("no design") : all.substr(all.find("chip")); };
    ASSERT_TRUE(has(views(open), "Layout")) << open;
    ASSERT_TRUE(has(views(open), "Abstract")) << open;
    EXPECT_FALSE(has(views(open), "Schematic")) << open;

    click_box({});
    text = draw();
    EXPECT_TRUE(has(text, "[ ] Layout")) << text;
    EXPECT_FALSE(has(views(text), "Layout")) << text;
    EXPECT_TRUE(has(views(text), "Abstract")) << text;

    click_box({"Layout", "Schematic"});
    text = draw();
    EXPECT_TRUE(has(text, "[ ] Abstract")) << text;
    EXPECT_EQ(views(text), "no design") << text;

    click_box({});
    click_box({"Layout", "Schematic"});
    EXPECT_EQ(draw(), open);
}

TEST_F(BrowserTest, ANarrowWindowPutsTheCheckboxesOnMoreLines)
{
    draw();
    const auto height = [&]
    {
        draw();
        return ImGui::FindWindowByName("Browser")->ContentSize.y;
    };
    const float wide = height();
    width = 100;
    draw();
    const float box_line = ImGui::GetFontSize() + 2 * ImGui::GetStyle().FramePadding.y + ImGui::GetStyle().ItemSpacing.y;
    EXPECT_FLOAT_EQ(height(), wide + 2 * box_line);
}

// A layer or purpose name, put into a queued Tcl command, stays one word
// whatever it holds.
TEST(TclQuote, KeepsAnyNameOneWord)
{
    EXPECT_EQ(le::gui::tcl_quote("M1"), "\"M1\"");
    EXPECT_EQ(le::gui::tcl_quote("a}b{c"), "\"a}b{c\"");
    EXPECT_EQ(le::gui::tcl_quote("x [y] $z \"q\" \\"), "\"x \\[y\\] \\$z \\\"q\\\" \\\\\"");
}

namespace
{
    // WCAG 2 contrast ratio between two opaque sRGB colors.
    double contrast(ImVec4 a, ImVec4 b)
    {
        const auto luminance = [](ImVec4 c)
        {
            const auto channel = [](float v)
            { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
            return 0.2126 * channel(c.x) + 0.7152 * channel(c.y) + 0.0722 * channel(c.z);
        };
        const double la = luminance(a);
        const double lb = luminance(b);
        return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
    }

    // `c` drawn with its alpha over the opaque `under`.
    ImVec4 over(ImVec4 c, ImVec4 under)
    {
        return {under.x + (c.x - under.x) * c.w, under.y + (c.y - under.y) * c.w, under.z + (c.z - under.z) * c.w, 1.0f};
    }
}

// Every theme keeps the near-white text readable: AAA (7:1) on the panel
// backgrounds and input frames, AA (4.5:1) on buttons.
TEST(Theme, EveryThemeKeepsTheTextReadable)
{
    HeadlessImGui imgui;
    for (const le::Theme &theme : le::kThemes)
    {
        SCOPED_TRACE(std::string(theme.name));
        ImGuiStyle style;
        le::gui::apply_theme_colors(style, theme);
        const ImVec4 text = style.Colors[ImGuiCol_Text];
        const ImVec4 window = style.Colors[ImGuiCol_WindowBg];
        EXPECT_EQ(window.x, theme.background.r);
        for (ImGuiCol background : {ImGuiCol_WindowBg, ImGuiCol_ChildBg, ImGuiCol_MenuBarBg, ImGuiCol_FrameBg})
            EXPECT_GE(contrast(text, over(style.Colors[background], window)), 7.0) << ImGui::GetStyleColorName(background);
        EXPECT_GE(contrast(text, over(style.Colors[ImGuiCol_PopupBg], window)), 7.0);
        for (ImGuiCol button : {ImGuiCol_Button, ImGuiCol_ButtonHovered})
            EXPECT_GE(contrast(text, over(style.Colors[button], window)), 4.5) << ImGui::GetStyleColorName(button);
    }
}

TEST(Theme, NamesAreUniqueAndTheDefaultIsGray)
{
    EXPECT_EQ(le::kThemes[0].name, "gray");
    for (size_t i = 0; i < le::kThemes.size(); ++i)
        EXPECT_EQ(le::find_theme(le::kThemes[i].name), i);
    EXPECT_FALSE(le::find_theme("orange"));
}

// The Settings panel shows the handle's theme and changes it through a
// queued set_theme, so the change lands in the command history.
TEST(Theme, TheSettingsPanelReadsAndQueuesTheTheme)
{
    Session session;
    le::gui::GuiProvider provider{session.handle};
    HeadlessImGui imgui;
    ASSERT_TRUE(session.session.write().set_theme("red"));
    provider.refresh();
    EXPECT_EQ(provider.state().settings.theme, *le::find_theme("red"));
    imgui.frame([&] {
        ImGui::Begin("Settings");
        le::gui::draw_settings_panel(provider);
        ImGui::End();
    });
    provider.set_theme(*le::find_theme("teal"));
    EXPECT_EQ(session.queued(), "set_theme teal");
}

TEST(SchematicSettings, WhatKeepsARegistersBitsApartIsReadAndQueued)
{
    Session session;
    le::gui::GuiProvider provider{session.handle};
    const le::schematic::RegisterSplit split{.clock = true, .reset = true};
    session.session.write().set_schematic_register_split(split);
    provider.refresh();
    EXPECT_EQ(provider.state().settings.schematic_register_split, split);
    provider.set_schematic_register_split({.clock = true, .set = true});
    EXPECT_EQ(session.queued(), "set_schematic_register_split {clock set}");
}

namespace
{
    le::ReportTableData checks_table()
    {
        return le::ReportTableData{.name = "checks",
                                   .source = "test",
                                   .columns = {{.name = "pin", .type = le::ReportColumnType::STRING, .units = ""},
                                               {.name = "slack", .type = le::ReportColumnType::REAL, .units = "ns"}},
                                   .rows = {{.status = "fail", .cells = {"b", "10"}},
                                            {.status = "pass", .cells = {"a", "9"}},
                                            {.status = "fail", .cells = {"c", "-1.5"}},
                                            {.status = "review", .cells = {"d", "n/a"}}}};
    }
}

TEST(ReportsPanel, CountsEachStatusInFirstSeenOrder)
{
    const auto counts = le::gui::report_status_counts(checks_table());
    ASSERT_EQ(counts.size(), 3u);
    EXPECT_EQ(counts[0].status, "fail");
    EXPECT_EQ(counts[0].count, 2u);
    EXPECT_EQ(counts[1].status, "pass");
    EXPECT_EQ(counts[1].count, 1u);
    EXPECT_EQ(counts[2].status, "review");
    EXPECT_EQ(counts[2].count, 1u);
}

TEST(ReportsPanel, ViewRowsFilterAndSort)
{
    using le::gui::report_view_rows;
    const le::ReportTableData table = checks_table();
    EXPECT_EQ(report_view_rows(table, "", -2, true), (std::vector<uint32_t>{0, 1, 2, 3}));
    EXPECT_EQ(report_view_rows(table, "fail", -2, true), (std::vector<uint32_t>{0, 2}));
    // REAL compares as numbers ("10" after "9"), text after every number.
    EXPECT_EQ(report_view_rows(table, "", 1, true), (std::vector<uint32_t>{2, 1, 0, 3}));
    EXPECT_EQ(report_view_rows(table, "", 1, false), (std::vector<uint32_t>{3, 0, 1, 2}));
    EXPECT_EQ(report_view_rows(table, "", 0, true), (std::vector<uint32_t>{1, 0, 2, 3}));
    // By status; ties keep table order.
    EXPECT_EQ(report_view_rows(table, "", -1, true), (std::vector<uint32_t>{0, 2, 1, 3}));
}

TEST(ReportsPanel, DrawsEveryTableHeadless)
{
    HeadlessImGui imgui;
    Session session;
    ASSERT_TRUE(session.session.write().create_report_table(checks_table()).has_value());
    le::gui::GuiProvider provider(session.handle);
    le::gui::ReportsPanel panel;
    for (int i = 0; i < 2; ++i)
        imgui.frame([&] {
            ImGui::Begin("Reports");
            panel.draw(provider);
            ImGui::End();
        });
    ASSERT_EQ(provider.report_tables().size(), 1u);
    EXPECT_EQ(provider.report_tables()[0].content->rows.size(), 4u);

    // A replaced table is a new entry, with the new rows.
    ASSERT_TRUE(session.session.write().replace_report_table(le::ReportTableData{.name = "checks"}).has_value());
    imgui.frame([&] {
        ImGui::Begin("Reports");
        panel.draw(provider);
        ImGui::End();
    });
    ASSERT_EQ(provider.report_tables().size(), 1u);
    EXPECT_TRUE(provider.report_tables()[0].content->rows.empty());
}

// ExtGuiContext::other reaches another extension's state on the same session.
TEST(ExtGuiContext, OtherReachesAnotherExtensionsState)
{
    static const bool registered = []
    {
        le::ext::registry().add(le::ext::ExtensionInfo{.name = "gui_other_a", .version = "1"});
        le::ext::registry().add(le::ext::ExtensionInfo{.name = "gui_other_b", .version = "1"});
        return true;
    }();
    (void)registered;
    struct Note
    {
        int value = 0;
    };
    Session session;
    le::gui::GuiProvider provider(session.handle);
    le::ext::ExtensionContext(session.handle, "gui_other_a").data<Note>().value = 7;
    le::ext::ExtGuiContext b(provider, session.handle, "gui_other_b");
    auto a = b.other("gui_other_a");
    ASSERT_TRUE(a.has_value()) << a.error();
    EXPECT_EQ(a->data<Note>().value, 7);
    EXPECT_EQ(b.data<Note>().value, 0);
    EXPECT_FALSE(b.other("no_such_ext").has_value());
}
