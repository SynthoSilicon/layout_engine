#include "window_driver.hpp"

#include "../../test_support/scratch_dir.hpp"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using le::gui::CloseChoice;
using le::gui::test::kMenu;
using le::gui::test::WindowDriver;

namespace
{
    // A cell of 10 by 10 um with one pin shape, from 2 to 8 um.
    void open_cell(WindowDriver &gui)
    {
        gui.tcl("read_lef " API_TEST_FIXTURES_DIR "/testcell.lef -library cells");
        gui.tcl("open_design TESTCELL");
    }

    // A clock tree of three buffers and its two registers, on a net each.
    void show_clock_fork(WindowDriver &gui)
    {
        const std::string path = le::test::scratch_path("clock_fork.v");
        std::ofstream(path) << "module clock_fork(input ck, d);\n"
                               "  wire n, a, b;\n"
                               "  BUF b0(.A(ck), .Z(n));\n"
                               "  BUF b1(.A(n), .Z(a));\n"
                               "  BUF b2(.A(n), .Z(b));\n"
                               "  DFF q_reg_0_(.D(d), .CK(a));\n"
                               "  DFF q_reg_1_(.D(d), .CK(b));\n"
                               "endmodule\n";
        gui.tcl("read_lef " TCL_TEST_FIXTURES_DIR "/clock_tree.lef -library cells");
        gui.tcl("read_verilog -netlist -library work " + path);
        gui.tcl("current_schematic [get_schematics -of [get_designs clock_fork]]");
        gui.tcl("schematic_show -all");
    }

    // Moves the view without drawing it.
    void look_at(WindowDriver &gui, double x0_um, double y0_um, double x1_um, double y1_um)
    {
        le::WriteView view(gui.session().handle());
        const le::Units units = view.units().value();
        view.fit_rect({.ll = units.to_dbu(le::PointUm{x0_um, y0_um}), .ur = units.to_dbu(le::PointUm{x1_um, y1_um})});
    }

    void fit(WindowDriver &gui)
    {
        le::WriteView(gui.session().handle()).fit_view(10);
        gui.settle();
    }

    size_t symbols(WindowDriver &gui) { return gui.window().provider().schematic_view().scene->levels.front().symbols.size(); }

    // Opens the schematic's menu beside the objects, and chooses from it.
    void choose_beside_objects(WindowDriver &gui, const std::string &item)
    {
        const auto canvas = gui.widget("Schematic", "schematic");
        ASSERT_TRUE(canvas);
        gui.click_at({canvas->rect.Min.x + 6, canvas->rect.Min.y + 6}, ImGuiMouseButton_Right);
        gui.click(kMenu, item);
    }
}

TEST(Window, TheSettingsRegisterBoxesSetWhatKeepsBitsApart)
{
    WindowDriver gui;
    gui.show_panel("Settings");
    EXPECT_FALSE(gui.is_checked("Settings", "Clock net"));

    gui.click("Settings", "Clock net");
    EXPECT_TRUE(gui.is_checked("Settings", "Clock net"));
    EXPECT_EQ(gui.tcl("get_schematic_register_split"), "clock");
    gui.click("Settings", "Reset net");
    gui.click("Settings", "Set net");
    EXPECT_EQ(gui.tcl("get_schematic_register_split"), "clock set reset");
    gui.click("Settings", "Clock net");
    EXPECT_FALSE(gui.is_checked("Settings", "Clock net"));
    EXPECT_EQ(gui.tcl("get_schematic_register_split"), "set reset");

    // And the boxes follow the command.
    gui.tcl("set_schematic_register_split clock");
    EXPECT_TRUE(gui.is_checked("Settings", "Clock net"));
    EXPECT_FALSE(gui.is_checked("Settings", "Set net"));
    EXPECT_FALSE(gui.is_checked("Settings", "Reset net"));
}

TEST(Window, TheSchematicMenuCollapsesBufferTreesAndExpandsThem)
{
    WindowDriver gui;
    show_clock_fork(gui);
    ASSERT_EQ(symbols(gui), 7u); // two ports, three buffers, two registers

    // Which cells are buffers isn't known yet.
    const auto canvas = gui.widget("Schematic", "schematic");
    ASSERT_TRUE(canvas);
    gui.click_at({canvas->rect.Min.x + 6, canvas->rect.Min.y + 6}, ImGuiMouseButton_Right);
    const auto unknown = gui.widget(kMenu, "Collapse buffer trees");
    ASSERT_TRUE(unknown);
    EXPECT_TRUE(unknown->disabled);
    gui.press(ImGuiKey_Escape);
    gui.click_at({canvas->rect.Max.x - 6, canvas->rect.Max.y - 6}); // closes the menu

    gui.tcl("read_liberty -symbols " TCL_TEST_FIXTURES_DIR "/clock_tree.lib");
    choose_beside_objects(gui, "Collapse buffer trees");
    EXPECT_EQ(symbols(gui), 4u); // the ports, the tree, and the registers it drives
    choose_beside_objects(gui, "Expand all");
    EXPECT_EQ(symbols(gui), 7u);
}

TEST(Window, TheRegisterBoxesDecideWhatTheSchematicMenuCollapses)
{
    WindowDriver gui;
    show_clock_fork(gui);
    gui.tcl("read_liberty -symbols " TCL_TEST_FIXTURES_DIR "/clock_tree.lib");
    gui.show_panel("Settings");
    gui.click("Settings", "Clock net");
    choose_beside_objects(gui, "Collapse registers");
    EXPECT_EQ(symbols(gui), 7u); // their clocks are on two nets
    gui.click("Settings", "Clock net");
    choose_beside_objects(gui, "Collapse registers");
    EXPECT_EQ(symbols(gui), 6u);
}

TEST(Window, ClicksAndDragsInTheLayoutViewSelect)
{
    WindowDriver gui;
    open_cell(gui);
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
    gui.click_at(gui.on_design(5, 5));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
    gui.click_at(gui.on_design(9.5, 9.5));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
    gui.drag(gui.on_design(1, 1), gui.on_design(9, 9));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
    gui.press(ImGuiKey_D, ImGuiMod_Ctrl);
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
}

TEST(Window, AClickWhileTheViewRendersCountsOnceItHas)
{
    WindowDriver gui;
    open_cell(gui);
    gui.during_render([&]
                      {
                          gui.click_at(gui.on_design(5, 5));
                          EXPECT_TRUE(le::ReadView(gui.session().handle()).selection().empty());
                      });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
    // Several, in order.
    gui.during_render([&]
                      {
                          gui.click_at(gui.on_design(5, 5));
                          gui.click_at(gui.on_design(9.5, 9.5));
                      });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
}

TEST(Window, ADragCountsWhicheverPartOfItTheViewRendersIn)
{
    WindowDriver gui;
    open_cell(gui);
    const ImVec2 from = gui.on_design(1, 1);
    const ImVec2 to = gui.on_design(9, 9);
    const auto button = [&](ImVec2 at, bool down)
    {
        gui.move_to(at);
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down);
        gui.settle();
    };
    gui.during_render([&] { gui.drag(from, to); });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");

    gui.tcl("deselect_all");
    gui.during_render([&] { button(from, true); });
    button(to, false);
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");

    gui.tcl("deselect_all");
    button(from, true);
    gui.during_render([&] { button(to, false); });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");

    // Escape gives one up, however long the render.
    gui.tcl("deselect_all");
    gui.during_render([&]
                      {
                          button(from, true);
                          gui.press(ImGuiKey_Escape);
                          button(to, false);
                      });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
}

TEST(Window, AClickWhileTheViewRendersIsOnWhatThePictureShowed)
{
    WindowDriver gui;
    open_cell(gui);
    const ImVec2 pin = gui.on_design(5, 5);
    const ImVec2 empty = gui.on_design(1, 1);
    for (const char *flip : {"none", "horizontal", "vertical"})
    {
        SCOPED_TRACE(flip);
        gui.tcl("deselect_all");
        gui.during_render([&]
                          {
                              look_at(gui, 0, 0, 1, 1); // the next picture has no pin
                              gui.click_at(pin);
                          });
        EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
        gui.tcl(std::string("set_view_flip ") + flip);
        fit(gui);
        gui.tcl("deselect_all");
        gui.during_render([&]
                          {
                              look_at(gui, 4, 4, 5, 5); // nothing but the pin
                              gui.click_at(empty);
                          });
        EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
        fit(gui);
    }
}

TEST(Window, AClickStaysOneWhenTheViewZoomsInBeforeItsRelease)
{
    WindowDriver gui;
    open_cell(gui);
    gui.click("Layout", "mode_ruler");
    const ImVec2 at = gui.on_design(5, 5);
    const auto press = [&](bool down) { ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, down); };
    for (const bool released_during : {true, false})
    {
        gui.move_to(at);
        gui.during_render([&]
                          {
                              look_at(gui, 4.9, 4.9, 5.1, 5.1);
                              press(true);
                              gui.settle();
                              gui.move_to({at.x + 2, at.y});
                              if (released_during)
                                  press(false);
                              gui.settle();
                          });
        press(false);
        gui.settle();
        // A drag would have added no point.
        EXPECT_FALSE(le::ReadView(gui.session().handle()).rulers().empty());
        const le::Point point = le::ReadView(gui.session().handle()).rulers().back().points.front();
        EXPECT_NEAR(static_cast<double>(point.x), 5000.0, 100.0);
        gui.tcl("clear_rulers");
        fit(gui);
    }
}

TEST(Window, ShiftIsAsItWasWhenTheClickWasMade)
{
    WindowDriver gui;
    open_cell(gui);
    gui.click_at(gui.on_design(5, 5));
    gui.during_render([&]
                      {
                          ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
                          gui.click_at(gui.on_design(9.5, 9.5)); // adds nothing
                          ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
                          gui.settle();
                      });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
    EXPECT_FALSE(le::ReadView(gui.session().handle()).key_held(le::Key::SHIFT));
    gui.click_at(gui.on_design(9.5, 9.5));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");
}

// The button's command waits for the click before it; a click after the
// button, which may be meant for what the command does, is not kept.
TEST(Window, ClicksAndButtonsWhileTheViewRendersKeepTheirOrder)
{
    WindowDriver gui;
    open_cell(gui);
    gui.during_render([&]
                      {
                          gui.click_at(gui.on_design(5, 5));
                          gui.click("Layout", "mode_ruler");
                          gui.click_at(gui.on_design(9.5, 9.5));
                      });
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
    EXPECT_EQ(gui.window().provider().state().mode, le::InteractionMode::RULER);
    EXPECT_TRUE(le::ReadView(gui.session().handle()).rulers().empty());
}

TEST(Window, AClickIsDroppedWhenTheModeOrTheDesignIsAnotherByThen)
{
    WindowDriver gui;
    open_cell(gui);
    gui.during_render([&]
                      {
                          gui.click_at(gui.on_design(5, 5));
                          le::WriteView(gui.session().handle()).set_mode(le::InteractionMode::RULER);
                      });
    EXPECT_TRUE(le::ReadView(gui.session().handle()).rulers().empty());
    gui.tcl("set_mode select");
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0");

    gui.tcl("create_design -name OTHER -library [get_libraries cells]");
    gui.tcl("create_layout -design [get_designs OTHER]");
    gui.tcl("set_mode ruler");
    gui.during_render([&]
                      {
                          gui.click_at(gui.on_design(5, 5));
                          le::WriteView view(gui.session().handle());
                          for (const le::DesignId design : view.root().get_design_ids())
                              if (view.root().get_design(design)->name == "OTHER")
                              {
                                  EXPECT_TRUE(view.open_layout(design));
                              }
                      });
    EXPECT_TRUE(le::ReadView(gui.session().handle()).rulers().empty());
}

TEST(Window, DeleteAndUndoFromTheEditToolbar)
{
    WindowDriver gui;
    open_cell(gui);
    gui.click("Layout", "mode_edit");
    gui.click_at(gui.on_design(5, 5));
    gui.click("Layout", "Delete");
    gui.click_at(gui.on_design(5, 5));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "0"); // nothing there any more
    gui.click("Layout", "Undo");
    gui.click_at(gui.on_design(5, 5));
    EXPECT_EQ(gui.tcl("llength [get_selection]"), "1");
}

TEST(Window, TheWindowMenuOpensAndClosesAPanel)
{
    WindowDriver gui;
    EXPECT_TRUE(gui.widgets("Reports").empty());
    gui.choose({"Window", "Reports"});
    EXPECT_FALSE(gui.widgets("Reports").empty());
    gui.choose({"Window", "Reports"});
    EXPECT_TRUE(gui.widgets("Reports").empty());
}

TEST(Window, ClosingWithUnsavedWorkAsksFirst)
{
    WindowDriver gui;
    open_cell(gui);
    gui.choose({"File", "Exit"});
    EXPECT_EQ(gui.window().close_choice(), CloseChoice::NONE);
    gui.click("Exit Layout Engine", "Cancel");
    EXPECT_TRUE(gui.widgets("Exit Layout Engine").empty());
    EXPECT_EQ(gui.window().close_choice(), CloseChoice::NONE);

    gui.window().ask_to_close();
    gui.settle();
    gui.click("Close Layout Engine", "Close window");
    EXPECT_EQ(gui.window().close_choice(), CloseChoice::CLOSE_WINDOW);
}

// A click that can't reach its widget must not pass unnoticed.
TEST(WindowDriver, AClickThatReachesNothingIsAFailure)
{
    static WindowDriver *gui;
    WindowDriver driver;
    gui = &driver;
    gui->show_panel("Settings");
    EXPECT_NONFATAL_FAILURE(gui->click("Settings", "No such box"), "Settings has 0 of [No such box]");
    EXPECT_NONFATAL_FAILURE(gui->click("Settings", "use_mfg_grid"), "is disabled"); // no technology yet
    gui->click("Settings", "Clock net"); // scrolls there
    gui->click("Settings", "Clock net");
    gui->window().ask_to_close();
    gui->settle();
    EXPECT_NONFATAL_FAILURE(gui->click("Settings", "Clock net"), "the mouse isn't on [Clock net]"); // the dialog takes the mouse
    EXPECT_EQ(gui->tcl("get_schematic_register_split"), "");
}
