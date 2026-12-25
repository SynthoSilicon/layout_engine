// le_shell: Layout Engine's Tcl shell. With no script argument it runs an
// interactive console loop; with a script path it evaluates the script
// (Tcl_EvalFile, with $argv0/$argv/$argc set the way Tcl_Main sets them -
// shell_test.tcl relies on this) and exits nonzero on a script error.
//
// Both modes bootstrap identically: `load` the SWIG-wrapped le_tcl module
// (a shared library built by the le_tcl CMake target, not linked into this
// binary) and source le_tcl_procs.tcl, so every CRUD/search command is
// ready without the caller sourcing anything.
//
// The interactive loop is hand-rolled rather than Tcl_Main(), so every
// typed command goes through le_repl_eval (le_tcl_procs.tcl) - the single
// bracket point that makes a command undoable, recorded into the recall
// log, and truncated for display - with linenoise (BSD-licensed, fetched
// at build time) for line editing, history and Tab completion at a
// terminal.
//
// In interactive mode, `show_gui` (le_tcl_procs.tcl) opens a Dear ImGui
// window (src/gui/le_gui.hpp) sharing this process's session state. A
// batch script can't open one and runs on the main thread. A blocking
// stdin-reading loop and a native GUI's event loop can't share one
// thread, and GLFW's window and event calls belong on the main thread
// (GLFW's threading rules), so the main thread runs le::gui::run_main_thread_loop()
// and the console runs on a spawned thread - injecting the LeHandle the
// main thread created via set_session_handle (le_tcl_shim.hpp) right
// after `load`-ing le_tcl, so the window and the console mutate the exact
// same state. The GUI window and line editing are mandatory parts of
// this binary, not optional build features; see CMakeLists.txt's own
// `le_shell` target comment.

#include <filesystem>
#include <tcl.h>

#include "views.hpp"
#include "le_gui.hpp"
#include "generated/le_shell_version.hpp"
#include "../core/resource_path.hpp"
#include "extension_index.hpp"
#include "line_display.hpp"
#include "le/extension.hpp"
#include "le/extension_gui.hpp"
#include "le/register_all.hpp"

#include <linenoise.h>

// Added by the copy of linenoise.c the build patches: Tab calls fn
// instead of linenoise's own completion.
extern "C" void linenoiseSetTabCallback(void (*fn)(struct linenoiseState *));

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <poll.h>
#include <sstream>
#include <string>
#include <strings.h>
#include <sys/stat.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
    std::string g_module_path;
    std::string g_procs_path;
    // Tcl's script library from the bundle (LE_SHELL_TCL_LIBRARY, set by the
    // bundle's launcher when it uses the bundled libtcl); else Tcl finds its own.
    std::string g_bundled_tcl_library;
    // The extensions whose procs app_init sources (extensions.json), in
    // order, and the index file they came from ("" if none was found).
    le::ExtensionIndex g_extensions;
    std::string g_extensions_index_path;

    LeHandle *g_injected_handle = nullptr;

    // Set (from the GUI thread) when the
    // window's close dialog chose "Exit": run_queued_requests, on this Tcl
    // thread, then exits the way a typed `exit` would, after restoring
    // the terminal.
    std::atomic<bool> g_gui_exit_requested{false};

    // Interactive mode only: the main thread runs the GUI loop and Tcl
    // runs on a spawned thread. A batch script runs on the main thread
    // and can't open a window.
    bool g_gui_loop_running = false;

    // Ends the process. With the GUI loop running, the main thread closes
    // any `show_gui` window and calls std::exit, so static destructors
    // never run under a live window; this thread parks until then. Tcl's
    // own finalization is skipped, so its buffered std channels are
    // flushed here.
    [[noreturn]] void exit_process(int status)
    {
        for (const int type : {TCL_STDOUT, TCL_STDERR})
            if (Tcl_Channel channel = Tcl_GetStdChannel(type))
                Tcl_Flush(channel);
        if (!g_gui_loop_running)
            std::exit(status);
        le::gui::request_exit(status);
        for (;;)
            std::this_thread::sleep_for(std::chrono::hours(1));
    }

    // Tcl_SetExitProc's hook: a script's or a typed `exit` lands here
    // instead of the platform exit().
    [[noreturn]] void tcl_exit_proc(ClientData status)
    {
        exit_process(static_cast<int>(reinterpret_cast<intptr_t>(status)));
    }

    // Before an interactive `exit`/Ctrl-D: with nothing unsaved, true at
    // once; otherwise says what's unsaved and asks. The GUI's own exit
    // doesn't come through here - its close dialog already asked.
    bool confirm_exit_if_unsaved()
    {
        bool design = false;
        bool settings = false;
        {
            const le::ReadView view(g_injected_handle);
            design = view.has_unsaved_database();
            settings = view.has_unsaved_settings();
        }
        if (!design && !settings)
            return true;
        std::printf("Unsaved changes:\n");
        if (design)
            std::printf("  - the design hasn't been saved (write_db)\n");
        if (settings)
            std::printf("  - settings have changed since they were last saved (save_settings)\n");
        char *answer = linenoise("Exit anyway? [y/N] ");
        const bool yes = answer && (answer[0] == 'y' || answer[0] == 'Y');
        linenoiseFree(answer);
        return yes;
    }

    // `le_shell_enqueue_tcl_command command` - queues a command the way a
    // GUI action does, for run_queued_requests to run at the
    // prompt. Lets a test drive that path without a display.
    int enqueue_tcl_command_cmd(ClientData, Tcl_Interp *interp, int objc, Tcl_Obj *const objv[])
    {
        if (objc != 2)
        {
            Tcl_WrongNumArgs(interp, 1, objv, "command");
            return TCL_ERROR;
        }
        le::SessionRequests(g_injected_handle).enqueue_tcl_command(Tcl_GetString(objv[1]));
        return TCL_OK;
    }

    // `le_shell_confirm_exit` - the interactive `exit` wrapper's check (see
    // run_interactive).
    int confirm_exit_cmd(ClientData, Tcl_Interp *interp, int, Tcl_Obj *const[])
    {
        Tcl_SetObjResult(interp, Tcl_NewBooleanObj(confirm_exit_if_unsaved()));
        return TCL_OK;
    }

    // -module/-procs beat LE_TCL_MODULE/LE_TCL_PROCS_PATH beat the
    // default: a same-named file beside the executable (find_resource),
    // where an installed bundle (`cmake --install`) puts le_tcl.so and
    // le_tcl_procs.tcl, else the compile-time build-tree path baked in by
    // CMakeLists.txt's le_shell target (LE_TCL_MODULE_DEFAULT_PATH/
    // LE_TCL_PROCS_DEFAULT_PATH), so a plain `./le_shell` works against its
    // own build tree. An explicit override is trusted as-is. Checked up
    // front so a missing file is reported
    // here rather than by Tcl's opaque `load` error.
    std::string resolve_path(const char *cli_value, const char *env_var, const char *default_value, const char *what)
    {
        if (cli_value != nullptr)
        {
            return cli_value;
        }
        if (const char *from_env = std::getenv(env_var))
        {
            return from_env;
        }
        if (default_value == nullptr)
        {
            std::fprintf(stderr, "le_shell: no %s given - pass it as an argument or set %s\n", what, env_var);
            std::exit(2);
        }
        auto found = le::find_resource(default_value, std::filesystem::path(default_value).filename().string());
        if (!found)
        {
            std::fprintf(stderr, "le_shell: %s not found (tried %s) - pass it as an argument or set %s\n", what,
                         le::quoted_paths(found.error()).c_str(), env_var);
            std::exit(2);
        }
        return std::move(*found);
    }

    // Bootstrapping: `load` le_tcl and source le_tcl_procs.tcl, so both
    // the interactive and batch-script paths get the full command surface
    // identically - a batch script never needs its own `load`/`source`
    // preamble. Called directly by run_shell below.
    int app_init(Tcl_Interp *interp)
    {
        if (!g_bundled_tcl_library.empty())
        {
            Tcl_SetVar(interp, "tcl_library", g_bundled_tcl_library.c_str(), TCL_GLOBAL_ONLY);
        }
        if (Tcl_Init(interp) == TCL_ERROR)
        {
            return TCL_ERROR;
        }
        // Tcl's packages that are modules, msgcat (which `clock` needs)
        // among them: Tcl looks for them where it was built to, not in its
        // script library. It refuses a path inside another one, such as one
        // in the user's TCL8_6_TM_PATH, which shouldn't stop le_shell.
        if (!g_bundled_tcl_library.empty() && Tcl_Eval(interp, "::tcl::tm::path add [file join $tcl_library tcl8]") != TCL_OK)
        {
            std::fprintf(stderr, "le_shell: warning: Tcl's own packages, which `clock` needs, can't be loaded: %s\n", Tcl_GetStringResult(interp));
            Tcl_ResetResult(interp);
        }

        const std::string load_command = "load {" + g_module_path + "} le_tcl";
        if (Tcl_Eval(interp, load_command.c_str()) != TCL_OK)
        {
            return TCL_ERROR;
        }

        // Must happen before le_tcl_procs.tcl is sourced below - see
        // set_session_handle's own doc comment (le_tcl_shim.hpp) for why:
        // it only redirects future session()-touching calls, not ones
        // that already ran. Shares the exact LeHandle main() already
        // created (and le::gui::run_main_thread_loop() is about to drive
        // on the other thread), so a `show_gui` window and this console
        // mutate the same state.
        const std::string inject_command = "set_session_handle " +
            std::to_string(reinterpret_cast<int64_t>(g_injected_handle));
        if (Tcl_Eval(interp, inject_command.c_str()) != TCL_OK)
        {
            return TCL_ERROR;
        }

        if (Tcl_EvalFile(interp, g_procs_path.c_str()) != TCL_OK)
        {
            return TCL_ERROR;
        }

        // Extensions' procs after the core ones (they may call
        // register_command_help and core commands), in dependency order;
        // then the project's startup script, if any. ::le_extensions_index
        // records which index was used; ::le_extension names the extension
        // whose procs are being sourced, so the commands it registers are
        // tagged as its own.
        Tcl_SetVar(interp, "le_extensions_index", g_extensions_index_path.c_str(), TCL_GLOBAL_ONLY);
        for (const le::ExtensionIndexEntry &extension : g_extensions.extensions)
        {
            Tcl_SetVar(interp, "le_extension", extension.name.c_str(), TCL_GLOBAL_ONLY);
            for (const std::filesystem::path &procs : extension.procs)
                if (Tcl_EvalFile(interp, procs.c_str()) != TCL_OK)
                {
                    std::fprintf(stderr, "le_shell: extension %s: %s: %s\n", extension.name.c_str(), procs.c_str(), Tcl_GetStringResult(interp));
                    return TCL_ERROR;
                }
        }
        Tcl_UnsetVar(interp, "le_extension", TCL_GLOBAL_ONLY);
        if (Tcl_Eval(interp, "_trace_rollback_commands") != TCL_OK)
            return TCL_ERROR;
        if (g_extensions.startup && Tcl_EvalFile(interp, g_extensions.startup->c_str()) != TCL_OK)
        {
            std::fprintf(stderr, "le_shell: startup script %s: %s\n", g_extensions.startup->c_str(), Tcl_GetStringResult(interp));
            return TCL_ERROR;
        }

        return TCL_OK;
    }

    // extensions.json: -extensions beats LE_EXTENSIONS_PATH beats the
    // default (beside the executable, else the build tree's; find_resource).
    // No index is fine for a binary with no compiled extensions; otherwise
    // their procs would be missing, so it's an error.
    le::ExtensionIndex load_extension_index(const char *cli_value)
    {
        std::vector<std::string> compiled;
        for (const le::ext::ExtensionInfo &extension : le::ext::registry().extensions())
            compiled.push_back(extension.name);

        std::string path;
        if (cli_value != nullptr)
            path = cli_value;
        else if (const char *from_env = std::getenv("LE_EXTENSIONS_PATH"))
            path = from_env;
        else
        {
#ifdef LE_EXTENSIONS_DEFAULT_PATH
            const char *default_path = LE_EXTENSIONS_DEFAULT_PATH;
#else
            const char *default_path = "";
#endif
            auto found = le::find_resource(default_path, "extensions.json");
            if (!found)
            {
                if (compiled.empty())
                    return {};
                std::fprintf(stderr, "le_shell: extensions.json not found (tried %s) - pass -extensions or set LE_EXTENSIONS_PATH\n",
                             le::quoted_paths(found.error()).c_str());
                std::exit(2);
            }
            path = std::move(*found);
        }
        auto index = le::read_extension_index(path, LE_LAYOUT_ENGINE_VERSION, LE_EXTENSION_API_VERSION, compiled);
        if (!index)
        {
            std::fprintf(stderr, "le_shell: %s\n", index.error().c_str());
            std::exit(2);
        }
        g_extensions_index_path = std::filesystem::weakly_canonical(path).string();
        return std::move(*index);
    }

    // Runs one already-assembled command string through le_repl_eval and
    // prints whatever it returns - passed through Tcl_SetVar/a variable
    // reference, not substituted directly into the eval'd string, to
    // avoid re-escaping arbitrary user-typed text. Tcl_Eval's own return code isn't
    // checked - le_repl_eval already catches the wrapped command's own
    // error internally and always returns TCL_OK itself, the
    // interpreter's own string result holding the (successful or error)
    // text either way, exactly what a real interactive Tcl shell prints.
    void eval_and_print(Tcl_Interp *interp, const std::string &command)
    {
        Tcl_SetVar(interp, "le_pending_command", command.c_str(), TCL_GLOBAL_ONLY);
        Tcl_Eval(interp, "le_repl_eval $le_pending_command");
        const char *result = Tcl_GetStringResult(interp);
        if (result != nullptr && result[0] != '\0')
        {
            std::fputs(result, stdout);
            std::fputc('\n', stdout);
        }
    }

    // linenoise's Tab callback has no userdata slot to carry the
    // interpreter through.
    Tcl_Interp *g_completion_interp = nullptr;

    // Tab completion: complete_command (le_tcl_procs.tcl) does its own
    // whole-line analysis (command name, flag, dot-path, bracket nesting)
    // and returns candidates for the line's last whitespace-separated
    // word. A single candidate replaces the word, with a trailing space
    // unless it is a directory (ends in "/"), so Tab can go on deeper.
    // Several sharing a prefix longer than the word complete that prefix,
    // as a shell does; otherwise every candidate is listed above the
    // prompt, so a long list such as a class's -filter properties is seen
    // at once rather than cycled through. The cursor ends the line.
    void complete_line(linenoiseState *state)
    {
        const std::string line(state->buf, state->len);
        Tcl_SetVar(g_completion_interp, "le_pending_completion_line", line.c_str(), TCL_GLOBAL_ONLY);
        std::vector<std::string> candidates;
        if (Tcl_Eval(g_completion_interp, "complete_command $le_pending_completion_line") == TCL_OK)
        {
            const char *result = Tcl_GetStringResult(g_completion_interp);
            std::istringstream stream(result != nullptr ? result : "");
            std::string token;
            while (stream >> token)
                candidates.push_back(token);
        }
        std::string output;
        if (candidates.empty())
            output = "\a";

        const std::size_t word_end = line.find_last_of(" \t\n");
        const std::string head = word_end == std::string::npos ? std::string() : line.substr(0, word_end + 1);
        const std::size_t word_length = line.size() - head.size();
        std::string completed = line;
        if (candidates.size() == 1)
        {
            const std::string &only = candidates.front();
            completed = head + only + (only.ends_with('/') ? "" : " ");
        }
        else if (candidates.size() > 1)
        {
            std::string common = candidates.front();
            for (const std::string &candidate : candidates)
            {
                const auto [mismatch, unused] = std::mismatch(common.begin(), common.end(), candidate.begin(), candidate.end());
                common.erase(mismatch, common.end());
            }
            if (common.size() > word_length)
                completed = head + common;
            else
            {
                // Down the columns, as ls lists, without the braces
                // opening a -filter value that every candidate repeats.
                // Raw mode doesn't turn "\n" into "\r\n".
                for (std::string &candidate : candidates)
                    candidate.erase(0, std::min(candidate.find_first_not_of('{'), candidate.size()));
                std::size_t width = 0;
                for (const std::string &candidate : candidates)
                    width = std::max(width, candidate.size());
                width += 2;
                const std::size_t columns = std::max<std::size_t>(1, state->cols / width);
                const std::size_t rows = (candidates.size() + columns - 1) / columns;
                for (std::size_t row = 0; row < rows; ++row)
                {
                    for (std::size_t column = 0; column < columns; ++column)
                    {
                        const std::size_t index = column * rows + row;
                        if (index >= candidates.size())
                            break;
                        const std::string &candidate = candidates[index];
                        output += candidate;
                        if (column + 1 < columns && index + rows < candidates.size())
                            output.append(width - candidate.size(), ' ');
                    }
                    output += "\r\n";
                }
            }
        }
        if (completed.size() > state->buflen)
            completed = line;

        std::fflush(stdout);
        linenoiseHide(state);
        if (!output.empty())
        {
            const ssize_t written = write(state->ofd, output.data(), output.size());
            static_cast<void>(written);
        }
        std::memcpy(state->buf, completed.data(), completed.size());
        state->buf[completed.size()] = '\0';
        state->len = state->pos = completed.size();
        linenoiseShow(state);
    }

    // The console's input. At a terminal, linenoise edits each line
    // (history, Tab completion) through its multiplexed API, so this
    // thread can poll stdin and run what the GUI queues between keys.
    // Otherwise (a pipe, a file, or a terminal linenoise can't drive)
    // lines are read as they come, echoed after the prompt when stdin
    // isn't a terminal so a transcript shows what ran.
    struct Console
    {
        bool line_editing = false;
        bool echo = false;
        // While a line is being edited: linenoise's state, its buffer, and
        // the terminal modes to switch between for printing.
        bool editing = false;
        linenoiseState state{};
        std::vector<char> edit_buffer = std::vector<char>(64 * 1024);
        termios cooked{};
        termios raw{};
        // Without line editing: bytes read past the last full line.
        std::string pending;
        bool end_of_input = false;
    };

    // How long a wait for input sleeps before looking at the GUI's queue
    // again.
    constexpr int kPollMilliseconds = 100;

    // linenoise's own list of terminals it can't drive.
    bool terminal_supports_line_editing()
    {
        const char *term = std::getenv("TERM");
        if (term == nullptr)
            return true;
        for (const char *unsupported : {"dumb", "cons25", "emacs"})
            if (strcasecmp(term, unsupported) == 0)
                return false;
        return true;
    }

    void flush_output()
    {
        if (Tcl_Channel channel = Tcl_GetStdChannel(TCL_STDOUT))
            Tcl_Flush(channel);
        std::fflush(stdout);
    }

    // Runs what another thread asked of this one: the GUI's "Exit", and the
    // Tcl commands GUI actions queue (SessionRequests) so they leave the
    // same history and undo trail a typed command does. Each goes through
    // eval_and_print (le_repl_eval) like a typed line, but isn't added to
    // the line-editing history. A line being edited is cleared first and
    // redrawn after, with the terminal back in its normal mode meanwhile
    // so output starts each line at the left. True if a command ran.
    bool run_queued_requests(Console &console)
    {
        if (g_gui_exit_requested.load(std::memory_order_relaxed))
        {
            if (console.editing)
            {
                le::finish_line(console.state);
                linenoiseEditStop(&console.state);
            }
            else
                std::fputc('\n', stdout);
            exit_process(0);
        }
        bool ran = false;
        for (;;)
        {
            const std::optional<std::string> command = le::SessionRequests(g_injected_handle).take_next_tcl_command();
            if (!command)
                return ran;
            ran = true;
            if (console.editing)
            {
                linenoiseHide(&console.state);
                tcsetattr(STDIN_FILENO, TCSADRAIN, &console.cooked);
            }
            eval_and_print(g_completion_interp, *command);
            flush_output();
            if (console.editing)
            {
                tcsetattr(STDIN_FILENO, TCSADRAIN, &console.raw);
                linenoiseShow(&console.state);
            }
        }
    }

    enum class LineStatus
    {
        LINE,
        END_OF_INPUT,
        // Ctrl-C at a terminal: drop the line.
        INTERRUPTED,
    };

    LineStatus edit_line(Console &console, const char *prompt, std::string &line)
    {
        tcgetattr(STDIN_FILENO, &console.cooked);
        if (linenoiseEditStart(&console.state, -1, -1, console.edit_buffer.data(), console.edit_buffer.size(), prompt) == -1)
            return LineStatus::END_OF_INPUT;
        tcgetattr(STDIN_FILENO, &console.raw);
        console.editing = true;
        // Queued requests run only while no input is waiting, so typed-ahead
        // keys reach the line first.
        for (;;)
        {
            pollfd stdin_poll{STDIN_FILENO, POLLIN, 0};
            if (poll(&stdin_poll, 1, kPollMilliseconds) <= 0)
            {
                run_queued_requests(console);
                continue;
            }
            errno = 0;
            char *typed = linenoiseEditFeed(&console.state);
            if (typed == linenoiseEditMore)
                continue;
            const int reason = errno;
            le::finish_line(console.state);
            linenoiseEditStop(&console.state);
            console.editing = false;
            if (typed == nullptr)
                return reason == EAGAIN ? LineStatus::INTERRUPTED : LineStatus::END_OF_INPUT;
            line = typed;
            linenoiseFree(typed);
            return LineStatus::LINE;
        }
    }

    LineStatus read_plain_line(Console &console, const char *prompt, std::string &line)
    {
        if (console.end_of_input && console.pending.empty())
            return LineStatus::END_OF_INPUT;
        std::fputs(prompt, stdout);
        flush_output();
        for (;;)
        {
            const std::size_t newline = console.pending.find('\n');
            if (newline != std::string::npos || (console.end_of_input && !console.pending.empty()))
            {
                const std::size_t length = newline == std::string::npos ? console.pending.size() : newline;
                line = console.pending.substr(0, length);
                console.pending.erase(0, newline == std::string::npos ? length : length + 1);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (console.echo)
                {
                    std::printf("%s\n", line.c_str());
                    flush_output();
                }
                return LineStatus::LINE;
            }
            if (console.end_of_input)
            {
                std::fputc('\n', stdout);
                return LineStatus::END_OF_INPUT;
            }
            pollfd stdin_poll{STDIN_FILENO, POLLIN, 0};
            if (poll(&stdin_poll, 1, kPollMilliseconds) <= 0)
            {
                // Output from a queued command follows the prompt; prompt again.
                if (run_queued_requests(console))
                {
                    std::fputs(prompt, stdout);
                    flush_output();
                }
                continue;
            }
            char bytes[4096];
            const ssize_t count = read(STDIN_FILENO, bytes, sizeof bytes);
            if (count > 0)
                console.pending.append(bytes, static_cast<std::size_t>(count));
            else if (count == 0 || (errno != EINTR && errno != EAGAIN))
                console.end_of_input = true;
        }
    }

    LineStatus read_line(Console &console, const char *prompt, std::string &line)
    {
        return console.line_editing ? edit_line(console, prompt, line) : read_plain_line(console, prompt, line);
    }

    // Printed once, only in interactive
    // mode (run_shell's own script-argument branch never calls
    // run_interactive at all - a batch script's stdout shouldn't gain
    // unexpected banner noise). LE_SHELL_VERSION/LE_SHELL_BUILD_DATE come
    // from generated/le_shell_version.hpp, regenerated fresh on every
    // build by cmake/generate_le_shell_version.cmake (CMakeLists.txt's
    // own le_shell target) - see that script's own header comment for
    // why a build-time custom target, not a configure-time
    // configure_file().
    void print_banner()
    {
        std::fputs(
            "\n"
            "┌┐    ┌┬──┐ ┌┐ ┌┐ ┌┬──┐ ┌┐  ┐ ┌─┬┬─┐      ┌┬──┐ ┌┬─┐ ┐ ┌┬──  ┌┐ ┌┬─┐ ┐ ┌┬──┐\n"
            "├┤    ├┼──┤ └┴─┼┤ ├┤  │ ├┤  │   ├┤        ├┼─   ├┤ │ │ ├┤ ┬┐ ├┤ ├┤ │ │ ├┼─  \n"
            "└┴──┘ └┘  ┘ └──┴┘ └┴──┘ └┴──┘   └┘        └┴──┘ └┘ └─┘ └┴─┴┘ └┘ └┘ └─┘ └┴──┘\n"
            "\n",
            stdout);
        std::printf("Version  : %s\n", LE_SHELL_VERSION);
        std::printf("Built on : %s\n", LE_SHELL_BUILD_DATE);
        std::fputs(
            "\n"
            "HINT: Use help [wildcard] for help on the various TCL commands. Use man <command> for details.\n"
            "\n",
            stdout);
    }

    // Replaces Tcl_Main's own hardcoded interactive loop - see this
    // file's own header comment for why. Multi-line commands (an
    // unbalanced brace/quote/bracket) keep reading further lines -
    // Tcl_CommandComplete is the same check Tcl_Main's own loop used
    // internally for this, so a script pasted across several lines (or a
    // deliberately multi-line `if`/`foreach`) still works exactly the
    // same way.
    void run_interactive(Tcl_Interp *interp)
    {
        print_banner();

        g_completion_interp = interp;
        Tcl_CreateObjCommand(interp, "le_shell_enqueue_tcl_command", enqueue_tcl_command_cmd, nullptr, nullptr);

        // `exit` asks first when
        // something is unsaved (confirm_exit_if_unsaved); the real one
        // stays reachable as ::le_shell_builtin_exit.
        Tcl_CreateObjCommand(interp, "le_shell_confirm_exit", confirm_exit_cmd, nullptr, nullptr);
        Tcl_Eval(interp, "rename exit ::le_shell_builtin_exit\n"
                         "proc exit {{code 0}} {if {[le_shell_confirm_exit]} {::le_shell_builtin_exit $code}}");

        // Ctrl-D at a terminal asks about unsaved changes like `exit`
        // does; end of piped or redirected input has nobody to answer.
        const bool stdin_is_terminal = isatty(STDIN_FILENO) != 0;
        Console console;
        console.line_editing = stdin_is_terminal && isatty(STDOUT_FILENO) != 0 && terminal_supports_line_editing();
        console.echo = !stdin_is_terminal;
        if (console.line_editing)
        {
            linenoiseSetTabCallback(complete_line);
            linenoiseSetMultiLine(1);
            linenoiseSetRefreshCallback(le::refresh_line);
            linenoiseHistorySetMaxLen(1000);
        }

        std::string buffer;
        for (;;)
        {
            const char *prompt = buffer.empty() ? "le_shell > " : "";
            std::string line;
            const LineStatus status = read_line(console, prompt, line);
            if (status == LineStatus::INTERRUPTED)
            {
                buffer.clear();
                continue;
            }
            if (status == LineStatus::END_OF_INPUT)
            {
                if (console.line_editing && !confirm_exit_if_unsaved())
                    continue;
                return;
            }

            if (!buffer.empty())
            {
                buffer += '\n';
            }
            buffer += line;

            if (!Tcl_CommandComplete(buffer.c_str()))
            {
                continue;
            }

            // A blank line (or one that only ever had whitespace across
            // however many continuation lines it took) is a well-formed
            // empty command - evaluating it is a harmless no-op, but
            // routing it through le_repl_eval would still record a
            // pointless empty entry into command_history's recall log,
            // unlike a
            // real interactive tclsh, which does nothing at all for one.
            const bool blank = buffer.find_first_not_of(" \t\n\r") == std::string::npos;
            if (!blank)
            {
                // Without the newline that ends a paste of whole lines,
                // which would recall as an empty last row.
                if (console.line_editing)
                    linenoiseHistoryAdd(buffer.substr(0, buffer.find_last_not_of('\n') + 1).c_str());
                eval_and_print(interp, buffer);
            }
            buffer.clear();
        }
    }

    // Replaces Tcl_Main(argc, argv, app_init) - same $argv0/$argv/$argc
    // convention for a batch script's own extra arguments
    // (shell_test.tcl's own `lassign $argv lef_path` relies on this),
    // same nonzero exit on a script error, same "no script argument"
    // dispatch to the interactive loop instead. `args` is
    // [executable_path, script_path?, script_args...] - exactly the argv
    // shape main() already trims -module/-procs out of.
    void run_shell(std::vector<char *> &args)
    {
        Tcl_FindExecutable(args[0]);
        Tcl_SetExitProc(tcl_exit_proc);
        Tcl_Interp *interp = Tcl_CreateInterp();

        if (app_init(interp) != TCL_OK)
        {
            std::fprintf(stderr, "le_shell: initialization failed: %s\n", Tcl_GetStringResult(interp));
            exit_process(1);
        }

        if (args.size() > 1)
        {
            Tcl_SetVar(interp, "argv0", args[1], TCL_GLOBAL_ONLY);
            Tcl_Obj *script_args = Tcl_NewListObj(0, nullptr);
            for (std::size_t i = 2; i < args.size(); ++i)
            {
                Tcl_ListObjAppendElement(interp, script_args, Tcl_NewStringObj(args[i], -1));
            }
            Tcl_SetVar2Ex(interp, "argv", nullptr, script_args, TCL_GLOBAL_ONLY);
            Tcl_SetVar(interp, "argc", std::to_string(args.size() - 2).c_str(), TCL_GLOBAL_ONLY);
            // show_gui/close_gui refuse to run (le_tcl_procs.tcl).
            Tcl_SetVar(interp, "le_shell_batch", "1", TCL_GLOBAL_ONLY);

            if (Tcl_EvalFile(interp, args[1]) != TCL_OK)
            {
                std::fprintf(stderr, "%s\n", Tcl_GetStringResult(interp));
                exit_process(1);
            }
            exit_process(0);
        }

        Tcl_SetVar(interp, "argv0", args[0], TCL_GLOBAL_ONLY);
        Tcl_SetVar2Ex(interp, "argv", nullptr, Tcl_NewListObj(0, nullptr), TCL_GLOBAL_ONLY);
        Tcl_SetVar(interp, "argc", "0", TCL_GLOBAL_ONLY);

        run_interactive(interp);
        exit_process(0);
    }
}

int main(int argc, char **argv)
{
    // The bundle's launcher (le_shell beside this binary) adds the bundled
    // libraries it chose to LD_LIBRARY_PATH, saving the caller's value here.
    // They're loaded now (and the loader read LD_LIBRARY_PATH once, at
    // startup), so the caller's value goes back for the processes Tcl's
    // `exec` starts.
    if (const char *saved = std::getenv("LE_SHELL_LD_LIBRARY_PATH"))
    {
        if (*saved)
            setenv("LD_LIBRARY_PATH", saved, 1);
        else
            unsetenv("LD_LIBRARY_PATH");
        unsetenv("LE_SHELL_LD_LIBRARY_PATH");
    }
    if (const char *tcl_library = std::getenv("LE_SHELL_TCL_LIBRARY"))
    {
        g_bundled_tcl_library = tcl_library;
        unsetenv("LE_SHELL_TCL_LIBRARY");
    }

    // Before anything can use the extensions this binary was built with.
    le::ext::register_all();
    le::ext::register_all_gui();

    const char *module_arg = nullptr;
    const char *procs_arg = nullptr;
    const char *extensions_arg = nullptr;

    // -module/-procs/-extensions are this shell's own bootstrap flags, consumed here
    // (only as a fixed leading run, before anything run_shell itself
    // needs to see) rather than passed through - what's left (a script
    // path plus its own arguments, or nothing at all for interactive
    // mode) is exactly the argv shape run_shell expects, matching
    // Tcl_Main's own original convention.
    std::vector<char *> remaining;
    remaining.push_back(argv[0]);

    int i = 1;
    while (i < argc)
    {
        const std::string arg = argv[i];
        if (arg == "-module" && i + 1 < argc)
        {
            module_arg = argv[i + 1];
            i += 2;
        }
        else if (arg == "-procs" && i + 1 < argc)
        {
            procs_arg = argv[i + 1];
            i += 2;
        }
        else if (arg == "-extensions" && i + 1 < argc)
        {
            extensions_arg = argv[i + 1];
            i += 2;
        }
        else
        {
            break;
        }
    }
    for (; i < argc; ++i)
    {
        remaining.push_back(argv[i]);
    }

#ifdef LE_TCL_MODULE_DEFAULT_PATH
    const char *module_default = LE_TCL_MODULE_DEFAULT_PATH;
#else
    const char *module_default = nullptr;
#endif
#ifdef LE_TCL_PROCS_DEFAULT_PATH
    const char *procs_default = LE_TCL_PROCS_DEFAULT_PATH;
#else
    const char *procs_default = nullptr;
#endif
    g_module_path = resolve_path(module_arg, "LE_TCL_MODULE", module_default, "the le_tcl module (-module)");
    g_procs_path = resolve_path(procs_arg, "LE_TCL_PROCS_PATH", procs_default, "le_tcl_procs.tcl (-procs)");
    g_extensions = load_extension_index(extensions_arg);
    for (const le::ExtensionIndexEntry &extension : g_extensions.extensions)
        le::ext::registry().set_directory(extension.name, extension.directory.string());

    // Never destroyed: the GUI and render threads use it until the process exits.
    g_injected_handle = le::Session().release();

    // The user's saved settings - in
    // interactive mode only: a batch script (including every ctest run of
    // le_shell) stays reproducible regardless of what a developer has
    // saved, and can call load_settings itself if it wants them.
    if (remaining.size() == 1)
    {
        std::error_code ec;
        if (const std::string settings_path = le::default_settings_path(); !settings_path.empty() && std::filesystem::exists(settings_path, ec))
            (void)le::WriteView(g_injected_handle).load_settings(settings_path); // a failure is logged
    }

    // A batch script runs right here and never opens a window.
    // run_shell() never returns.
    if (remaining.size() > 1)
        run_shell(remaining);

    // Interactively, run_shell() runs on its own thread because
    // le::gui::run_main_thread_loop() below needs this one (see this
    // file's header comment). It never returns: when the interactive
    // loop (EOF/`exit`) ends, it asks this main thread to end the process
    // (exit_process) and parks. `remaining` is captured by value; its
    // pointers are into argv, which outlives the process.
    //
    // Detached, not joined: joining stops show_gui from opening a window
    // at all (for reasons not understood - std::thread's join/detach state
    // shouldn't affect GLFW, but it does).
    g_gui_loop_running = true;
    std::thread tcl_thread([remaining]() mutable
                            { run_shell(remaining); });
    tcl_thread.detach();

    // The close dialog's "Exit" hands off to the Tcl thread, so line
    // editing restores the terminal.
    le::gui::set_exit_handler([]
                              { g_gui_exit_requested.store(true, std::memory_order_relaxed); });
    le::gui::run_main_thread_loop(g_injected_handle);
    return 0;
}
