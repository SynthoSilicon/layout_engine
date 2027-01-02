#include "le_gui.hpp"

#include "gui_provider.hpp"
#include "theme.hpp"
#include "panels.hpp"
#include "components/status_bar.hpp"
#include "components/library_browser.hpp"
#include "components/property_viewer.hpp"
#include "components/layer_manager.hpp"
#include "components/mode_selector.hpp"
#include "components/mode_toolbar.hpp"
#include "components/secondary_toolbar.hpp"
#include "components/settings_panel.hpp"
#include "components/info_panel.hpp"
#include "components/reports_panel.hpp"
#include "components/schematic_panel.hpp"
#include "components/design_saver.hpp"
#include "components/file_dialog.hpp"
#include "components/compact_button.hpp"
#include "../core/resource_path.hpp"

// Apple deprecated the whole OpenGL framework in favor of Metal (10.14+)
// but still fully implements it - every desktop-GL ImGui backend still
// targets it the same way, this is a purely informational warning.
#define GL_SILENCE_DEPRECATION

#include "imgui.h"
// DockBuilder* (imgui_internal.h, "internal" API - not exported from
// imgui.h) is the standard, documented way to script a *default* dock
// layout the first time a window opens (left/center/right) - see
// draw_dockspace_and_default_layout below. Everything
// else this file uses comes from imgui.h alone.
#include "imgui_internal.h"
#include "imgui_impl_glfw.h"
// Declares every GL function this file calls (glGenTextures/glTexImage2D/
// etc - all part of OpenGL 1.1's core spec, so no external loader library
// is needed) via its own bundled minimal loader - no separate <GL/gl.h>
// include of our own needed (one would collide with the loader's).
#include "imgui_impl_opengl3.h"

#include <GLFW/glfw3.h>

#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace le::gui
{
    namespace
    {
        // How often the idle loop polls take_show_gui_request() while
        // no window is open - `show_gui` itself returns immediately
        // either way, this only bounds how long a caller might have to
        // wait to actually *see* the window appear. Cheap enough (a
        // single atomic exchange) that a short interval costs nothing
        // measurable while idle.
        constexpr auto kIdlePollInterval = std::chrono::milliseconds(30);

        // A bundled font's path (find_resource), or "" after logging every
        // path tried and `consequence`. Checked up front so a missing file
        // is reported here rather than by AddFontFromFileTTF's assert.
        std::string resolve_font_path(const char *build_path, const char *exe_relative, const char *consequence)
        {
            auto path = find_resource(build_path, exe_relative);
            if (!path)
            {
                spdlog::error("Font {} not found (tried {}) - {}.", std::filesystem::path(exe_relative).filename().string(),
                              quoted_paths(path.error()), consequence);
                return {};
            }
            return std::move(*path);
        }

        // The ImGui style's sizes and spacing - applied once, right after
        // ImGui::CreateContext() below. Its colors come from the theme
        // setting (apply_theme_colors), reapplied whenever it changes.
        void set_imgui_style_metrics()
        {
            ImGuiStyle &style = ImGui::GetStyle();

            // Shape metrics
            style.WindowRounding = 8.0f;
            style.ChildRounding = 6.0f;
            style.FrameRounding = 5.0f;
            style.PopupRounding = 6.0f;
            style.ScrollbarRounding = 5.0f;
            style.GrabRounding = 4.0f;
            style.TabRounding = 5.0f;

            style.WindowBorderSize = 0.0f;
            style.FrameBorderSize = 0.0f;
            style.PopupBorderSize = 1.0f;

            style.WindowPadding = ImVec2(16, 16);
            style.FramePadding = ImVec2(10, 6);
            style.ItemSpacing = ImVec2(10, 10);
            style.ItemInnerSpacing = ImVec2(6, 4);
            style.IndentSpacing = 20.0f;
        }

        // The loading spinner - a horizontal row of 12 rectangle segments
        // (a segmented loading bar / equalizer look), used while a render
        // is in flight (open_and_run_window's own main loop, below).
        // Replaces an earlier design (draw_rotated_glyph, since removed -
        // see git history) that continuously rotated a single icon-font
        // glyph via a rotated textured quad: that approach visibly
        // shimmered/wobbled along the glyph's own thin ring stroke no
        // matter how it was supersampled, a standard raster-rotation
        // aliasing artifact. A second design (also since removed - a
        // circular ring of 12 bars at fixed angles) avoided the rotation
        // aliasing but looked low-quality at this size (thin radiating
        // segments read poorly at a small on-screen footprint).
        //
        // This design keeps the same "nothing ever rotates, only opacity
        // cycles" principle (a plain alpha lerp can't alias) but as a
        // plain horizontal row of axis-aligned rectangles - each simpler
        // to draw (AddRectFilled, no per-segment trigonometry needed for
        // its own position/orientation the way the ring's radiating bars
        // needed) and, at a glance, a more familiar "loading bar" shape.
        // The "loading" look comes from a highlight that sweeps left to
        // right across the 12 segments and wraps back to the start.
        void draw_loading_spinner(ImDrawList *draw_list, ImVec2 center, float time_seconds)
        {
            constexpr int kSegmentCount = 12;
            constexpr float kSegmentWidth = 6.0f;
            constexpr float kSegmentHeight = 16.0f;
            constexpr float kSegmentSpacing = 3.0f;
            constexpr float kCyclesPerSecond = 1.2f;
            // Never fully transparent even at the tail, so all 12
            // segments stay individually visible, matching a standard
            // loading-bar look rather than fading to nothing.
            constexpr float kMinAlpha = 0.15f;

            const float total_width = kSegmentCount * kSegmentWidth + (kSegmentCount - 1) * kSegmentSpacing;
            const float start_x = center.x - total_width * 0.5f;
            const float y0 = center.y - kSegmentHeight * 0.5f;
            const float y1 = center.y + kSegmentHeight * 0.5f;

            const float lead = std::fmod(time_seconds * kCyclesPerSecond, 1.0f);
            for (int i = 0; i < kSegmentCount; ++i)
            {
                const float segment_fraction = static_cast<float>(i) / static_cast<float>(kSegmentCount);

                // How far *behind* the lead position this segment is,
                // wrapped into [0, 1) - 0 right at the lead, approaching 1
                // all the way back around to it (left edge wraps to the
                // right edge, a continuous sweep rather than a bounce).
                float behind = segment_fraction - lead;
                behind -= std::floor(behind);
                const float brightness = 1.0f - behind;
                const float alpha = kMinAlpha + (1.0f - kMinAlpha) * brightness * brightness;

                const float x0 = start_x + static_cast<float>(i) * (kSegmentWidth + kSegmentSpacing);
                const float x1 = x0 + kSegmentWidth;
                const ImU32 color = IM_COL32(255, 255, 255, static_cast<int>(alpha * 255.0f));
                draw_list->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), color);
            }
        }

        // Every physical key forwarded to the session, mapped to its Key
        // (interaction_types.hpp). What a modifier means is decided by
        // WriteView::key_down from the held Ctrl/Shift; this loop only
        // keeps their held state in sync alongside every other key.
        struct KeyMapping
        {
            ImGuiKey imgui_key;
            Key key;
        };
        constexpr KeyMapping kKeyMappings[] = {
            {ImGuiKey_Z, Key::ZOOM},
            {ImGuiKey_F, Key::FIT},
            {ImGuiKey_LeftArrow, Key::PAN_LEFT},
            {ImGuiKey_RightArrow, Key::PAN_RIGHT},
            {ImGuiKey_UpArrow, Key::PAN_UP},
            {ImGuiKey_DownArrow, Key::PAN_DOWN},
            {ImGuiKey_D, Key::DESELECT_ALL},
            {ImGuiKey_1, Key::DIGIT_1},
            {ImGuiKey_2, Key::DIGIT_2},
            {ImGuiKey_3, Key::DIGIT_3},
            {ImGuiKey_4, Key::DIGIT_4},
            {ImGuiKey_5, Key::DIGIT_5},
            {ImGuiKey_6, Key::DIGIT_6},
            {ImGuiKey_7, Key::DIGIT_7},
            {ImGuiKey_8, Key::DIGIT_8},
            {ImGuiKey_9, Key::DIGIT_9},
            {ImGuiKey_0, Key::DIGIT_0},
            {ImGuiKey_S, Key::SELECT_MODE},
            {ImGuiKey_E, Key::EDIT_MODE},
            {ImGuiKey_R, Key::RULER_MODE},
            {ImGuiKey_Escape, Key::FINISH_RULER},
            {ImGuiKey_M, Key::MOVE},
            {ImGuiKey_Delete, Key::DELETE},
        };

        // Forwards every currently-pressed/released/held key this frame
        // to the backend - modifiers (Ctrl/Shift) first, since every
        // action key's gating (WriteView::key_down) reads
        // their held-state at the moment it's called. `repeat=true`
        // (ImGui's own default) matches key_down's "call on
        // key-down *and* key-repeat" contract for the canvas-navigation
        // codes (zoom/fit/pan keep re-triggering while held, same as a
        // real keyboard's own repeat).
        //
        // `active` - the caller passes
        // `layout view hovered && !io.WantTextInput`, so this only
        // forwards while the mouse is actually over the layout/design
        // view AND no ImGui text-editing widget currently has focus.
        // `io.WantCaptureKeyboard` (tried first) is the wrong flag here
        // despite the similar name - its own doc comment says it's also
        // set whenever "an imgui window is focused and navigation is
        // enabled", true for this whole docked app almost all the time,
        // not just while actively typing - gating on it broke every
        // shortcut outright. `io.WantTextInput` is the narrower one,
        // "set by Dear ImGui when it wants textual keyboard input to
        // happen (e.g. when an InputText widget is active)" - exactly
        // "is some text field actively capturing keystrokes right now".
        // Without this check at all, typing "1"/"2" into
        // layer_manager.hpp's own "Hierarchy Depth" InputInt field also
        // reached this function unconditionally - Key::DIGIT_1/DIGIT_2 mean
        // "toggle a ROUTING layer's visibility" to the session, so every digit typed into that
        // field silently toggled a layer too, the original bug reported.
        // When `active` transitions to false, `clear_all_keys` fires
        // once - the matching key-up for whatever was held at that
        // moment (e.g. Shift, mid-multi-select) isn't guaranteed to
        // still reach this function once forwarding stops, so without
        // this a modifier could stay "held" from the backend's own point
        // of view indefinitely.
        // `skip_escape` - forward_mouse_input already spent this frame's
        // Escape cancelling a drag, so
        // it mustn't also finish a ruler/cancel a Move here.
        void forward_keyboard_input(GuiProvider &provider, bool active, bool skip_escape)
        {
            static bool was_active = false;
            static bool ctrl_was_held = false;
            static bool shift_was_held = false;

            if (!active)
            {
                if (was_active)
                {
                    provider.clear_all_keys();
                    ctrl_was_held = false;
                    shift_was_held = false;
                }
                was_active = false;
                return;
            }
            was_active = true;

            ImGuiIO &io = ImGui::GetIO();
            if (io.KeyCtrl != ctrl_was_held)
            {
                if (io.KeyCtrl)
                    provider.key_down(Key::CTRL);
                else
                    provider.key_up(Key::CTRL);
                ctrl_was_held = io.KeyCtrl;
            }
            if (io.KeyShift != shift_was_held)
            {
                if (io.KeyShift)
                    provider.key_down(Key::SHIFT);
                else
                    provider.key_up(Key::SHIFT);
                shift_was_held = io.KeyShift;
            }

            for (const KeyMapping &mapping : kKeyMappings)
            {
                if (skip_escape && mapping.imgui_key == ImGuiKey_Escape)
                    continue;
                if (ImGui::IsKeyPressed(mapping.imgui_key))
                    provider.key_down(mapping.key);
                if (ImGui::IsKeyReleased(mapping.imgui_key))
                    provider.key_up(mapping.key);
            }
        }

        // Mouse gesture state, local to one open_and_run_window() call -
        // which button (if any) started the currently-in-progress
        // gesture, so the matching release calls mouse_up() rather
        // than a second unmatched mouse_down()/zoom_drag_down().
        enum class ActiveGesture
        {
            kNone,
            kSelect,
            kZoomDrag,
        };

        // Forwards this frame's mouse position/buttons/wheel to the
        // backend, but only while the image widget just drawn is
        // actually hovered - the image fills the whole window for now,
        // so this is mostly moot today, but keeps this correct once
        // menus/toolbars (mentioned as later work) start sharing the
        // window with the design view. `scale_x`/`scale_y` convert from
        // ImGui's own logical/window coordinate space into the backend's
        // own pixel space (matching set_viewport_size's own
        // framebuffer-pixel units) - they differ on a HiDPI/Retina
        // display, where the framebuffer has more real pixels than
        // logical points. Returns `hovered` - the caller also gates
        // forward_keyboard_input on it.
        // `extension_takes_left`: an extension mode is current, so the left
        // button is ExtensionModeInput's, not a core gesture.
        bool forward_mouse_input(GuiProvider &provider, ActiveGesture &gesture, float scale_x, float scale_y, bool &escape_consumed, bool extension_takes_left)
        {
            const bool hovered = ImGui::IsItemHovered();
            const ImVec2 origin = ImGui::GetItemRectMin();
            const ImVec2 mouse_pos = ImGui::GetIO().MousePos;
            const int32_t px = static_cast<int32_t>((mouse_pos.x - origin.x) * scale_x);
            const int32_t py = static_cast<int32_t>((mouse_pos.y - origin.y) * scale_y);

            static bool was_hovered = false;
            if (hovered)
            {
                provider.set_mouse_position(px, py);
            }
            else if (was_hovered)
            {
                provider.clear_mouse_position();
            }
            was_hovered = hovered;

            if (gesture == ActiveGesture::kNone && hovered)
            {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !extension_takes_left)
                {
                    provider.mouse_down(px, py);
                    gesture = ActiveGesture::kSelect;
                }
                else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                {
                    provider.zoom_drag_down(px, py);
                    gesture = ActiveGesture::kZoomDrag;
                }
            }
            else if (gesture != ActiveGesture::kNone)
            {
                // Escape cancels the
                // gesture (hovered or not). And if the button is no longer
                // down but no release reached us, the release went to
                // another window - switching away clears ImGui's mouse
                // state without a release event (ImGuiIO::ClearInputMouse
                // on focus loss) - so cancel then too, rather than waiting
                // for the next click's release to commit a stale rectangle.
                const ImGuiMouseButton button = gesture == ActiveGesture::kSelect ? ImGuiMouseButton_Left : ImGuiMouseButton_Right;
                if (ImGui::IsMouseReleased(button))
                {
                    provider.mouse_up(px, py);
                    gesture = ActiveGesture::kNone;
                }
                else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !ImGui::IsMouseDown(button))
                {
                    escape_consumed = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
                    provider.cancel_drag();
                    gesture = ActiveGesture::kNone;
                }
            }

            // A signed fractional step per wheel tick, matching zoom's
            // own "positive zooms in, negative zooms out" convention -
            // smaller than the GUI toolbar's own fixed 0.3-per-keypress
            // step, since a scroll
            // gesture delivers many ticks in quick succession.
            constexpr float kZoomStepPerWheelTick = 0.15f;
            const float wheel = ImGui::GetIO().MouseWheel;
            if (hovered && wheel != 0.0f)
            {
                provider.zoom(wheel * kZoomStepPerWheelTick, px, py);
            }

            return hovered;
        }

        // Upper bound (seconds) on how long the main loop's own
        // glfwWaitEventsTimeout() below blocks before redrawing anyway.
        // Polling and redrawing every iteration isn't capped by
        // glfwSwapInterval(1) (vsync) on a machine with no real GPU:
        // Mesa's llvmpipe software swap has no display refresh to sync
        // to, so the loop would free-spin, re-rasterizing the unchanged UI
        // on every core. glfwWaitEventsTimeout() sleeps until either a
        // real input event arrives (same responsiveness as polling) or
        // this timeout elapses, bounding the idle redraw rate. 33ms (~30Hz) matches
        // kRenderThreadIdleInterval above, both existing for the same
        // reason: cheap enough to never feel laggy, short enough that a
        // background render-thread frame (the busy
        // spinner, or a newly-published mailbox frame) still gets picked
        // up and drawn promptly rather than sitting unseen until the
        // next real input event.
        constexpr double kMainLoopIdleWaitSeconds = 0.033;

        // How long a Tcl command or a render must have been running before
        // the design view shows "running..."/the spinner - long enough that
        // quick ones (the GUI's own queued commands, like a layer toggle;
        // the render after every mouse move) don't flicker it.
        constexpr double kBusyIndicatorDelaySeconds = 0.25;

        // Logical (window/point, not framebuffer-pixel) height reserved
        // at the bottom of the window for draw_status_bar
        // (components/status_bar.hpp), directly below the design view.
        // Computed from the style rather than measured (ImGui only
        // reports an item's size after drawing it): the ItemSpacing gap
        // after the design image, the 1px Separator, the ItemSpacing gap
        // after it, the one-line table row (text plus CellPadding top and
        // bottom), and then one more ItemSpacing so the space under the
        // text matches the space above it. Call inside a frame.
        float status_bar_height()
        {
            const ImGuiStyle &style = ImGui::GetStyle();
            return 3.0f * style.ItemSpacing.y + 1.0f + ImGui::GetTextLineHeight() + 2.0f * style.CellPadding.y;
        }

        // The one slot a background render thread publishes into and the
        // main/GUI thread reads from - decouples Renderer::render()
        // (which can take anywhere from microseconds to over a second for
        // a real design on a scale change) from GLFW's own event loop and
        // window repaint -
        // without this, a
        // single slow render call blocks *everything* on the thread that
        // also owns polling input and drawing the window, freezing the
        // whole app for its own full duration instead of just delaying
        // the next visible frame while input/repaint keep working.
        //
        // `pixels` is a byte copy of the rendered frame, made opaque
        // (render_thread_loop) for ImGui's straight-alpha blending.
        // `generation` lets the main thread notice a
        // new frame arrived (and skip a redundant GL upload when nothing
        // has, which is the common case at idle) without needing its own
        // copy of the pixels to compare byte-for-byte.
        struct RenderMailbox
        {
            std::mutex mutex;
            std::vector<uint8_t> pixels;
            int width = 0;
            int height = 0;
            int64_t row_bytes = 0;
            uint64_t generation = 0;
        };

        // Event-driven, not a fixed-interval poll: wait_until_needed blocks
        // with zero CPU cost until the session has changed since it last
        // returned, or until cancel_wait wakes it for shutdown
        // (open_and_run_window's teardown, below). Polling burned CPU at
        // idle, nearly every call a no-op.
        void render_thread_loop(LeHandle *handle, RenderMailbox &mailbox, std::atomic<bool> &stop)
        {
            const Renderer renderer(handle);
            while (!stop.load(std::memory_order_relaxed))
            {
                renderer.wait_until_needed();
                if (stop.load(std::memory_order_relaxed))
                    break;

                const RenderedFrame buffer = renderer.render();
                if (!buffer.empty() && buffer.width > 0 && buffer.height > 0)
                {
                    try
                    {
                        const size_t byte_count = static_cast<size_t>(buffer.row_bytes) * static_cast<size_t>(buffer.height);
                        std::lock_guard<std::mutex> lock(mailbox.mutex);
                        mailbox.pixels.resize(byte_count);
                        std::memcpy(mailbox.pixels.data(), buffer.data, byte_count);
                        // The frame is premultiplied RGBA that's still
                        // translucent wherever only translucent content (grid
                        // dots, shape fills) was drawn (ComposeStage starts
                        // from transparent black, so dump_png keeps a
                        // transparent background). ImGui draws textures with
                        // straight-alpha blending, which would darken those
                        // pixels a second time. The design view
                        // is always on black, and premultiplied color over black
                        // is the color itself, so making every pixel opaque is
                        // the exact composite.
                        for (size_t i = 3; i < byte_count; i += 4)
                            mailbox.pixels[i] = 255;
                        mailbox.width = buffer.width;
                        mailbox.height = buffer.height;
                        mailbox.row_bytes = buffer.row_bytes;
                        ++mailbox.generation;
                    }
                    catch (const std::exception &error)
                    {
                        // An exception here would end the thread and the process.
                        spdlog::error("render thread: {}", error.what());
                    }
                }
            }
        }

        // Window titles used both as the ImGui window label (must match
        // exactly what DockBuilderDockWindow below targets) and as the
        // panel's own on-screen tab text.
        constexpr const char *kBrowserWindowTitle = "Browser";
        constexpr const char *kPropertiesWindowTitle = "Properties";
        constexpr const char *kLayersWindowTitle = "Layers";
        constexpr const char *kSettingsWindowTitle = "Settings";
        constexpr const char *kInfoWindowTitle = "Info";
        constexpr const char *kReportsWindowTitle = "Reports";
        constexpr const char *kSchematicWindowTitle = "Schematic";
        constexpr const char *kLayoutWindowTitle = "Layout";

        // The dark gray line separating
        // the mode selector (right edge) and the mode/secondary toolbars
        // (bottom edge) from the design view. Call from inside the child,
        // before EndChild: drawn on the child's own draw list, since the
        // parent's would be painted over by the child's opaque background.
        // The child's default clip rect stops short of its own edges (by
        // half its WindowPadding), so the whole window rect is pushed first.
        // The window layout (panel
        // arrangement plus the window's own size) lives in ImGui's ini
        // file, next to the settings file: ~/.layout_engine/window_layout.ini.
        // Saved automatically (ImGui writes it a few seconds after a change,
        // and on close), not with save_settings - rearranging panels
        // shouldn't count as an unsaved setting. "" if HOME isn't set.
        std::string window_layout_path()
        {
            const std::string settings_path = default_settings_path();
            if (settings_path.empty())
                return {};
            return (std::filesystem::path(settings_path).parent_path() / "window_layout.ini").string();
        }

        // Whether `path` holds a saved dock layout to restore - the default
        // split is built only when it doesn't.
        bool has_saved_dock_layout(const std::string &path)
        {
            if (path.empty())
                return false;
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line))
                if (line.rfind("DockSpace", 0) == 0)
                    return true;
            return false;
        }

        // The "[LayoutEngine][...]" sections of that ini file, read when
        // ImGui loads it (its first NewFrame) and written whenever ImGui
        // saves it: [Window], the GLFW window's size, which ImGui itself
        // doesn't save (the dock layout's node sizes are in pixels, so they
        // only fit the window they were saved from); and [Panels], which
        // panels are open.
        struct IniState
        {
            GLFWwindow *window;
            PanelList *panels;
        };

        void add_layout_engine_settings_handler(IniState *state)
        {
            ImGuiSettingsHandler handler;
            handler.TypeName = "LayoutEngine";
            handler.TypeHash = ImHashStr("LayoutEngine");
            handler.UserData = state;
            // The entry pointer only tells ReadLineFn which section it's in.
            handler.ReadOpenFn = [](ImGuiContext *, ImGuiSettingsHandler *, const char *name) -> void *
            {
                if (std::strcmp(name, "Window") == 0)
                    return reinterpret_cast<void *>(1);
                if (std::strcmp(name, "Panels") == 0)
                    return reinterpret_cast<void *>(2);
                return nullptr;
            };
            handler.ReadLineFn = [](ImGuiContext *, ImGuiSettingsHandler *h, void *entry, const char *line)
            {
                auto *ini = static_cast<IniState *>(h->UserData);
                if (entry == reinterpret_cast<void *>(2))
                {
                    ini->panels->read_ini_line(line);
                    return;
                }
                int width = 0;
                int height = 0;
                if (std::sscanf(line, "Size=%d,%d", &width, &height) == 2 && width >= 400 && height >= 300)
                    glfwSetWindowSize(ini->window, width, height);
            };
            handler.WriteAllFn = [](ImGuiContext *, ImGuiSettingsHandler *h, ImGuiTextBuffer *out)
            {
                auto *ini = static_cast<IniState *>(h->UserData);
                int width = 0;
                int height = 0;
                glfwGetWindowSize(ini->window, &width, &height);
                out->appendf("[LayoutEngine][Window]\nSize=%d,%d\n\n", width, height);
                out->append(ini->panels->ini_section().c_str());
            };
            ImGui::AddSettingsHandler(&handler);
        }

        // Each extension's Settings panel section, collapsible, under its name.
        void draw_extension_settings(GuiProvider &provider, LeHandle *handle)
        {
            if (extension_settings_panels().empty())
                return;
            ImGui::Spacing();
            ImGui::SeparatorText("Extensions");
            for (const ExtensionSettingsPanel &panel : extension_settings_panels())
            {
                ImGui::PushID(panel.extension.c_str());
                if (ImGui::CollapsingHeader(panel.extension.c_str()))
                {
                    ext::ExtGuiContext context(provider, handle, panel.extension);
                    panel.draw(context);
                }
                ImGui::PopID();
            }
        }

        // The design view's mouse this frame for ExtensionModeInput: call
        // right after drawing the view's image, like forward_mouse_input.
        DesignViewInput read_design_view_input(float scale_x, float scale_y)
        {
            const ImGuiIO &io = ImGui::GetIO();
            const ImVec2 origin = ImGui::GetItemRectMin();
            return DesignViewInput{
                .hovered = ImGui::IsItemHovered(),
                .x_px = static_cast<int32_t>((io.MousePos.x - origin.x) * scale_x),
                .y_px = static_cast<int32_t>((io.MousePos.y - origin.y) * scale_y),
                .left_pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left),
                .left_down = ImGui::IsMouseDown(ImGuiMouseButton_Left),
                .left_released = ImGui::IsMouseReleased(ImGuiMouseButton_Left),
                .escape_pressed = ImGui::IsKeyPressed(ImGuiKey_Escape, false),
                .ctrl = io.KeyCtrl,
                .shift = io.KeyShift,
                .alt = io.KeyAlt,
            };
        }

        // Extensions' toolbar buttons for the current mode, after the core's.
        void draw_extension_toolbar_buttons(GuiProvider &provider, LeHandle *handle)
        {
            const InteractionMode mode = provider.state().mode;
            // An extension mode has no core buttons for these to follow.
            bool first_in_row = mode == InteractionMode::EXTENSION;
            for (const ExtensionToolbarButton &registered : extension_toolbar_buttons())
            {
                const ext::GuiToolbarButton &button = registered.button;
                if (!toolbar_button_shown(button, mode, provider.state().extension_mode))
                    continue;
                if (!first_in_row)
                    ImGui::SameLine();
                first_in_row = false;
                ImGui::PushID(&registered);
                if (draw_toolbar_button(button.icon, button.label.c_str(), button.tooltip.c_str()) && button.action)
                {
                    ext::ExtGuiContext context(provider, handle, registered.extension);
                    button.action(context);
                }
                ImGui::PopID();
            }
        }

        // Extensions' shortcuts - while the design view has the keyboard
        // (see forward_keyboard_input's `active`).
        void dispatch_extension_keys(GuiProvider &provider, LeHandle *handle)
        {
            const ImGuiIO &io = ImGui::GetIO();
            for (const ExtensionKeyBinding &registered : extension_key_bindings())
            {
                const ext::GuiKeyBinding &binding = registered.binding;
                if (key_binding_live(binding, provider.state().extension_mode) && ImGui::IsKeyPressed(binding.key, false) && io.KeyCtrl == binding.ctrl &&
                    io.KeyShift == binding.shift && io.KeyAlt == binding.alt && binding.action)
                {
                    ext::ExtGuiContext context(provider, handle, registered.extension);
                    binding.action(context);
                }
            }
        }

        // Every panel but the design view, core ones first, then each
        // extension's windows in registration order.
        PanelList make_panels(GuiProvider &provider, LeHandle *handle)
        {
            PanelList panels;
            panels.add({kBrowserWindowTitle, kBrowserWindowTitle, DockSlot::LEFT,
                        [&provider, browser = std::make_shared<LibraryBrowser>()] { browser->draw(provider); }});
            panels.add({kPropertiesWindowTitle, kPropertiesWindowTitle, DockSlot::RIGHT, [&provider] { draw_property_viewer(provider); }});
            panels.add({kLayersWindowTitle, kLayersWindowTitle, DockSlot::RIGHT, [&provider] { draw_layer_manager(provider); }});
            panels.add({kSettingsWindowTitle, kSettingsWindowTitle, DockSlot::RIGHT, [&provider, handle] {
                            draw_settings_panel(provider, [&provider, handle] { draw_extension_settings(provider, handle); });
                        }});
            // The current mode's instructions, below the Browser.
            panels.add({kInfoWindowTitle, kInfoWindowTitle, DockSlot::LEFT_BOTTOM, [&provider] { draw_info_panel(provider); }});
            panels.add({kReportsWindowTitle, kReportsWindowTitle, DockSlot::BOTTOM,
                        [&provider, reports = std::make_shared<ReportsPanel>()] { reports->draw(provider); }, false});
            // Beside the design view; opened by what is shown in it.
            panels.add({kSchematicWindowTitle, kSchematicWindowTitle, DockSlot::CENTER,
                        [&provider, schematic = std::make_shared<SchematicPanel>()] { schematic->draw(provider); }, false});
            for (const ExtensionWindow &registered : extension_windows())
            {
                const ext::GuiWindow &window = registered.window;
                panels.add({window.title, "ext." + registered.extension + "." + window.title, dock_slot(window.dock),
                            [&provider, handle, &registered]
                            {
                                ext::ExtGuiContext context(provider, handle, registered.extension);
                                registered.window.draw(context);
                            },
                            window.open_by_default});
            }
            return panels;
        }

        const std::vector<std::string> kDbFilters = {"Layout Engine databases (*.led)", "*.led", "All files", "*"};

        // File > Open/Save/Save As: reads and writes go through queued Tcl
        // commands, like the console's (DesignSaver for the saves). File >
        // Exit sets exit_chosen for the frame loop to act on.
        struct DbFileMenu
        {
            FileDialog open_dialog;
            DesignSaver saver{false};
            bool exit_chosen = false;

            void draw(GuiProvider &provider)
            {
                if (ImGui::BeginMenu("File"))
                {
                    const bool empty = provider.database_is_empty();
                    const std::string path = provider.db_path();
                    ImGui::BeginDisabled(open_dialog.active() || saver.busy());
                    if (ImGui::MenuItem("Open...", nullptr, false, empty))
                        open_dialog.start(FileDialog::Mode::OPEN, "Open design", path, kDbFilters);
                    if (!empty && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Open loads into an empty session - start a new le_shell to open another design");
                    if (ImGui::MenuItem("Save", nullptr, false, !empty))
                        saver.save(provider);
                    if (!path.empty() && ImGui::IsItemHovered())
                        ImGui::SetTooltip("Save to %s", path.c_str());
                    if (ImGui::MenuItem("Save As...", nullptr, false, !empty))
                        saver.save_as(provider);
                    ImGui::EndDisabled();
                    ImGui::Separator();
                    if (ImGui::MenuItem("Exit"))
                        exit_chosen = true;
                    ImGui::EndMenu();
                }
            }

            void poll(GuiProvider &provider)
            {
                if (const std::optional<std::string> path = open_dialog.poll())
                    provider.read_db(*path);
                saver.draw(provider);
            }
        };

        // The main menu bar: File opens and saves the design; Window
        // toggles every panel; Extensions has a submenu of items per
        // extension.
        void draw_main_menu_bar(GuiProvider &provider, LeHandle *handle, PanelList &panels, DbFileMenu &file_menu)
        {
            if (!ImGui::BeginMainMenuBar())
                return;
            file_menu.draw(provider);
            if (ImGui::BeginMenu("Window"))
            {
                panels.draw_window_menu_items();
                ImGui::Separator();
                if (ImGui::MenuItem("Reset window layout"))
                    provider.request_window_layout_reset();
                ImGui::EndMenu();
            }
            // One submenu per extension, so several extensions' items stay apart.
            if (ImGui::BeginMenu("Extensions"))
            {
                const std::vector<ExtensionMenu> menus = extension_menus();
                if (menus.empty())
                    ImGui::MenuItem("No extension menu items", nullptr, false, false);
                for (const ExtensionMenu &menu : menus)
                {
                    if (!ImGui::BeginMenu(menu.extension.c_str()))
                        continue;
                    for (const ext::GuiMenuItem *item : menu.items)
                        if (ImGui::MenuItem(item->label.c_str()))
                        {
                            ext::ExtGuiContext context(provider, handle, menu.extension);
                            item->action(context);
                        }
                    ImGui::EndMenu();
                }
                ImGui::EndMenu();
            }
            ImGui::EndMainMenuBar();
        }

        // How the window is closing.
        enum class CloseChoice
        {
            NONE,
            CLOSE_WINDOW, // le_shell keeps running; show_gui reopens it
            EXIT,         // exit le_shell
        };

        // request_exit's status; written before g_exit_requested is set.
        std::atomic<int> g_exit_status{0};
        std::atomic<bool> g_exit_requested{false};

        bool exit_requested()
        {
            return g_exit_requested.load(std::memory_order_acquire);
        }

        ExitHandler &exit_handler()
        {
            static ExitHandler handler = []
            {
                std::fflush(nullptr);
                std::_Exit(0);
            };
            return handler;
        }

        // The window's close button opens this instead of closing: close
        // just the window, exit le_shell, or cancel - listing anything
        // unsaved (the design since its last write_db or read_db, the
        // settings since their last save/load) first, with a shortcut to
        // save the settings. File > Exit opens it `exit_only`, without the
        // choice to close just the window, and only when something is unsaved.
        void draw_close_dialog(GuiProvider &provider, bool &open_requested, bool exit_only, CloseChoice &choice, DesignSaver &saver)
        {
            const char *kTitle = exit_only ? "Exit Layout Engine###close_dialog" : "Close Layout Engine###close_dialog";
            if (open_requested)
            {
                ImGui::OpenPopup(kTitle);
                open_requested = false;
            }
            const ImGuiViewport *viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
                return;

            const bool design = provider.has_unsaved_design();
            const bool settings = provider.has_unsaved_settings();
            if (design || settings)
            {
                ImGui::TextUnformatted("Unsaved changes:");
                if (design)
                    ImGui::BulletText(provider.db_path().empty()
                                          ? "The design hasn't been saved -\nsave it with File > Save As, or write_db."
                                          : "The design has edits that haven't been saved.");
                if (settings)
                    ImGui::BulletText("Settings have changed since they were last saved.");
                ImGui::Spacing();
            }
            if (!exit_only)
            {
                ImGui::TextUnformatted("Close just the window (le_shell keeps running in the\nterminal, show_gui reopens it), or exit le_shell?");
                ImGui::Spacing();
            }

            if (design)
            {
                ImGui::BeginDisabled(saver.busy());
                if (!provider.db_path().empty())
                {
                    if (ImGui::Button("Save design"))
                        saver.save(provider);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Save to %s", provider.db_path().c_str());
                    ImGui::SameLine();
                }
                if (ImGui::Button("Save design as..."))
                    saver.save_as(provider);
                ImGui::EndDisabled();
                ImGui::SameLine();
            }
            if (settings)
            {
                if (ImGui::Button("Save settings"))
                    provider.save_settings_now();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Save to %s", default_settings_path().c_str());
                ImGui::SameLine();
            }
            if (!exit_only)
            {
                if (ImGui::Button("Close window"))
                {
                    choice = CloseChoice::CLOSE_WINDOW;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
            }
            if (ImGui::Button(design || settings ? "Exit without saving" : "Exit le_shell"))
            {
                choice = CloseChoice::EXIT;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if ((ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) && !saver.busy())
                ImGui::CloseCurrentPopup();
            if (!saver.status().empty())
                ImGui::TextDisabled("%s", saver.status().c_str());
            // Inside this popup, so its file dialog and overwrite question open on top.
            saver.draw(provider);
            ImGui::EndPopup();
        }

        void draw_child_edge(ImGuiDir side)
        {
            constexpr ImU32 kEdgeColor = IM_COL32(80, 80, 80, 255);
            ImDrawList *draw_list = ImGui::GetWindowDrawList();
            const ImVec2 min = ImGui::GetWindowPos();
            const ImVec2 max(min.x + ImGui::GetWindowSize().x, min.y + ImGui::GetWindowSize().y);
            draw_list->PushClipRect(min, max, false);
            if (side == ImGuiDir_Right)
                draw_list->AddLine(ImVec2(max.x - 0.5f, min.y), ImVec2(max.x - 0.5f, max.y), kEdgeColor);
            else
                draw_list->AddLine(ImVec2(min.x, max.y - 0.5f), ImVec2(max.x, max.y - 0.5f), kEdgeColor);
            draw_list->PopClipRect();
        }

        // Draws the always-present, fullscreen invisible host window +
        // dockspace every frame (cheap - ImGui's own recommended
        // "DockSpace over main viewport" pattern, see imgui_demo.cpp's
        // ShowExampleAppDockSpace), and - only when there's no saved
        // layout to restore (window_layout.ini), or on "Reset window
        // layout" - programmatically splits it into a left/center/right
        // layout, each panel in its DockSlot: Browser above Info on the
        // left, the design view in the center, Properties/Layers/Settings
        // tabs on the right, and a bottom strip only if a panel asks for
        // one (the Tcl console is le_shell's own terminal, not a panel).
        // `dockspace_built` is owned by (and reset
        // once per) open_and_run_window's own window-open/close cycle,
        // not a function-static - a fresh ImGui context (and so a fresh,
        // empty dock layout) is created every time show_gui reopens the
        // window, so the split has to be rebuilt every time too.
        // Returns true on exactly the one frame that (re)built the split
        // (dockspace_built's own false->true transition) - see the
        // "Layout" panel's own viewport-size-setting code below (its
        // caller) for why that one frame's own ImGui::GetContentRegionAvail()
        // reading needs to be distrusted rather than acted on: a
        // freshly-split dock node's own child windows don't actually
        // report their final, corrected size until the *following*
        // frame (a well-known one-frame lag in ImGui's own docking
        // system for newly created nodes) - "Layout" still reports the
        // *whole* dockspace's own width on this frame, not yet the
        // ~50% split width, since "Browser"/"Properties" haven't been
        // drawn (and so haven't claimed their own share of it) yet
        // either.
        bool draw_dockspace_and_default_layout(bool &dockspace_built, const PanelList &panels, bool first_frame)
        {
            const ImGuiViewport *viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
            ImGui::SetNextWindowViewport(viewport->ID);

            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::Begin(
                "DockSpaceHost", nullptr,
                ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                    ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground);
            ImGui::PopStyleVar(3);

            const ImGuiID dockspace_id = ImGui::GetID("MainDockSpace");
            const bool just_built = !dockspace_built;
            if (just_built)
            {
                dockspace_built = true;
                ImGui::DockBuilderRemoveNode(dockspace_id);
                ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(dockspace_id, viewport->WorkSize);

                ImGuiID center_id = dockspace_id;
                ImGuiID left_id = ImGui::DockBuilderSplitNode(center_id, ImGuiDir_Left, 0.22f, nullptr, &center_id);
                const ImGuiID right_id = ImGui::DockBuilderSplitNode(center_id, ImGuiDir_Right, 0.28f, nullptr, &center_id);
                // The Info panel gets its own strip along the bottom of the
                // left sidebar, below the Browser.
                const ImGuiID left_bottom_id = ImGui::DockBuilderSplitNode(left_id, ImGuiDir_Down, 0.15f, nullptr, &left_id);
                const ImGuiID bottom_id = panels.any_in(DockSlot::BOTTOM)
                                              ? ImGui::DockBuilderSplitNode(center_id, ImGuiDir_Down, 0.25f, nullptr, &center_id)
                                              : center_id;

                // Panels sharing a node show as its tabs, each still
                // draggable out to its own split (a BeginTabBar inside one
                // window couldn't be).
                for (const Panel &panel : panels.panels())
                {
                    ImGuiID node = right_id;
                    switch (panel.slot)
                    {
                    case DockSlot::LEFT:
                        node = left_id;
                        break;
                    case DockSlot::LEFT_BOTTOM:
                        node = left_bottom_id;
                        break;
                    case DockSlot::RIGHT:
                        node = right_id;
                        break;
                    case DockSlot::BOTTOM:
                        node = bottom_id;
                        break;
                    case DockSlot::CENTER:
                        node = center_id;
                        break;
                    }
                    ImGui::DockBuilderDockWindow(panel.imgui_name().c_str(), node);
                }
                ImGui::DockBuilderDockWindow(kLayoutWindowTitle, center_id);
                ImGui::DockBuilderFinish(dockspace_id);
            }
            else if (first_frame)
                panels.dock_panels_missing_from_saved_layout(kLayoutWindowTitle);
            ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
            ImGui::End();
            return just_built;
        }

        // Creates one window, runs its own frame loop until closed, then
        // tears everything back down - GLFW's own top-level state
        // (glfwInit, called once by run_main_thread_loop) stays alive
        // across repeated open/close cycles, only this window's own
        // GLFWwindow/GL context/ImGui context/texture are per-cycle.
        // Returns true if the user chose to exit le_shell (the close dialog's
        // "Exit" - see draw_close_dialog), false if just the window closed.
        bool open_and_run_window(LeHandle *handle)
        {
            // The single point of contact between this whole module and
            // the API/LeHandle for the rest of this window's own session -
            // see gui_provider.hpp's own doc comment. Constructed once
            // here, refreshed once per frame in the main loop below
            // (right where is_rendering is read), passed to every
            // component as GuiProvider& instead of the raw handle.
            GuiProvider provider(handle);
            PanelList panels = make_panels(provider, handle);
            DbFileMenu file_menu;
            DesignSaver close_saver{true};

            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
            glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
            glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GLFW_TRUE);
            GLFWwindow *window = glfwCreateWindow(1280, 800, "Layout Engine", nullptr, nullptr);
            if (!window)
            {
                std::fprintf(stderr, "gui: glfwCreateWindow failed\n");
                return false;
            }
            glfwMakeContextCurrent(window);
            glfwSwapInterval(1);

            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            set_imgui_style_metrics();
            size_t applied_theme = 0;
            apply_theme_colors(ImGui::GetStyle(), le::kThemes[applied_theme]);
            ImGuiIO &io = ImGui::GetIO();
            // Deliberately NOT ImGuiConfigFlags_NavEnableKeyboard - this
            // app has its own complete keyboard-shortcut system
            // (forward_keyboard_input/kKeyMappings below, arrow keys
            // included - Key::PAN_LEFT/_RIGHT/_UP/_DOWN), and nothing
            // here is built to be Tab/arrow-navigated as ImGui widgets.
            // With that flag on, Dear ImGui's own keyboard nav consumes
            // the same arrow keys to move focus between windows/child
            // panels instead (drawing its own blue nav-highlight border
            // around whichever one it just focused) - a real reported
            // bug (arrow-key panning in the Layout view kept stealing
            // focus to the mode_toolbar_row child), not a hypothetical
            // conflict. Text fields (InputInt, etc.) still get normal
            // arrow-key cursor movement regardless of this flag - that's
            // ImGui's ordinary text-editing behavior, unrelated to Nav.
            io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
            // The layout is persisted to
            // ~/.layout_engine/window_layout.ini (window_layout_path) rather
            // than ImGui's default "imgui.ini" in whatever directory
            // le_shell was run from. `ini_path` outlives the ImGui context
            // (both end with this function). With no HOME, nothing is saved
            // and every window opens with the default layout.
            const std::string ini_path = window_layout_path();
            IniState ini_state{window, &panels};
            if (!ini_path.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(ini_path).parent_path(), ec);
                io.IniFilename = ini_path.c_str();
                add_layout_engine_settings_handler(&ini_state);
            }
            else
                io.IniFilename = nullptr;

            // Text font: Quicksand (assets/fonts/, also bundled under
            // fonts/ beside the executable), falling back to ImGui's
            // built-in ProggyClean. The Blend2D layout view has its own
            // font (default_blend2d_font_face()).
            // Every font has to be added before ImGui_ImplOpenGL3_Init
            // below, which builds/uploads the atlas texture from whatever's
            // in it at that point. Icons aren't fonts: components/icon.hpp
            // draws them as vector paths.
            const std::string text_font_path = resolve_font_path(LE_FONT_DIR "/Quicksand-Medium.ttf", "fonts/Quicksand-Medium.ttf",
                                                                 "using ImGui's built-in font");
            ImFont *text_font = nullptr;
            if (!text_font_path.empty())
                text_font = io.Fonts->AddFontFromFileTTF(text_font_path.c_str(), 16.0f);
            if (text_font == nullptr)
            {
                ImFontConfig default_font_config;
                default_font_config.SizePixels = 13.0f;
                io.Fonts->AddFontDefault(&default_font_config);
            }
            add_extension_fonts(io.Fonts);

            ImGui_ImplGlfw_InitForOpenGL(window, true);
            ImGui_ImplOpenGL3_Init("#version 150");

            GLuint texture_id = 0;
            glGenTextures(1, &texture_id);
            glBindTexture(GL_TEXTURE_2D, texture_id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            int uploaded_width = 0;
            int uploaded_height = 0;

            // The render thread below is deliberately *not* started here -
            // it isn't spawned until the main loop has computed a real,
            // dock-panel-aware viewport size (see dock_layout_just_built
            // below), so its very first render already has the correct
            // size. That avoids a potentially multi-second cold rasterize
            // on a guessed size about to be superseded once docking's own
            // geometry settles a frame or two later.
            int last_viewport_width = 0;
            int last_viewport_height = 0;
            // Dragging a dock splitter
            // (resizing a sidebar) changes this panel's own content
            // region *every single frame* for the whole drag, and acting
            // on each one immediately would mean a full synchronous
            // rasterize per frame (set_viewport_size's own cost - a
            // real design can take seconds cold),
            // stalling the drag itself rather than just following it.
            // pending_viewport_width/height/pending_viewport_change_time
            // debounce this: a still-changing size keeps resetting the
            // timer (see the main loop's own viewport-size block below)
            // and is never applied until it's held steady for
            // kResizeDebounceSeconds - i.e. "wait until the resize is
            // finished", not react to every intermediate frame of it.
            int pending_viewport_width = 0;
            int pending_viewport_height = 0;
            double pending_viewport_change_time = 0.0;
            // A saved layout is restored by ImGui itself on the
            // first NewFrame - don't build the default split over it.
            bool dockspace_built = has_saved_dock_layout(ini_path);
            bool first_frame = true;
            ActiveGesture gesture = ActiveGesture::kNone;
            ExtensionModeInput extension_mode_input;

            RenderMailbox mailbox;
            std::atomic<bool> stop_render_thread{false};
            std::thread render_thread;
            uint64_t displayed_generation = 0;
            bool have_content = false;
            // glfwGetTime() when the running Tcl command was first seen; < 0
            // while none is running.
            double command_started_at = -1.0;
            double render_started_at = -1.0;

            // The close button asks
            // (draw_close_dialog) rather than closing; close_gui closes
            // without asking. A close_gui made while no window was open is
            // dropped here, not left to close this one.
            bool close_dialog_requested = false;
            bool close_dialog_exit_only = false;
            CloseChoice close_choice = CloseChoice::NONE;
            const SessionRequests requests(handle);
            requests.take_close_gui_request();
            for (;;)
            {
                if (requests.take_close_gui_request() || exit_requested())
                    close_choice = CloseChoice::CLOSE_WINDOW;
                if (close_choice != CloseChoice::NONE)
                    break;
                if (glfwWindowShouldClose(window))
                {
                    glfwSetWindowShouldClose(window, GLFW_FALSE);
                    close_dialog_requested = true;
                    close_dialog_exit_only = false;
                }

                // glfwWaitEventsTimeout, not glfwPollEvents (see
                // kMainLoopIdleWaitSeconds's own doc comment) - blocks
                // until a real input event wakes it (same responsiveness
                // as PollEvents for actual interaction) instead of
                // returning immediately and letting the loop below
                // free-spin a full redraw with nothing to actually
                // redraw.
                glfwWaitEventsTimeout(kMainLoopIdleWaitSeconds);

                int fb_width = 0;
                int fb_height = 0;
                glfwGetFramebufferSize(window, &fb_width, &fb_height);
                int win_width = 0;
                int win_height = 0;
                glfwGetWindowSize(window, &win_width, &win_height);
                if (win_width < 1)
                    win_width = 1;
                if (win_height < 1)
                    win_height = 1;
                // Framebuffer pixels per logical/window point (a HiDPI/
                // Retina ratio) - uniform across the whole window
                // regardless of how docking splits it into panels, so
                // this stays derived from the *whole* window's own
                // logical/framebuffer size, unlike the design view's own
                // pixel dimensions below (which now depend on however
                // large the user has left the "Layout" dock panel).
                const float scale_x = static_cast<float>(fb_width) / static_cast<float>(win_width);
                const float scale_y = static_cast<float>(fb_height) / static_cast<float>(win_height);

                ImGui_ImplOpenGL3_NewFrame();
                ImGui_ImplGlfw_NewFrame();
                ImGui::NewFrame();

                // is_rendering is lock-free (Renderer::is_rendering), read
                // first by refresh() and used raw - never debounced - for
                // every gating decision below. A render holds the session's
                // lock shared for its whole duration, so anything taking it
                // exclusively (input forwarding, set_viewport_size) while a
                // render runs blocks this thread until it finishes, freezing
                // the whole window, drag and resize included. refresh()'s
                // own ReadView is shared, so it doesn't wait on a render.
                //
                // Not debounced: on the first frame of a slow render a
                // debounced value would still be false, so that frame would
                // take the lock anyway and block for the whole render.
                provider.refresh();
                const bool is_rendering = provider.state().is_rendering;
                if (provider.state().settings.theme != applied_theme)
                {
                    applied_theme = provider.state().settings.theme;
                    apply_theme_colors(ImGui::GetStyle(), le::kThemes[applied_theme]);
                }

                // show_loading_overlay - whether to draw the spinner/
                // "Loading design..." text: only once a render has run for
                // kBusyIndicatorDelaySeconds. Every mouse move renders
                // (the cursor box and other overlays), taking a few ms, and
                // showing each of those would flicker the spinner while
                // the mouse moves.
                // A Tcl command holds renders until it ends
                // (begin_command), so without this the view would sit
                // still with no feedback; it gets the same overlay,
                // labelled "running...".
                const double now = glfwGetTime();
                if (!is_rendering)
                    render_started_at = -1.0;
                else if (render_started_at < 0.0)
                    render_started_at = now;
                const bool show_rendering = is_rendering && now - render_started_at >= kBusyIndicatorDelaySeconds;
                const bool is_command_running = provider.state().is_command_running;
                if (!is_command_running)
                    command_started_at = -1.0;
                else if (command_started_at < 0.0)
                    command_started_at = now;
                const bool show_running = is_command_running && now - command_started_at >= kBusyIndicatorDelaySeconds;
                const bool show_loading_overlay = show_rendering || show_running;

                // Input isn't forwarded to the handle while a command runs
                // either: a click would otherwise select or Move
                // mid-command, inside that command's undo step.
                const bool input_blocked = is_rendering || is_command_running;

                // Set once the layout
                // view's own hover state is known (forward_mouse_input,
                // below, only runs once the image is actually drawn);
                // forward_keyboard_input is called unconditionally after
                // that, once per frame, using whatever this ends up as.
                bool layout_view_hovered = false;
                bool escape_consumed = false; // see forward_keyboard_input

                // The Settings panel's "Reset window layout" -
                // rebuild the default split this frame.
                if (provider.take_window_layout_reset_request())
                    dockspace_built = false;
                // The first frame of a restored layout gets the same
                // one-frame distrust as a freshly built one (see
                // draw_dockspace_and_default_layout's own comment).
                draw_main_menu_bar(provider, handle, panels, file_menu);
                file_menu.poll(provider);
                if (std::exchange(file_menu.exit_chosen, false))
                {
                    if (provider.has_unsaved_changes())
                    {
                        close_dialog_requested = true;
                        close_dialog_exit_only = true;
                    }
                    else
                        close_choice = CloseChoice::EXIT;
                }
                const bool dock_layout_just_built = draw_dockspace_and_default_layout(dockspace_built, panels, first_frame) || first_frame;
                first_frame = false;

                // Every panel but the design view - make_panels. Drawn
                // unconditionally, even mid-render: the panels' le_* calls
                // take the handle's lock shared, so they run alongside a
                // render instead of going blank or blocking behind it.
                Panel *const schematic = panels.find(kSchematicWindowTitle);
                if (provider.take_schematic_window_request())
                    schematic->open = schematic->to_front = true;
                panels.draw();
                if (!schematic->open)
                    provider.set_schematic_in_front(false);

                // Zero window padding - the design view/status bar sizing
                // below budgets against its own content region's *full*
                // width/height, not that region minus whatever the
                // default ~8px WindowPadding would otherwise eat into on
                // every edge; without this, the image + status bar
                // together overflow their own true bottom/right edges by
                // exactly that padding amount, clipping the status bar
                // row's own text there. ModeSelector/ModeToolbar below
                // push their own, real padding back in just for
                // themselves (BeginChild captures whatever WindowPadding
                // is active *at the moment it's called*, not
                // retroactively - safe to toggle around each one).
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                // The Layout/Abstract design view always renders on pure
                // black, regardless of the current ImGui theme (unlike
                // every other dock panel, which follows
                // the theme's WindowBg/ChildBg) -
                // an explicit user request, not derived from the
                // rendered design content itself (which already draws
                // its own background via the pipelines module,
                // independent of this). Pushed once here, popped once
                // after this panel's own End() below - both
                // ModeSelector's/ModeToolbar's BeginChild calls and the
                // "no design loaded yet" fallback area all read the same
                // pushed color, since ImGui resolves style colors
                // dynamically against whatever's on top of this stack at
                // the moment each is drawn, not a value captured once at
                // push time.
                ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
                ImGui::Begin(kLayoutWindowTitle, nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
                    provider.set_schematic_in_front(false);

                const ImVec2 full_panel_avail = ImGui::GetContentRegionAvail();
                const float full_panel_height = full_panel_avail.y > 1.0f ? full_panel_avail.y : 1.0f;

                // ModeSelector (mode_selector.hpp) - a fixed-width column
                // to the left of everything else (Row(ModeSelector,
                // Column(ModeToolbar, design view, StatusBar))): it's a
                // plain child of this same "Layout" panel, not a separate
                // dock panel of its own,
                // so it moves/resizes with the design view rather than
                // being independently dockable like Browser/Properties/
                // Layers.
                // 64 = mode_selector.cpp's own 48px-wide labeled icon
                // buttons plus this child's 8px WindowPadding on each side.
                constexpr float kModeSelectorWidth = 64.0f;
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
                // ImGuiChildFlags_AlwaysUseWindowPadding - a borderless
                // BeginChild ignores the pushed WindowPadding entirely by
                // default (Dear ImGui's own documented behavior: "no
                // padding by default for non-bordered child windows"),
                // so without this flag the pushed (8,8) above was a
                // no-op - content region was the full 64px column width,
                // and the 48px button (flush against the child's own
                // top-left origin) left all 16px of slack on the right
                // instead of split 8/8 either side. A real reported bug
                // (asymmetric padding), not cosmetic preference.
                ImGui::BeginChild("mode_selector_column", ImVec2(kModeSelectorWidth, full_panel_height), ImGuiChildFlags_AlwaysUseWindowPadding);
                // Called unconditionally - draw_mode_selector's own
                // mode() call is std::shared_lock now (panels.draw()'s
                // own comment further up).
                draw_mode_selector(provider);
                draw_child_edge(ImGuiDir_Right);
                ImGui::EndChild();
                ImGui::PopStyleVar();

                ImGui::SameLine();

                // Everything else - ModeToolbar, the design view, and
                // the status bar - shares the remaining width, stacked
                // in one child so panel_width/panel_height below are
                // this child's own content region, not the whole
                // "Layout" panel's (which still includes ModeSelector's
                // own column).
                ImGui::BeginChild("layout_content_column", ImVec2(0.0f, full_panel_height));

                // ModeToolbar (mode_toolbar.hpp) - a fixed-height row
                // above the design view, same "plain child, not its own
                // dock panel" reasoning as ModeSelector above.
                // mode_toolbar.cpp's labeled icon buttons plus this
                // child's 8px WindowPadding on each side.
                constexpr float kModeToolbarHeight = kLabeledIconButtonHeight + 16.0f;
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f));
                // See mode_selector_column's own comment above -
                // ImGuiChildFlags_AlwaysUseWindowPadding is needed here
                // for the same reason (the pushed (8,8) is otherwise a
                // no-op for this borderless child too, leaving its
                // buttons flush against the top edge instead of centered
                // top/bottom).
                ImGui::BeginChild("mode_toolbar_row", ImVec2(0.0f, kModeToolbarHeight), ImGuiChildFlags_AlwaysUseWindowPadding);
                // Called unconditionally - draw_mode_toolbar's own
                // mode()/move_armed calls are std::shared_lock
                // now (panels.draw()'s comment further up).
                draw_mode_toolbar(provider, [&provider, handle] { draw_extension_toolbar_buttons(provider, handle); });
                draw_child_edge(ImGuiDir_Down);
                ImGui::EndChild();
                ImGui::PopStyleVar();

                // This panel's own content area, in logical/window
                // points - however large docking has left it (the user
                // can resize/rearrange the left/right sidebars freely)
                // and now also ModeSelector/ModeToolbar's own fixed
                // sizes above - not the whole GLFW window - converted to
                // framebuffer pixels via scale_x/scale_y for
                // set_viewport_size, which (like every other le_*
                // pixel-space call) works in real framebuffer pixels,
                // not logical points.
                const ImVec2 panel_avail = ImGui::GetContentRegionAvail();
                const float panel_width = panel_avail.x > 1.0f ? panel_avail.x : 1.0f;
                const float panel_height = panel_avail.y > 1.0f ? panel_avail.y : 1.0f;
                const float status_bar_space = status_bar_height();
                const float image_win_height =
                    (panel_height - status_bar_space) > 1.0f ? panel_height - status_bar_space : 1.0f;
                const int viewport_width =
                    static_cast<int>(panel_width * scale_x + 0.5f) > 0
                        ? static_cast<int>(panel_width * scale_x + 0.5f)
                        : 1;
                const int viewport_height =
                    static_cast<int>(image_win_height * scale_y + 0.5f) > 0
                        ? static_cast<int>(image_win_height * scale_y + 0.5f)
                        : 1;

                // dock_layout_just_built: skip acting on this frame's own
                // size (draw_dockspace_and_default_layout's own doc
                // comment on why panel_avail can't be trusted yet on
                // this one frame) - real cost, not just cosmetic: this
                // handle's render pipeline does a full synchronous
                // rasterize of whatever's currently loaded on every
                // viewport-size change (a real design can take seconds
                // cold), so acting on a known-wrong
                // width here would burn a real render on a size that's
                // about to be thrown away one frame later anyway.
                if (!dock_layout_just_built &&
                    (viewport_width != last_viewport_width || viewport_height != last_viewport_height))
                {
                    // Debounced (see
                    // pending_viewport_width's own declaration comment
                    // above), except for the very first-ever apply (the
                    // render thread hasn't started yet - this is initial
                    // sizing right after the dock layout settled, not a
                    // user drag, and the render thread's own startup is
                    // itself gated on a real size being applied at least
                    // once - see its own declaration comment).
                    const bool is_first_ever_apply = !render_thread.joinable();
                    if (viewport_width != pending_viewport_width || viewport_height != pending_viewport_height)
                    {
                        pending_viewport_width = viewport_width;
                        pending_viewport_height = viewport_height;
                        pending_viewport_change_time = glfwGetTime();
                    }
                    constexpr double kResizeDebounceSeconds = 0.15;
                    // !is_rendering - set_viewport_size is
                    // handle->mutex_-locked (see this frame's own
                    // is_rendering doc comment further up), so a resize
                    // that lands while a render is in flight (the render
                    // thread's, or a Tcl dump_png's) is deferred:
                    // viewport_width/height stay != last_viewport_width/
                    // height, so this whole block is simply retried next
                    // frame until the render finishes.
                    if (!is_rendering &&
                        (is_first_ever_apply || (glfwGetTime() - pending_viewport_change_time) >= kResizeDebounceSeconds))
                    {
                        provider.set_viewport_size(viewport_width, viewport_height);
                        last_viewport_width = viewport_width;
                        last_viewport_height = viewport_height;
                        if (is_first_ever_apply)
                        {
                            render_thread = std::thread(render_thread_loop, handle, std::ref(mailbox), std::ref(stop_render_thread));
                        }
                    }
                }

                // Only upload a new GL texture when the background render
                // thread has actually published something newer than what
                // this thread last showed - the common case at idle (mouse
                // not moving, nothing changed) is "nothing new", so this
                // just keeps redrawing the already-uploaded texture rather
                // than re-uploading identical bytes every frame. Holding
                // mailbox.mutex for the GL upload itself (not just the
                // copy) is deliberate and cheap - a few MB at most, and it
                // keeps this simple (no extra local copy) since the render
                // thread only re-takes the lock briefly, once per its own
                // iteration, not for the whole render.
                {
                    std::lock_guard<std::mutex> lock(mailbox.mutex);
                    if (mailbox.generation != displayed_generation && !mailbox.pixels.empty())
                    {
                        glBindTexture(GL_TEXTURE_2D, texture_id);
                        glPixelStorei(GL_UNPACK_ROW_LENGTH, static_cast<GLint>(mailbox.row_bytes / 4));
                        if (mailbox.width != uploaded_width || mailbox.height != uploaded_height)
                        {
                            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, mailbox.width, mailbox.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, mailbox.pixels.data());
                            uploaded_width = mailbox.width;
                            uploaded_height = mailbox.height;
                        }
                        else
                        {
                            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, mailbox.width, mailbox.height, GL_RGBA, GL_UNSIGNED_BYTE, mailbox.pixels.data());
                        }
                        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                        displayed_generation = mailbox.generation;
                        have_content = true;
                    }
                }

                // is_rendering (the spinner signal, Renderer::is_rendering)
                // covers the very first, potentially multi-second cold
                // render just as much as any later one - computed once,
                // up at the top of this frame (this function's own
                // is_rendering doc comment there), so both branches
                // below (and the cursor override further down) agree on
                // it instead of only the have_content branch ever
                // noticing it, which was the original reported bug: a
                // large DEF's own first render gave zero feedback (no
                // "rendering..." text - that only ever fired once
                // have_content was already true, which is exactly what
                // the first cold render hasn't finished yet) and the
                // static "No design loaded yet" text stayed up the
                // whole time, actively suggesting nothing was happening.
                bool over_layout_content = false;
                // Captured before drawing the Image/Dummy below, not a
                // fixed (8,8) window-relative offset - this panel can
                // now sit anywhere within the GLFW window (docking, not
                // always the top-left corner). Used both for the corner
                // "rendering..." text (image_screen_pos-relative) and,
                // further down, to compute the spinner's own fixed
                // center position - see that block's own comment for why
                // it no longer follows the mouse.
                const ImVec2 content_screen_pos = ImGui::GetCursorScreenPos();

                if (have_content)
                {
                    const ImVec2 &image_screen_pos = content_screen_pos;
                    ImGui::Image(
                        static_cast<ImTextureID>(static_cast<intptr_t>(texture_id)),
                        ImVec2(panel_width, image_win_height));
                    // forward_mouse_input is handle->mutex_-locked
                    // (set_mouse_position/mouse_down/up/...) - see
                    // this frame's own is_rendering doc comment further
                    // up. IsItemHovered() alone needs no handle call, so
                    // hover (and therefore the spinner/hidden-cursor
                    // block further down) still works correctly while a
                    // render is in flight, just without forwarding to
                    // the backend that frame. The same while a command runs
                    // (input_blocked).
                    // An extension mode's handlers need the session only
                    // shared (a ReadView to convert pixels; their edits are
                    // queued Tcl commands), so they run during a render too
                    // and a click isn't lost to one - but not while a command
                    // holds it exclusively.
                    ExtensionModeInput::Result extension_input;
                    if (!is_command_running)
                    {
                        extension_input = extension_mode_input.frame(provider, handle, provider.state().extension_mode,
                                                                     read_design_view_input(scale_x, scale_y),
                                                                     [&provider](int32_t x, int32_t y)
                                                                     {
                                                                         const auto [dbu, um] = provider.design_point(x, y);
                                                                         return DesignPoint{dbu, um};
                                                                     });
                        escape_consumed = escape_consumed || extension_input.escape_consumed;
                    }
                    if (input_blocked)
                    {
                        over_layout_content = ImGui::IsItemHovered();
                    }
                    else
                    {
                        layout_view_hovered = forward_mouse_input(provider, gesture, scale_x, scale_y, escape_consumed, extension_input.takes_left_button);
                        over_layout_content = layout_view_hovered;

                        // With Resize armed, a resize cursor over a
                        // selected shape's
                        // grabbable edge/segment, pointing the way it moves
                        // (state is refreshed at the top of each frame, so
                        // this trails the mouse by one frame - unnoticeable).
                        if (layout_view_hovered)
                        {
                            switch (provider.state().resize.hover_axis.value_or(ResizeAxis::BOTH))
                            {
                            case ResizeAxis::X:
                                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                                break;
                            case ResizeAxis::Y:
                                ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                                break;
                            case ResizeAxis::BOTH:
                                if (provider.state().resize.hover_axis)
                                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
                                break;
                            }
                            // An extension mode's cursor (GuiMode::cursor, or
                            // what its handlers set).
                            if (extension_input.cursor)
                                ImGui::SetMouseCursor(*extension_input.cursor);
                        }
                    }

                    // A render actually in progress means whatever's
                    // currently displayed may already be stale and a
                    // fresher frame is on its way - a lightweight corner
                    // overlay rather than blocking anything, since the
                    // image above is already the latest *completed*
                    // frame and stays interactive/pannable while a new
                    // one renders. show_loading_overlay (debounced), not
                    // raw is_rendering - purely cosmetic (AddText, no
                    // handle call), so it's safe to smooth over brief
                    // is_rendering blips here even though the same
                    // smoothing is unsafe for the mouse-forwarding
                    // choice just above (see show_loading_overlay's own
                    // declaration comment).
                    if (show_loading_overlay)
                    {
                        ImGui::GetWindowDrawList()->AddText(
                            ImVec2(image_screen_pos.x + 8, image_screen_pos.y + 8),
                            IM_COL32(255, 255, 255, 220), show_running ? "running..." : "rendering...");
                    }
                }
                else
                {
                    // Dummy fills the same reserved area the Image above
                    // would otherwise occupy, so draw_status_bar below
                    // always lands at the same fixed spot at the bottom
                    // of this panel regardless of whether a design is
                    // loaded yet.
                    const float dummy_height = image_win_height > ImGui::GetTextLineHeight()
                        ? image_win_height - ImGui::GetTextLineHeight()
                        : 0.0f;
                    ImGui::Dummy(ImVec2(panel_width, dummy_height));
                    over_layout_content = ImGui::IsItemHovered();
                    if (show_running)
                        ImGui::TextUnformatted("Running a command - the view updates when it finishes...");
                    else if (show_loading_overlay)
                        ImGui::TextUnformatted("Loading design - this can take a while for a large one...");
                    else
                        ImGui::TextUnformatted("No design loaded yet - read_lef/open_design from the console.");
                }

                // Secondary toolbar (secondary_toolbar.hpp) - overlaid on
                // the design view's own top edge, directly under
                // ModeToolbar, rather than a row of its own: see
                // has_secondary_toolbar's own comment for why (showing it
                // must never resize the viewport). Drawn after the Image
                // above, so it's hit-tested on top of it - forward_mouse_input's
                // own IsItemHovered() is false while the mouse is over
                // this child window. The cursor is restored afterwards so
                // draw_status_bar below lands where it always does.
                if (have_content && has_secondary_toolbar(provider))
                {
                    const ImVec2 resume_pos = ImGui::GetCursorScreenPos();
                    ImGui::SetCursorScreenPos(content_screen_pos);
                    // Opaque black, square corners - matches mode_toolbar_row.
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
                    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
                    // AutoResizeY: one 48px line (36px buttons + 6px padding
                    // each side), taller when a snap toolbar wraps a group
                    // onto another line at a narrow width.
                    ImGui::BeginChild("secondary_toolbar_row", ImVec2(panel_width, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY,
                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                    draw_secondary_toolbar(provider);
                    draw_child_edge(ImGuiDir_Down);
                    ImGui::EndChild();
                    ImGui::PopStyleVar(2);
                    ImGui::PopStyleColor();
                    ImGui::SetCursorScreenPos(resume_pos);
                }

                // Drawn at a fixed position - the design view's own
                // center - not at the mouse cursor the way this used to
                // work (ImGui::GetMousePos(), gated on over_layout_content/
                // hover). A real reported bug, not a style choice: the
                // whole point of this spinner is to be the *one* reliable
                // signal a render is in progress (Browser/Properties/
                // Layers/status bar deliberately show nothing themselves
                // now - see panels.draw()'s comment further
                // up), but tying it to mouse hover meant it silently
                // never appeared whenever the mouse wasn't already over
                // the design view - e.g. selecting an object then
                // pressing a keyboard shortcut like fit while the mouse
                // is still sitting over the Properties panel reading
                // that object's properties. No mouse-cursor hiding
                // either, for the same reason - there's no longer a
                // single "the cursor's position" this icon is replacing.
                if (show_loading_overlay)
                {
                    const ImVec2 center(content_screen_pos.x + panel_width * 0.5f, content_screen_pos.y + image_win_height * 0.5f);
                    draw_loading_spinner(ImGui::GetForegroundDrawList(), center, static_cast<float>(glfwGetTime()));
                }

                // !input_blocked - forward_keyboard_input calls
                // key_down/_up/clear_keys, all
                // handle->mutex_-locked (see this frame's own
                // is_rendering doc comment further up); layout_view_hovered
                // already stays false while is_rendering (the
                // have_content block above only sets it in the
                // !is_rendering branch), so skipping the call outright
                // here (rather than just passing `active=false` through)
                // avoids it still calling clear_keys, which is
                // itself just as locked. Whatever was held down when
                // rendering started stays "held" from the backend's own
                // point of view until this resumes running once the
                // render finishes - see forward_keyboard_input's own doc
                // comment for why
                // io.WantTextInput, not io.WantCaptureKeyboard, is the
                // right flag here.
                if (!input_blocked)
                {
                    const bool keyboard_active = layout_view_hovered && !ImGui::GetIO().WantTextInput;
                    forward_keyboard_input(provider, keyboard_active, escape_consumed);
                    if (keyboard_active)
                        dispatch_extension_keys(provider, handle);
                }

                // Called unconditionally - draw_status_bar's own
                // mode()/tooltip/snapped_mouse_position/
                // selection() calls are all std::shared_lock now
                // (panels.draw()'s comment further up).
                draw_status_bar(provider, panel_width);

                ImGui::EndChild(); // layout_content_column

                ImGui::End();
                ImGui::PopStyleColor(2); // ChildBg, WindowBg
                ImGui::PopStyleVar();

                draw_close_dialog(provider, close_dialog_requested, close_dialog_exit_only, close_choice, close_saver);

                ImGui::Render();
                glViewport(0, 0, fb_width, fb_height);
                glClearColor(0.1f, 0.1f, 0.1f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
                ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
                glfwSwapBuffers(window);
            }

            stop_render_thread.store(true, std::memory_order_relaxed);
            // Wakes the render thread out of its own wait_until_needed()
            // block (render_thread_loop's own doc comment) so it notices
            // stop_render_thread above and exits - without this it would
            // simply stay parked there forever if no further mutation ever
            // arrives, since a plain store to a std::atomic<bool> it isn't
            // waiting on can't itself wake it. A safe no-op if the render
            // thread was never even started (a window closed within its
            // very first couple of frames - render_thread's own declaration
            // comment) or happens to already be awake doing a render.
            Renderer(handle).cancel_wait();

            // Tear the window/GL/ImGui resources down *before* waiting
            // for the render thread to actually exit, not after - it
            // never touches any of them (only Renderer::render()
            // on `handle` and its own mailbox, under mailbox.mutex), so
            // there's no ordering hazard in destroying them first. The
            // render thread's last in-flight render()
            // call can take several seconds for a large design; joining
            // first would leave a live window on screen that stops
            // responding to window-system events for that whole duration.
            // Destroying
            // the window first makes it disappear immediately regardless
            // of how long the trailing render still has left to run.
            glDeleteTextures(1, &texture_id);
            ImGui_ImplOpenGL3_Shutdown();
            ImGui_ImplGlfw_Shutdown();
            ImGui::DestroyContext();
            glfwDestroyWindow(window);

            // Still joined (not detached) before this function returns -
            // `mailbox` is this function's own stack storage, and the
            // thread writes into it right up until it observes `stop`,
            // so it has to be reaped before that storage goes away. May
            // never have been spawned at all - a window closed within
            // its very first couple of frames, before docking's own
            // layout ever settled enough to compute a real viewport size
            // (see this thread's own declaration comment above).
            if (render_thread.joinable())
            {
                render_thread.join();
            }
            return close_choice == CloseChoice::EXIT;
        }
    }

    void set_exit_handler(ExitHandler handler)
    {
        exit_handler() = handler;
    }

    void request_exit(int status)
    {
        g_exit_status.store(status, std::memory_order_relaxed);
        g_exit_requested.store(true, std::memory_order_release);
    }

    // Never returns: le_shell.cpp's main() would otherwise fall through to
    // `return 0` while its Tcl thread is still running. If glfwInit() fails
    // (e.g. no DISPLAY on a headless CI/Docker container with no Xvfb),
    // show_gui requests are dropped and this still idles until
    // request_exit().
    void run_main_thread_loop(LeHandle *handle)
    {
        const bool have_glfw = glfwInit();
        if (!have_glfw)
            std::fprintf(stderr, "gui: glfwInit failed - show_gui will never be able to open a window\n");

        for (;;)
        {
            if (exit_requested())
            {
                if (have_glfw)
                    glfwTerminate();
                std::exit(g_exit_status.load(std::memory_order_relaxed));
            }
            if (SessionRequests(handle).take_show_gui_request())
            {
                if (have_glfw && open_and_run_window(handle))
                    exit_handler()();
                continue;
            }
            std::this_thread::sleep_for(kIdlePollInterval);
        }
    }
}
