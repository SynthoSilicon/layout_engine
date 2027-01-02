#include "components/schematic_panel.hpp"

#include "gui_provider.hpp"

#include <gtest/gtest.h>
#include <imgui.h>

#include "../../test_support/scratch_dir.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <variant>
#include <vector>

using namespace le;
using namespace le::schematic;
using le::gui::GuiProvider;
using le::gui::SchematicPanel;

namespace
{
    // The clock tree of the Tcl tests: `top` with a buffer b, a clock gate g,
    // registers r0 to r2 and a block u.
    struct SchematicWindow : ::testing::Test
    {
        Session session;
        LeHandle *handle = session.handle();
        SchematicId top;
        DesignId top_design;

        SchematicWindow()
        {
            WriteView view = session.write();
            EXPECT_TRUE(view.read_lef(SCHEMATIC_FIXTURES_DIR "/clock_tree.lef", "cells").has_value());
            const std::vector<std::string> files{SCHEMATIC_FIXTURES_DIR "/clock_tree.v"};
            EXPECT_TRUE(view.read_verilog(files, true, "work").has_value());
            top_design = design(view.root(), "top");
            top = view.root().get_design_schematic(top_design);
        }

        static DesignId design(const Root &root, const std::string &name)
        {
            for (const DesignId id : root.get_design_ids())
                if (root.get_design(id)->name == name)
                    return id;
            ADD_FAILURE() << "no design " << name;
            return {};
        }
        OccurrenceOf<InstanceId> instance(const std::string &name) const
        {
            const ReadView view(handle);
            return {view.root().get_instance_by_name(top, name), {}};
        }
        NetId net(const std::string &name) const
        {
            const ReadView view(handle);
            return view.root().get_net_by_name(top, name);
        }
        void show(const std::vector<std::string> &names)
        {
            Contents contents(top);
            for (const std::string &name : names)
                contents.add(instance(name));
            session.write().set_schematic_contents(std::move(contents));
        }
    };

    std::vector<std::string> symbol_names(const Scene &scene)
    {
        std::vector<std::string> names;
        for (const SceneLevel &level : scene.levels)
            for (const SceneSymbol &symbol : level.symbols)
                names.push_back(symbol.name);
        std::ranges::sort(names);
        return names;
    }
    using Names = std::vector<std::string>;
}

TEST_F(SchematicWindow, SaysWhatToDoWhenThereIsNothingToShow)
{
    GuiProvider provider(handle);
    EXPECT_TRUE(provider.schematic_view().scene->levels.empty());
    EXPECT_NE(provider.schematic_view().message, "");
    EXPECT_FALSE(provider.schematic_view().placing);
}

TEST_F(SchematicWindow, TheBrowserOffersDesignsWithANetlist)
{
    GuiProvider provider(handle);
    std::vector<std::string> with;
    for (const auto &library : provider.libraries())
        for (const auto &entry : library.designs)
            if (entry.has_schematic)
                with.push_back(entry.name);
    std::ranges::sort(with);
    EXPECT_EQ(with, (Names{"block", "top"}));

    provider.open_design_schematic(top_design);
    EXPECT_EQ(provider.schematic_view().design, "top");
    EXPECT_EQ(symbol_names(*provider.schematic_view().scene), (Names{"b", "clk", "d", "en", "g", "q", "r0", "r1", "r2", "u"}));
}

// The scene is saved, and made from the netlist, the contents and which
// database it is.
TEST_F(SchematicWindow, AnEditOfTheNetlistMakesANewScene)
{
    show({"r0", "r1"});
    GuiProvider provider(handle);
    ASSERT_EQ(symbol_names(*provider.schematic_view().scene), (Names{"r0", "r1"}));
    const uint64_t before = provider.schematic_view().scene_number;
    EXPECT_EQ(provider.schematic_view().scene_number, before); // unchanged, not made again

    const InstanceId gone = instance("r0").id;
    ASSERT_TRUE(session.write("delete").delete_instance(gone).has_value());
    EXPECT_EQ(symbol_names(*provider.schematic_view().scene), Names{"r1"});
    EXPECT_NE(provider.schematic_view().scene_number, before);
    ASSERT_EQ(session.write().undo(), true);
    EXPECT_EQ(symbol_names(*provider.schematic_view().scene), (Names{"r0", "r1"}));
}

TEST_F(SchematicWindow, OtherContentsMakeANewScene)
{
    show({"r0"});
    GuiProvider provider(handle);
    ASSERT_EQ(symbol_names(*provider.schematic_view().scene), Names{"r0"});
    const uint64_t version = provider.schematic_view().contents_version;
    show({"r1", "r2"});
    EXPECT_EQ(symbol_names(*provider.schematic_view().scene), (Names{"r1", "r2"}));
    EXPECT_NE(provider.schematic_view().contents_version, version);
}

TEST_F(SchematicWindow, OtherCellFunctionsMakeANewScene)
{
    show({"b", "r0"});
    GuiProvider provider(handle);
    ASSERT_TRUE(provider.schematic_view().scene->drawings.empty());
    const uint64_t version = provider.schematic_view().contents_version;
    CellLogicLibrary logic;
    ASSERT_TRUE(read_cell_logic(SCHEMATIC_FIXTURES_DIR "/clock_tree.lib", logic).has_value());
    session.write().set_cell_logic(logic);
    EXPECT_EQ(provider.schematic_view().scene->drawings.size(), 2u);
    EXPECT_EQ(provider.schematic_view().contents_version, version); // it isn't fitted again
    logic.erase("BUF");
    session.write().set_cell_logic(logic);
    EXPECT_EQ(provider.schematic_view().scene->drawings.size(), 1u);
}

TEST_F(SchematicWindow, AnotherDatabaseMakesANewScene)
{
    CellLogicLibrary logic;
    ASSERT_TRUE(read_cell_logic(SCHEMATIC_FIXTURES_DIR "/clock_tree.lib", logic).has_value());
    session.write().set_cell_logic(logic);
    show({"r0"});
    GuiProvider provider(handle);
    ASSERT_EQ(symbol_names(*provider.schematic_view().scene), Names{"r0"});
    const std::string path = le::test::scratch_path("schematic_window.led");
    ASSERT_TRUE(session.write().write_db(path).has_value());
    // Reading a database takes an empty one.
    {
        WriteView view = session.write();
        const auto libraries = view.root().get_library_ids();
        for (const LibraryId library : std::vector<LibraryId>(libraries.begin(), libraries.end()))
            ASSERT_TRUE(view.delete_library(library).has_value());
        const auto technologies = view.root().get_technology_ids();
        for (const TechnologyId technology : std::vector<TechnologyId>(technologies.begin(), technologies.end()))
            ASSERT_TRUE(view.delete_technology(technology).has_value());
    }
    EXPECT_TRUE(provider.schematic_view().scene->levels.empty());
    EXPECT_NE(provider.schematic_view().message, "");

    ASSERT_TRUE(session.write().read_db(path).has_value());
    EXPECT_NE(provider.schematic_view().message, ""); // what was shown is forgotten
    const DesignId read_back = design(session.read().root(), "top");
    provider.open_design_schematic(read_back);
    EXPECT_EQ(provider.schematic_view().message, "");
    EXPECT_EQ(provider.schematic_view().scene->levels.front().symbols.size(), 10u);
    EXPECT_EQ(provider.schematic_view().scene->drawings.size(), 5u); // what cells do is kept
}

// What is drawn stays until the larger scene, placed on another thread, is done.
TEST_F(SchematicWindow, ALargeSceneIsPlacedMeanwhile)
{
    {
        WriteView view = session.write();
        const DesignId cell = design(view.root(), "BUF");
        for (int i = 0; i < 150; ++i)
            ASSERT_TRUE(view.create_instance({.schematic = top, .name = "x" + std::to_string(i), .reference_design = cell}).has_value());
    }
    show({"r0"});
    GuiProvider provider(handle);
    ASSERT_EQ(symbol_names(*provider.schematic_view().scene), Names{"r0"});
    provider.open_design_schematic(top_design);
    const GuiProvider::SchematicView &view = provider.schematic_view();
    EXPECT_TRUE(view.placing);
    EXPECT_TRUE(provider.session_is_busy()); // a click would wait for it
    EXPECT_EQ(symbol_names(*view.scene), Names{"r0"});
    for (int i = 0; i < 2000 && provider.schematic_view().placing; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_FALSE(view.placing);
    EXPECT_FALSE(provider.session_is_busy());
    EXPECT_EQ(view.scene->levels.front().symbols.size(), 160u);
}

TEST_F(SchematicWindow, SelectsWithTheSchematicAsTheCurrentOne)
{
    show({"r0", "r1"});
    GuiProvider provider(handle);
    provider.select_in_schematic({{instance("r0").id, {}}}, false);
    provider.select_in_schematic({{net("n0"), {}}}, true);
    EXPECT_EQ(provider.schematic_view().selected, (std::vector<SchematicObject>{{instance("r0").id, {}}, {net("n0"), {}}}));
    EXPECT_EQ(session.read().current_schematic(), top);
    provider.select_in_schematic({}, false);
    EXPECT_TRUE(provider.schematic_view().selected.empty());
}

TEST_F(SchematicWindow, AsksForItsWindowWhenItsContentsAreSet)
{
    GuiProvider provider(handle);
    provider.refresh();
    EXPECT_FALSE(provider.take_schematic_window_request());
    show({"r0"});
    provider.refresh();
    EXPECT_TRUE(provider.take_schematic_window_request());
    EXPECT_FALSE(provider.take_schematic_window_request());
    provider.refresh();
    EXPECT_FALSE(provider.take_schematic_window_request());
}

namespace
{
    // The panel in a window of 800 by 600 at the screen's corner, with a mouse.
    struct PanelTest : SchematicWindow
    {
        GuiProvider provider{handle};
        SchematicPanel panel;

        PanelTest()
        {
            ImGui::CreateContext();
            ImGuiIO &io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.DisplaySize = ImVec2(800, 600);
            io.DeltaTime = 1.0f / 60.0f;
            unsigned char *pixels = nullptr;
            int width = 0, height = 0;
            io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        }
        ~PanelTest() override { ImGui::DestroyContext(); }

        void frame()
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({800, 600});
            ImGui::Begin("Schematic", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
            panel.draw(provider);
            ImGui::End();
            ImGui::Render();
        }
        void move(const ImVec2 &to)
        {
            ImGui::GetIO().AddMousePosEvent(to.x, to.y);
            frame();
        }
        void button(ImGuiMouseButton which, bool down)
        {
            ImGui::GetIO().AddMouseButtonEvent(which, down);
            frame();
        }
        void click(const ImVec2 &at)
        {
            // Long after the last one, so that it is no double-click.
            ImGui::GetIO().DeltaTime = 5;
            move(at);
            ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            button(ImGuiMouseButton_Left, true);
            button(ImGuiMouseButton_Left, false);
            frame();
        }
        void double_click(const ImVec2 &at)
        {
            click(at);
            button(ImGuiMouseButton_Left, true);
            button(ImGuiMouseButton_Left, false);
            frame();
        }
        void drag(ImGuiMouseButton which, const ImVec2 &from, const ImVec2 &to)
        {
            move(from);
            button(which, true);
            move(to);
            button(which, false);
            frame();
        }
        void key(ImGuiKey which)
        {
            ImGui::GetIO().AddKeyEvent(which, true);
            frame();
            ImGui::GetIO().AddKeyEvent(which, false);
            frame();
        }

        const Scene &scene() { return *provider.schematic_view().scene; }
        // The middle of a symbol of the top, on the screen.
        ImVec2 middle(const std::string &name)
        {
            const SceneLevel &level = scene().levels.front();
            const auto i = static_cast<size_t>(std::ranges::find(level.symbols, name, &SceneSymbol::name) - level.symbols.begin());
            if (i == level.symbols.size())
            {
                ADD_FAILURE() << "no symbol " << name;
                return {};
            }
            const GridPoint at = level.layout.nodes[i];
            return panel.to_screen(at.x + level.graph.nodes[i].width / 2.0, at.y - 1.0 + level.graph.nodes[i].rows);
        }
        std::vector<SchematicObject> selected() { return provider.schematic_view().selected; }
        SchematicObject object(const std::string &name) const { return {instance(name).id, {}}; }
        // The item in a row of the menu at `at`; `lines` are above it.
        void choose(const ImVec2 &at, int row, int lines, bool titled = true)
        {
            move(at);
            button(ImGuiMouseButton_Right, true);
            button(ImGuiMouseButton_Right, false);
            frame();
            ASSERT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
            const float line = ImGui::GetTextLineHeightWithSpacing();
            click({at.x + 30, at.y + ImGui::GetStyle().WindowPadding.y + line * ((titled ? 1.3f : 0.3f) + static_cast<float>(row)) + 4.0f * static_cast<float>(lines)});
            frame();
        }
    };
}

TEST_F(PanelTest, FitsWhatItShows)
{
    show({"r0", "r1", "r2"});
    frame();
    for (const char *name : {"r0", "r1", "r2"})
    {
        const ImVec2 at = middle(name);
        EXPECT_GT(at.x, 0);
        EXPECT_LT(at.x, 800);
        EXPECT_GT(at.y, 0);
        EXPECT_LT(at.y, 600);
    }
}

TEST_F(PanelTest, ClicksAndDragsSelect)
{
    show({"r0", "r1", "r2"});
    frame();
    click(middle("r0"));
    EXPECT_EQ(selected(), std::vector{object("r0")});
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    click(middle("r2"));
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    EXPECT_EQ(selected(), (std::vector{object("r0"), object("r2")}));

    drag(ImGuiMouseButton_Left, {12, 12}, {788, 588});
    for (const char *name : {"r0", "r1", "r2"})
        EXPECT_EQ(std::ranges::count(selected(), object(name)), 1) << name;
    click({12, 12}); // nothing there
    EXPECT_TRUE(selected().empty());
}

TEST_F(PanelTest, WhatIsNotSelectableIsNotSelected)
{
    show({"r0"});
    session.write().set_schematic_layer_selectable(SchematicLayer::CELLS, false);
    frame();
    click(middle("r0"));
    EXPECT_TRUE(selected().empty());
}

TEST_F(PanelTest, ZoomsAboutTheMouseAndPans)
{
    show({"r0", "r1"});
    frame();
    const ImVec2 at = middle("r0");
    const float apart = middle("r1").x - at.x;
    move(at);
    ImGui::GetIO().AddMouseWheelEvent(0, 2);
    frame();
    EXPECT_NEAR(middle("r0").x, at.x, 0.5);
    EXPECT_NEAR(middle("r0").y, at.y, 0.5);
    EXPECT_GT(middle("r1").x - middle("r0").x, apart * 1.2f);

    drag(ImGuiMouseButton_Middle, {400, 300}, {450, 320});
    EXPECT_NEAR(middle("r0").x, at.x + 50, 0.5);
    EXPECT_NEAR(middle("r0").y, at.y + 20, 0.5);

    key(ImGuiKey_F);
    EXPECT_GT(middle("r0").x, 0);
    EXPECT_LT(middle("r1").x, 800);
    EXPECT_TRUE(selected().empty());
}

TEST_F(PanelTest, ADoubleClickOpensABlockWhereItIsAndClosesIt)
{
    show({"r2", "u"});
    frame();
    const OccurrenceOf<InstanceId> block = instance("u");
    const ImVec2 before = middle("u");
    double_click(before);
    ASSERT_TRUE(session.read().schematic_contents().is_open(block));
    ASSERT_EQ(scene().levels.size(), 2u);
    frame();
    // Its top left corner hasn't moved, so its middle is right of where it was.
    EXPECT_GE(middle("u").x, before.x);
    EXPECT_GE(middle("u").y, before.y);

    // On its edge, above the cells in it.
    const SceneLevel &level = scene().levels[0];
    const auto i = static_cast<size_t>(std::ranges::find(level.symbols, "u", &SceneSymbol::name) - level.symbols.begin());
    double_click(panel.to_screen(level.layout.nodes[i].x + 0.5, level.layout.nodes[i].y - 0.8));
    EXPECT_FALSE(session.read().schematic_contents().is_open(block));
}

TEST_F(PanelTest, ADoubleClickOnANetShowsTheRestOfIt)
{
    show({"r0"});
    frame();
    const SceneLevel &level = scene().levels.front();
    const auto n = static_cast<size_t>(std::ranges::find(level.nets, "n0", &SceneNet::name) - level.nets.begin());
    ASSERT_LT(n, level.nets.size());
    ASSERT_FALSE(level.layout.nets[n].lines.empty());
    const GridLine line = level.layout.nets[n].lines.front();
    double_click(panel.to_screen((line.a.x + line.b.x) / 2.0, (line.a.y + line.b.y) / 2.0));
    EXPECT_EQ(symbol_names(scene()), (Names{"r0", "r1"}));
}

// One that changes nothing leaves nothing behind: what is shown next is fitted.
TEST_F(PanelTest, OtherContentsAreFittedAfterADoubleClickOnACell)
{
    show({"r0", "r1", "r2"});
    frame();
    double_click(middle("r2"));
    drag(ImGuiMouseButton_Middle, {400, 300}, {40, 20});
    show({"b", "r2"});
    frame();
    const SceneLevel &level = scene().levels.front();
    const ImVec2 low = panel.to_screen(0, 0), high = panel.to_screen(level.layout.width, level.layout.height);
    EXPECT_NEAR((low.x + high.x) / 2, 400, 1);
    EXPECT_NEAR((low.y + high.y) / 2, 300, 1);
}

TEST_F(PanelTest, OtherContentsAreFittedAfterADoubleClickOnAWholeNet)
{
    show({"r0", "r1"});
    frame();
    const SceneLevel &level = scene().levels.front();
    const auto n = static_cast<size_t>(std::ranges::find(level.nets, "n0", &SceneNet::name) - level.nets.begin());
    ASSERT_LT(n, level.nets.size());
    ASSERT_FALSE(level.nets[n].leads_on);
    const GridLine line = level.layout.nets[n].lines.front();
    double_click(panel.to_screen((line.a.x + line.b.x) / 2.0, (line.a.y + line.b.y) / 2.0));
    drag(ImGuiMouseButton_Middle, {400, 300}, {40, 20});
    show({"b", "r0"});
    frame();
    const SceneLevel &after = scene().levels.front();
    EXPECT_NEAR((panel.to_screen(0, 0).x + panel.to_screen(after.layout.width, 0).x) / 2, 400, 1);
}

TEST_F(PanelTest, ADoubleClickTakesAGroupApart)
{
    show({"r0", "r1", "r2"});
    Contents contents = session.read().schematic_contents();
    contents.group({}, {instance("r0").id, instance("r1").id, instance("r2").id});
    session.write().set_schematic_contents(contents);
    frame();
    ASSERT_EQ(scene().levels.front().symbols.size(), 1u);
    double_click(middle(scene().levels.front().symbols.front().name));
    EXPECT_EQ(symbol_names(scene()), (Names{"r0", "r1", "r2"}));
}

TEST_F(PanelTest, DrawsAndSelectsGates)
{
    CellLogicLibrary logic;
    ASSERT_TRUE(read_cell_logic(SCHEMATIC_FIXTURES_DIR "/clock_tree.lib", logic).has_value());
    session.write().set_cell_logic(logic);
    show({"b", "g", "r0", "r1", "r2"});
    Contents contents = session.read().schematic_contents();
    contents.group({}, {instance("r1").id, instance("r2").id});
    session.write().set_schematic_contents(contents);
    frame();
    ASSERT_EQ(scene().drawings.size(), 4u);
    const int with_names = ImGui::GetDrawData()->TotalVtxCount;
    session.write().set_schematic_layer_visible(SchematicLayer::PINS, false);
    frame();
    EXPECT_LT(ImGui::GetDrawData()->TotalVtxCount, with_names);
    session.write().set_schematic_layer_visible(SchematicLayer::PINS, true);
    click(middle("b"));
    EXPECT_EQ(selected(), std::vector{object("b")});
}

TEST_F(PanelTest, TheMenuTracesAndHides)
{
    show({"r0"});
    frame();
    const ImVec2 before = middle("r0");
    choose(before, 1, 1);
    EXPECT_EQ(symbol_names(scene()), (Names{"r0", "r1"})); // n0's load
    EXPECT_NEAR(middle("r0").x, before.x, 1);
    EXPECT_TRUE(selected().empty()); // the click was the menu's
    // Registers aren't known, so nothing is done.
    choose(middle("r1"), 3, 1);
    EXPECT_EQ(symbol_names(scene()), (Names{"r0", "r1"}));
    click({790, 590}); // beside the menu, which closes it
    choose(middle("r1"), 4, 2);
    EXPECT_EQ(symbol_names(scene()), Names{"r0"});
}

// What is beside it stays where it is, as large as it was.
TEST_F(PanelTest, HideKeepsTheZoomAndThePlace)
{
    show({"r0", "r1", "r2"});
    frame();
    move(middle("r2"));
    ImGui::GetIO().AddMouseWheelEvent(0, 3);
    frame();
    const auto scale = [&] { return panel.to_screen(1, 0).x - panel.to_screen(0, 0).x; };
    const float before = scale();
    const ImVec2 r1 = middle("r1");
    choose(middle("r2"), 4, 2);
    ASSERT_EQ(symbol_names(scene()), (Names{"r0", "r1"}));
    EXPECT_FLOAT_EQ(scale(), before);
    EXPECT_NEAR(middle("r1").x, r1.x, 1);
    EXPECT_NEAR(middle("r1").y, r1.y, 1);

    // What is shown next is fitted, also after the last one is hidden.
    const auto expect_fitted = [&]
    {
        show({"b", "r0", "r1"});
        frame();
        const SceneLevel &level = scene().levels.front();
        EXPECT_NEAR((panel.to_screen(0, 0).x + panel.to_screen(level.layout.width, 0).x) / 2, 400, 1);
        EXPECT_NE(scale(), before);
    };
    expect_fitted();
    for (const char *name : {"b", "r0", "r1"})
        choose(middle(name), 4, 2);
    EXPECT_TRUE(provider.schematic_view().scene->levels.empty());
    expect_fitted();
}

TEST_F(PanelTest, ARightDragZoomsWithoutAMenu)
{
    show({"r0", "r1"});
    frame();
    const float apart = middle("r1").x - middle("r0").x;
    drag(ImGuiMouseButton_Right, {200, 200}, {500, 400});
    EXPECT_FALSE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    EXPECT_GT(middle("r1").x - middle("r0").x, apart);
}

// The mouse over things that go while it is there.
TEST_F(PanelTest, DrawsAfterTheObjectsAreGone)
{
    show({"r0", "r1"});
    frame();
    click(middle("r0"));
    const ImVec2 at = middle("r0");
    for (const char *name : {"r0", "r1"})
    {
        const InstanceId gone = instance(name).id;
        ASSERT_TRUE(session.write("delete").delete_instance(gone).has_value());
        move(at);
    }
    EXPECT_TRUE(selected().empty());
    double_click(at);
    const std::expected<bool, std::string> undone = session.write().undo();
    ASSERT_EQ(undone, true);
    frame();
    EXPECT_EQ(symbol_names(scene()), Names{"r1"});
}

namespace
{
    // Two blocks with a bus of two bits between them, and two buffers in a row.
    struct BusPanelTest : PanelTest
    {
        BusPanelTest()
        {
            WriteView view = session.write();
            const DesignId block = view.create_design({.library = view.root().get_design(top_design)->library, .name = "bus_block"}).value();
            const SchematicId below = view.create_schematic({.design = block}).value();
            const auto net = [&](const std::string &name) { return view.create_net({.schematic = top, .name = name}).value(); };
            for (int i = 0; i < 2; ++i)
            {
                const std::string bit = "[" + std::to_string(i) + "]";
                EXPECT_TRUE(view.create_port({.schematic = below, .name = "a" + bit, .direction = SignalDirection::INPUT}).has_value());
                EXPECT_TRUE(view.create_port({.schematic = below, .name = "z" + bit, .direction = SignalDirection::OUTPUT}).has_value());
            }
            const InstanceId from = view.create_instance({.schematic = top, .name = "from", .reference_design = block}).value();
            const InstanceId to = view.create_instance({.schematic = top, .name = "to", .reference_design = block}).value();
            for (int i = 0; i < 2; ++i)
            {
                const std::string bit = "[" + std::to_string(i) + "]";
                const NetId on = net("m" + bit);
                EXPECT_TRUE(view.create_pin({.instance = from, .name = "z" + bit, .net = on}).has_value());
                EXPECT_TRUE(view.create_pin({.instance = to, .name = "a" + bit, .net = on}).has_value());
            }
            const DesignId buf = design(view.root(), "BUF");
            const NetId between = net("between");
            const InstanceId b0 = view.create_instance({.schematic = top, .name = "b0", .reference_design = buf}).value();
            const InstanceId b1 = view.create_instance({.schematic = top, .name = "b1", .reference_design = buf}).value();
            EXPECT_TRUE(view.create_pin({.instance = b0, .name = "A", .net = net("b_in")}).has_value());
            EXPECT_TRUE(view.create_pin({.instance = b0, .name = "Z", .net = between}).has_value());
            EXPECT_TRUE(view.create_pin({.instance = b1, .name = "A", .net = between}).has_value());
            EXPECT_TRUE(view.create_pin({.instance = b1, .name = "Z", .net = net("b_out")}).has_value());
        }
        // The middle of the first line of a net.
        ImVec2 on_net(const std::string &name)
        {
            const SceneLevel &level = scene().levels.front();
            const auto n = static_cast<size_t>(std::ranges::find(level.nets, name, &SceneNet::name) - level.nets.begin());
            if (n == level.nets.size() || level.layout.nets[n].lines.empty())
            {
                ADD_FAILURE() << "no net " << name;
                return {};
            }
            const GridLine line = level.layout.nets[n].lines.front();
            return panel.to_screen((line.a.x + line.b.x) / 2.0, (line.a.y + line.b.y) / 2.0);
        }
    };
}

TEST_F(BusPanelTest, TheMenuBesideTheObjectsCollapsesAndExpands)
{
    show({"from", "to", "b0", "b1"});
    frame();
    const ImVec2 corner{14, 14};
    choose(corner, 2, 0, false); // buffer chains: what cells do isn't known
    EXPECT_EQ(scene().levels.front().symbols.size(), 4u);
    click({790, 590});
    CellLogicLibrary logic;
    ASSERT_TRUE(read_cell_logic(SCHEMATIC_FIXTURES_DIR "/clock_tree.lib", logic).has_value());
    session.write().set_cell_logic(logic);
    frame();

    choose(corner, 0, 0, false);
    EXPECT_TRUE(session.read().schematic_contents().joins_buses());
    EXPECT_EQ(scene().levels.front().symbols.size(), 4u);
    choose(corner, 2, 0, false);
    EXPECT_EQ(scene().levels.front().symbols.size(), 3u);
    choose(corner, 5, 1, false);
    EXPECT_FALSE(session.read().schematic_contents().joins_buses());
    EXPECT_EQ(scene().levels.front().symbols.size(), 4u);
    choose(corner, 4, 0, false);
    EXPECT_TRUE(session.read().schematic_contents().joins_buses());
    EXPECT_EQ(scene().levels.front().symbols.size(), 3u);
}

// b0 -> b1, b2 -> r1, r2: one wire for both nets of the registers' clocks.
TEST_F(BusPanelTest, ATreesWireIsAllOfItsNets)
{
    const InstanceId b0 = instance("b0").id, r1 = instance("r1").id, r2 = instance("r2").id;
    const NetId between = net("between"), b_out = net("b_out");
    {
        WriteView view = session.write();
        const DesignId buf = view.root().get_instance(b0)->reference_design;
        const InstanceId b2 = view.create_instance({.schematic = top, .name = "b2", .reference_design = buf}).value();
        ASSERT_TRUE(view.create_pin({.instance = b2, .name = "A", .net = between}).has_value());
        const NetId leaf = view.create_net({.schematic = top, .name = "leaf"}).value();
        ASSERT_TRUE(view.create_pin({.instance = b2, .name = "Z", .net = leaf}).has_value());
        ASSERT_TRUE(view.update_pin(view.root().get_pin_by_name(r1, "CK"), {.net = b_out}).has_value());
        ASSERT_TRUE(view.update_pin(view.root().get_pin_by_name(r2, "CK"), {.net = leaf}).has_value());
        CellLogicLibrary logic;
        ASSERT_TRUE(read_cell_logic(SCHEMATIC_FIXTURES_DIR "/clock_tree.lib", logic).has_value());
        view.set_cell_logic(logic);
    }
    show({"b0", "b1", "b2", "r1", "r2"});
    provider.collapse_schematic({.buses = true, .registers = false, .buffers = false});
    frame();
    const ImVec2 corner{14, 14};
    choose(corner, 3, 0, false);
    ASSERT_EQ(scene().levels.front().symbols.size(), 2u);
    const std::vector<SceneNet> &nets = scene().levels.front().nets;
    const auto wire = std::ranges::find_if(nets, &SceneNet::of_tree);
    ASSERT_NE(wire, nets.end());
    const std::string name = wire->name;
    click(on_net(name));
    EXPECT_EQ(selected().size(), 2u);
    // Followed and traced back there is nothing more to show, and the tree
    // stays one.
    double_click(on_net(name));
    EXPECT_EQ(scene().levels.front().symbols.size(), 2u);
    choose(on_net(name), 0, 1);
    EXPECT_EQ(scene().levels.front().symbols.size(), 2u);
    // Each again, by a double-click on the tree.
    double_click(middle("b0 .."));
    EXPECT_EQ(scene().levels.front().symbols.size(), 4u); // the registers stay one
}

TEST_F(BusPanelTest, ABusIsAllOfItsBits)
{
    show({"from"});
    provider.collapse_schematic({.registers = false, .buffers = false});
    EXPECT_FALSE(provider.collapse_schematic({.registers = false, .buffers = false}));
    frame();
    // Selected, and followed by a double-click.
    const ImVec2 at = on_net("m[1:0]");
    click(at);
    EXPECT_EQ(selected().size(), 2u);
    double_click(at);
    ASSERT_EQ(symbol_names(scene()), (Names{"from", "to"}));
    EXPECT_EQ(scene().levels.front().nets.size(), 1u);
    // Traced: the pins of `to` lead back to `from`.
    show({"to"});
    provider.collapse_schematic({.registers = false, .buffers = false});
    frame();
    choose(on_net("m[1:0]"), 0, 1);
    EXPECT_EQ(symbol_names(scene()), (Names{"from", "to"}));
    // And each bit on its own again.
    choose(on_net("m[1:0]"), 4, 2);
    EXPECT_EQ(scene().levels.front().nets.size(), 2u);
}

// Where a bit leaves the bus there is no object, only its nets.
TEST_F(BusPanelTest, ABranchOfABusIsItsNet)
{
    const InstanceId b1 = instance("b1").id;
    const NetId bit = net("m[1]");
    ASSERT_TRUE(session.write().create_pin({.instance = b1, .name = "EN", .net = bit}).has_value());
    show({"from", "to", "b1"});
    provider.collapse_schematic({.registers = false, .buffers = false});
    frame();
    ASSERT_EQ(std::ranges::count(scene().levels.front().symbols, SymbolKind::BUS_TAP, &SceneSymbol::kind), 1);
    const auto tap = [&]
    {
        const SceneLevel &level = scene().levels.front();
        const auto node = static_cast<size_t>(std::ranges::find(level.symbols, SymbolKind::BUS_TAP, &SceneSymbol::kind) - level.symbols.begin());
        const GridPoint at = level.layout.nodes[node];
        const auto on = [&](size_t pin, double x) { return panel.to_screen(at.x + x, at.y + kRowPitch * level.symbols[node].pins[pin].row); };
        return std::pair(on(0, 0.5), on(1, 4));
    };
    click(tap().first);
    EXPECT_EQ(selected().size(), 2u);
    click(tap().second);
    EXPECT_EQ(selected(), (std::vector<SchematicObject>{{net("m[1]"), {}}}));
    // All of it dragged over, and followed, and its menu: no object but those.
    drag(ImGuiMouseButton_Left, {12, 12}, {788, 588});
    EXPECT_EQ(std::ranges::count_if(selected(), [](const SchematicObject &each) { return std::holds_alternative<InstanceId>(each.id); }), 3);
    double_click(tap().second);
    EXPECT_EQ(session.read().schematic_contents().instances({}).size(), 3u);
    // Hiding what the branch leads to leaves the bus.
    choose(middle("b1"), 4, 2);
    EXPECT_EQ(symbol_names(scene()), (Names{"from", "to"}));
}

// A pin of a group is traced from its net, not from all the group's cells.
TEST_F(BusPanelTest, TheMenuOfAGroupsPinIsOfItsNet)
{
    show({"r1", "r2", "b"});
    Contents contents = session.read().schematic_contents();
    contents.group({}, {instance("r1").id, instance("r2").id});
    session.write().set_schematic_contents(contents);
    frame();
    const SceneLevel &level = scene().levels.front();
    const auto group = static_cast<size_t>(std::ranges::find(level.symbols, SymbolKind::GROUP, &SceneSymbol::kind) - level.symbols.begin());
    ASSERT_LT(group, level.symbols.size());
    const auto clock = std::ranges::find(level.symbols[group].pins, "CK", &ScenePin::name);
    ASSERT_NE(clock, level.symbols[group].pins.end());
    const GridPoint at = level.layout.nodes[group];
    choose(panel.to_screen(at.x, at.y + kRowPitch * clock->row), 0, 1);
    // c is driven by b, which is shown: r0, which drives r1's D, isn't added.
    EXPECT_EQ(scene().levels.front().symbols.size(), 2u);
}
