#include "le_gui.hpp"

#include "views.hpp"
#include "main_window.hpp"

// Apple deprecated the whole OpenGL framework in favor of Metal (10.14+)
// but still fully implements it - every desktop-GL ImGui backend still
// targets it the same way, this is a purely informational warning.
#define GL_SILENCE_DEPRECATION

#include "imgui.h"
#include "imgui_internal.h" // AddSettingsHandler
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
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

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

        // Upper bound (seconds) on how long the main loop's own
        // glfwWaitEventsTimeout() below blocks before redrawing anyway.
        // Polling and redrawing every iteration isn't capped by
        // glfwSwapInterval(1) (vsync) on a machine with no real GPU:
        // Mesa's llvmpipe software swap has no display refresh to sync
        // to, so the loop would free-spin, re-rasterizing the unchanged UI
        // on every core. glfwWaitEventsTimeout() sleeps until either a
        // real input event arrives (same responsiveness as polling) or
        // this timeout elapses, bounding the idle redraw rate. 33ms (~30Hz) is
        // cheap enough to never feel laggy, short enough that a
        // background render-thread frame (the busy
        // spinner, or a newly-published mailbox frame) still gets picked
        // up and drawn promptly rather than sitting unseen until the
        // next real input event.
        constexpr double kMainLoopIdleWaitSeconds = 0.033;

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

                const RenderedFrame frame = renderer.render();
                try
                {
                    mailbox.publish(frame);
                }
                catch (const std::exception &error)
                {
                    // An exception here would end the thread and the process.
                    spdlog::error("render thread: {}", error.what());
                }
            }
        }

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

        // Creates one window, runs its own frame loop until closed, then
        // tears everything back down - GLFW's own top-level state
        // (glfwInit, called once by run_main_thread_loop) stays alive
        // across repeated open/close cycles, only this window's own
        // GLFWwindow/GL context/ImGui context/texture are per-cycle.
        // Returns true if the user chose to exit le_shell (the close dialog's
        // "Exit" - see draw_close_dialog), false if just the window closed.
        bool open_and_run_window(LeHandle *handle)
        {
            GLuint texture_id = 0;
            int uploaded_width = 0;
            int uploaded_height = 0;
            const auto upload = [&](const RenderMailbox &mailbox)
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
                return static_cast<ImTextureID>(static_cast<intptr_t>(texture_id));
            };
            // Outlives the ImGui context, whose ini handler reads its panels,
            // and the render thread, which writes into its mailbox.
            MainWindow main_window(handle, upload);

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
            set_up_imgui();
            ImGuiIO &io = ImGui::GetIO();
            // The layout is persisted to
            // ~/.layout_engine/window_layout.ini (window_layout_path) rather
            // than ImGui's default "imgui.ini" in whatever directory
            // le_shell was run from. `ini_path` outlives the ImGui context
            // (both end with this function). With no HOME, nothing is saved
            // and every window opens with the default layout.
            const std::string ini_path = window_layout_path();
            IniState ini_state{window, &main_window.panels()};
            if (!ini_path.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(ini_path).parent_path(), ec);
                io.IniFilename = ini_path.c_str();
                add_layout_engine_settings_handler(&ini_state);
            }
            else
                io.IniFilename = nullptr;

            ImGui_ImplGlfw_InitForOpenGL(window, true);
            ImGui_ImplOpenGL3_Init("#version 150");

            glGenTextures(1, &texture_id);
            glBindTexture(GL_TEXTURE_2D, texture_id);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

            if (has_saved_dock_layout(ini_path))
                main_window.keep_saved_layout();

            std::atomic<bool> stop_render_thread{false};
            std::thread render_thread;

            // close_gui closes without asking. One made while no window was
            // open is dropped here, not left to close this one.
            bool exit_chosen = false;
            const SessionRequests requests(handle);
            requests.take_close_gui_request();
            for (;;)
            {
                if (requests.take_close_gui_request() || exit_requested())
                    break;
                if (main_window.close_choice() != CloseChoice::NONE)
                {
                    exit_chosen = main_window.close_choice() == CloseChoice::EXIT;
                    break;
                }
                if (glfwWindowShouldClose(window))
                {
                    glfwSetWindowShouldClose(window, GLFW_FALSE);
                    main_window.ask_to_close();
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

                main_window.frame(scale_x, scale_y);
                // Started once the view has its size, so the first render,
                // which can take seconds, is not at a size about to change.
                if (main_window.view_is_sized() && !render_thread.joinable())
                    render_thread = std::thread(render_thread_loop, handle, std::ref(main_window.mailbox()), std::ref(stop_render_thread));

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
            // the mailbox is main_window's, and the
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
            return exit_chosen;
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
