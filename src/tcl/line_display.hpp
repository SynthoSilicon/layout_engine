#pragma once

// Draws the line being edited at le_shell's prompt, in place of linenoise's
// own drawing, which measures the text as one run of characters: a pasted
// or recalled command can hold newlines and tabs, and can be taller than
// the terminal.

#include <linenoise.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

// Added by the copy of linenoise.c the build patches. `clean` and `write`
// say whether to erase what was drawn last and whether to draw.
extern "C" void linenoiseSetRefreshCallback(void (*fn)(struct linenoiseState *, int clean, int write));
// The bytes of the character (grapheme cluster) at `pos`, and its columns.
extern "C" size_t linenoiseCharLength(const char *buf, size_t pos, size_t len);
extern "C" int linenoiseCharWidth(const char *character, size_t len);

namespace le
{
    // A prompt and the text after it, as the terminal's rows.
    struct LineLayout
    {
        struct Row
        {
            std::string text;
            // The terminal itself goes on to the next row, this one being
            // full; otherwise a newline ends it.
            bool wraps = false;
        };
        std::vector<Row> rows = std::vector<Row>(1);
        std::size_t cursor_row = 0;
        std::size_t cursor_column = 0;
    };

    /// @brief Lays out `prompt` and `text` on a terminal `columns` wide, with the cursor at byte `cursor` of `text`.
    inline LineLayout layout_line(std::string_view prompt, std::string_view text, std::size_t cursor, std::size_t columns)
    {
        constexpr std::size_t kTabWidth = 8;
        columns = std::max<std::size_t>(columns, 1);
        LineLayout layout;
        std::size_t column = 0;
        bool cursor_placed = false;

        // Starts a row first if `width` more columns don't fit in this one.
        const auto make_room = [&](std::size_t width)
        {
            if (column > 0 && column + width > columns)
            {
                layout.rows.back().wraps = true;
                layout.rows.emplace_back();
                column = 0;
            }
        };
        const auto place = [&](std::string_view shown, std::size_t width)
        {
            make_room(width);
            layout.rows.back().text += shown;
            column += width;
        };
        const auto place_cursor = [&]
        {
            cursor_placed = true;
            layout.cursor_row = layout.rows.size() - 1;
            layout.cursor_column = std::min(column, columns - 1);
        };
        const auto place_all = [&](std::string_view run, bool has_cursor)
        {
            for (std::size_t i = 0; i < run.size();)
            {
                const auto byte = static_cast<unsigned char>(run[i]);
                const bool cursor_here = has_cursor && !cursor_placed && i >= cursor;
                if (byte == '\n')
                {
                    if (cursor_here)
                        place_cursor();
                    layout.rows.emplace_back();
                    column = 0;
                    ++i;
                    continue;
                }
                const bool control = byte < 0x20 || byte == 0x7f;
                const std::size_t length = control ? 1 : std::clamp<std::size_t>(linenoiseCharLength(run.data(), i, run.size()), 1, run.size() - i);
                const std::size_t width = control ? 1 : static_cast<std::size_t>(std::max(0, linenoiseCharWidth(run.data() + i, length)));
                make_room(width);
                if (cursor_here)
                    place_cursor();
                if (byte == '\t')
                {
                    // Spaces, since a tab leaves cells it passes over as they were.
                    const std::size_t spaces = std::min(kTabWidth - column % kTabWidth, columns - column);
                    place(std::string(spaces, ' '), spaces);
                }
                else if (control)
                {
                    // As ^X: sent as it is, it would act on the terminal.
                    const char shown = static_cast<char>(byte ^ 0x40);
                    place("^", 1);
                    place(std::string_view(&shown, 1), 1);
                }
                else
                    place(run.substr(i, length), width);
                i += length;
            }
        };

        place_all(prompt, false);
        place_all(text, true);
        if (!cursor_placed)
        {
            make_room(1);
            place_cursor();
        }
        return layout;
    }

    /// @brief What to send a terminal `height` rows tall to redraw the edited line; updates what `state` keeps of the last drawing.
    ///
    /// A line taller than the terminal shows the rows up to the cursor's,
    /// since rows scrolled off the top can't be redrawn; `whole` sends
    /// every row all the same, for a line that won't be drawn again.
    inline std::string draw_line(linenoiseState &state, std::size_t height, bool clean, bool write, bool whole = false)
    {
        std::string output;
        if (clean)
        {
            if (state.oldrpos > 1)
                output += "\x1b[" + std::to_string(state.oldrpos - 1) + "A";
            output += "\r\x1b[J";
            state.oldrows = 0;
            state.oldrpos = 1;
        }
        if (!write)
            return output;

        const LineLayout layout = layout_line({state.prompt, state.plen}, {state.buf, state.len}, state.pos, state.cols);
        const std::size_t shown = whole ? layout.rows.size() : std::min(layout.rows.size(), std::max<std::size_t>(height, 1));
        const std::size_t first = whole ? 0 : std::max(layout.cursor_row + 1, shown) - shown;
        const std::size_t last = first + shown - 1;
        for (std::size_t row = first; row <= last; ++row)
        {
            output += layout.rows[row].text;
            // A full row's next character moves the terminal on by itself,
            // which keeps the two rows one line when copied. An empty next
            // row (the cursor's, past a full one) has no such character.
            if (row < last && !(layout.rows[row].wraps && !layout.rows[row + 1].text.empty()))
                output += "\r\n";
        }
        if (last > layout.cursor_row)
            output += "\x1b[" + std::to_string(last - layout.cursor_row) + "A";
        output += '\r';
        if (layout.cursor_column > 0)
            output += "\x1b[" + std::to_string(layout.cursor_column) + "C";

        state.oldpos = state.pos;
        state.oldrows = static_cast<int>(shown);
        state.oldrpos = static_cast<int>(layout.cursor_row - first + 1);
        return output;
    }

    /// @brief What to send once the line is finished: all of it with the cursor at its end, or nothing if that is what the terminal shows.
    inline std::string draw_finished_line(linenoiseState &state, std::size_t height)
    {
        const bool cursor_at_end = state.pos == state.len;
        if (cursor_at_end && layout_line({state.prompt, state.plen}, {state.buf, state.len}, state.pos, state.cols).rows.size() <= height)
            return {};
        state.pos = state.len;
        return draw_line(state, height, true, true, true);
    }

    /// @brief The terminal's height in rows.
    inline std::size_t terminal_height(int fd)
    {
        winsize size{};
        return ioctl(fd, TIOCGWINSZ, &size) == 0 && size.ws_row > 0 ? size.ws_row : 24;
    }

    inline void write_to_terminal(int fd, std::string_view output)
    {
        while (!output.empty())
        {
            const ssize_t written = ::write(fd, output.data(), output.size());
            if (written <= 0)
                return;
            output.remove_prefix(static_cast<std::size_t>(written));
        }
    }

    /// @brief linenoiseSetRefreshCallback's callback.
    inline void refresh_line(linenoiseState *state, int clean, int write)
    {
        write_to_terminal(state->ofd, draw_line(*state, terminal_height(state->ofd), clean != 0, write != 0));
    }

    /// @brief Call before linenoiseEditStop, so that what follows starts below the whole line.
    inline void finish_line(linenoiseState &state)
    {
        write_to_terminal(state.ofd, draw_finished_line(state, terminal_height(state.ofd)));
    }
}
