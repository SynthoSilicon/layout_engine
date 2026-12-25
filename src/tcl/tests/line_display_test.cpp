#include "../line_display.hpp"

#include <gtest/gtest.h>

#include <random>
#include <string>
#include <vector>

using namespace le;

namespace
{
    // As much of a terminal in raw mode as draw_line relies on.
    class Terminal
    {
    public:
        Terminal(std::size_t columns, std::size_t height) : m_columns(columns), m_height(height), m_screen(height, Row(columns, " ")) {}

        void send(const std::string &bytes)
        {
            for (std::size_t i = 0; i < bytes.size();)
            {
                const char byte = bytes[i];
                if (byte == '\r')
                {
                    column = 0;
                    pending_wrap = false;
                    ++i;
                }
                else if (byte == '\n')
                {
                    line_feed();
                    ++i;
                }
                else if (byte == '\t')
                {
                    column = std::min((column / 8 + 1) * 8, m_columns - 1);
                    ++i;
                }
                else if (byte == '\x1b')
                    i = escape(bytes, i);
                else
                {
                    const std::size_t length = linenoiseCharLength(bytes.data(), i, bytes.size());
                    put(bytes.substr(i, length), static_cast<std::size_t>(linenoiseCharWidth(bytes.data() + i, length)));
                    i += length;
                }
            }
        }

        // Every row, those scrolled off the top included, without the blanks
        // that end each and the empty rows that end them all.
        std::vector<std::string> text() const
        {
            std::vector<std::string> rows;
            for (const auto &part : {m_scrolled_off, m_screen})
                for (const Row &cells : part)
                {
                    std::string row;
                    for (const std::string &cell : cells)
                        row += cell;
                    row.erase(row.find_last_not_of(' ') + 1);
                    rows.push_back(row);
                }
            while (!rows.empty() && rows.back().empty())
                rows.pop_back();
            return rows;
        }

        std::size_t row = 0;
        std::size_t column = 0;
        bool pending_wrap = false;

    private:
        using Row = std::vector<std::string>;

        void line_feed()
        {
            pending_wrap = false;
            if (row + 1 < m_height)
            {
                ++row;
                return;
            }
            m_scrolled_off.push_back(m_screen.front());
            m_screen.erase(m_screen.begin());
            m_screen.emplace_back(m_columns, " ");
        }

        void put(const std::string &character, std::size_t width)
        {
            if (pending_wrap || column + width > m_columns)
            {
                line_feed();
                column = 0;
            }
            m_screen[row][column] = character;
            if (width == 2)
                m_screen[row][column + 1].clear();
            column += width;
            if (column == m_columns)
            {
                pending_wrap = true;
                column = m_columns - 1;
            }
        }

        std::size_t escape(const std::string &bytes, std::size_t i)
        {
            i += 2; // ESC [
            std::size_t count = 0;
            bool given = false;
            for (; bytes[i] >= '0' && bytes[i] <= '9'; ++i, given = true)
                count = count * 10 + static_cast<std::size_t>(bytes[i] - '0');
            if (!given)
                count = 1;
            pending_wrap = false;
            if (bytes[i] == 'A')
                row -= std::min(row, count);
            else if (bytes[i] == 'C')
                column = std::min(column + count, m_columns - 1);
            else if (bytes[i] == 'J')
            {
                std::fill(m_screen[row].begin() + static_cast<std::ptrdiff_t>(column), m_screen[row].end(), " ");
                std::fill(m_screen.begin() + static_cast<std::ptrdiff_t>(row) + 1, m_screen.end(), Row(m_columns, " "));
            }
            else
                ADD_FAILURE() << "unexpected escape sequence ending in " << bytes[i];
            return i + 1;
        }

        std::size_t m_columns;
        std::size_t m_height;
        std::vector<Row> m_screen;
        std::vector<Row> m_scrolled_off;
    };

    // The state linenoiseEditStart leaves, without a terminal.
    struct EditedLine
    {
        explicit EditedLine(std::size_t columns)
        {
            state.prompt = "le > ";
            state.plen = 5;
            state.cols = columns;
            state.oldrpos = 1;
        }
        void set(const std::string &text, std::size_t cursor)
        {
            buffer = text;
            state.buf = buffer.data();
            state.len = buffer.size();
            state.pos = cursor;
        }
        std::string buffer;
        linenoiseState state{};
    };

    std::vector<std::string> texts(const LineLayout &layout)
    {
        std::vector<std::string> rows;
        for (const LineLayout::Row &row : layout.rows)
            rows.push_back(row.text);
        return rows;
    }

    using Rows = std::vector<std::string>;
}

TEST(LineDisplay, PastedLinesEachStartARow)
{
    const LineLayout layout = layout_line("le_shell > ", "show_gui\nsource try_aes.tcl", 27, 80);
    EXPECT_EQ(texts(layout), (Rows{"le_shell > show_gui", "source try_aes.tcl"}));
    EXPECT_EQ(layout.cursor_row, 1u);
    EXPECT_EQ(layout.cursor_column, 18u);
}

TEST(LineDisplay, TabsReachTheNextStopAndControlCharactersAreShown)
{
    EXPECT_EQ(texts(layout_line("", "a\tb\n\tc\x1b[2J\x7f", 0, 80)), (Rows{"a       b", "        c^[[2J^?"}));
    // A tab never passes the last column.
    EXPECT_EQ(texts(layout_line("", "123456789\tb", 0, 10)), (Rows{"123456789 ", "b"}));
}

TEST(LineDisplay, CursorPastAFullRow)
{
    // At the end of the text it goes to a row of its own.
    LineLayout layout = layout_line("", "0123456789", 10, 10);
    EXPECT_EQ(layout.cursor_row, 1u);
    EXPECT_EQ(layout.cursor_column, 0u);
    // On a newline it can't: the next row belongs to the next line.
    layout = layout_line("", "0123456789\nx", 10, 10);
    EXPECT_EQ(texts(layout), (Rows{"0123456789", "x"}));
    EXPECT_EQ(layout.cursor_row, 0u);
    EXPECT_EQ(layout.cursor_column, 9u);
}

TEST(LineDisplay, TextCutInsideACharacter)
{
    // The first of a two-byte character's bytes, ending the text.
    EXPECT_EQ(texts(layout_line("", "a\xc3", 2, 10)), (Rows{"a\xc3"}));
}

// Moves through random texts as history recall and editing do, checking
// each drawing against the terminal's own rendering of the same text.
TEST(LineDisplay, RedrawsMatchWhatTheTerminalShowsForTheText)
{
    const std::vector<std::string> pieces{"a", "b", " ", "\n", "\t", "\xc3\xa9", "\xe6\xbc\xa2", "word", "0123456789"};
    std::mt19937 random(1);
    const auto below = [&](std::size_t limit)
    { return static_cast<std::size_t>(random() % limit); };
    int compared = 0;
    for (int run = 0; run < 300; ++run)
    {
        const std::size_t columns = 6 + below(30);
        Terminal terminal(columns, 200);
        EditedLine line(columns);
        for (int step = 0; step < 10; ++step)
        {
            std::vector<std::string> chosen(below(25));
            for (std::string &piece : chosen)
                piece = pieces[below(pieces.size())];
            const std::size_t before_cursor = below(chosen.size() + 1);
            std::string text;
            std::string raw = line.state.prompt;
            std::size_t cursor = 0;
            std::size_t raw_cursor = raw.size();
            for (std::size_t i = 0; i <= chosen.size(); ++i)
            {
                if (i == before_cursor)
                {
                    cursor = text.size();
                    raw_cursor = raw.size();
                }
                if (i < chosen.size())
                {
                    text += chosen[i];
                    raw += chosen[i] == "\n" ? "\r\n" : chosen[i];
                }
            }
            // A tab at the edge stays on the last column of a real terminal,
            // where layout_line goes on to the next row.
            const bool tab_at_edge = text.find('\t') != std::string::npos && layout_line(line.state.prompt, text, text.size(), columns).rows.size() > 1 + static_cast<std::size_t>(std::ranges::count(text, '\n'));
            if (tab_at_edge)
                continue;

            ++compared;
            line.set(text, cursor);
            terminal.send(draw_line(line.state, 200, true, true));

            Terminal expected(columns, 200);
            expected.send(raw);
            ASSERT_EQ(terminal.text(), expected.text()) << "run " << run << " step " << step << ": " << text;

            Terminal at_cursor(columns, 200);
            at_cursor.send(raw.substr(0, raw_cursor));
            std::size_t row = at_cursor.row;
            std::size_t column = at_cursor.column;
            const std::string next = cursor < text.size() ? text.substr(cursor) : "";
            const bool wide_next = next.starts_with("\xe6");
            if (!next.starts_with('\n') && (at_cursor.pending_wrap || (wide_next && column + 2 > columns)))
            {
                ++row;
                column = 0;
            }
            ASSERT_EQ(terminal.row, row) << "run " << run << " step " << step << ": " << text;
            ASSERT_EQ(terminal.column, column) << "run " << run << " step " << step << ": " << text;
        }
    }
    EXPECT_GT(compared, 1000);
}

TEST(LineDisplay, TextTallerThanTheTerminal)
{
    Terminal terminal(20, 4);
    terminal.send("above\r\n");
    EditedLine line(20);
    std::string text = "0";
    for (int i = 1; i < 10; ++i)
        text += "\n" + std::to_string(i);
    line.set(text, text.size());
    terminal.send(draw_line(line.state, 4, true, true));
    EXPECT_EQ(terminal.text(), (Rows{"above", "6", "7", "8", "9"}));
    // Moving to the start and back leaves nothing behind.
    line.state.pos = 0;
    terminal.send(draw_line(line.state, 4, true, true));
    EXPECT_EQ(terminal.text(), (Rows{"above", "le > 0", "1", "2", "3"}));
    EXPECT_EQ(terminal.row, 0u);
    EXPECT_EQ(terminal.column, 5u);
    // A shorter line, recalled in its place.
    line.set("short", 5);
    terminal.send(draw_line(line.state, 4, true, true));
    EXPECT_EQ(terminal.text(), (Rows{"above", "le > short"}));
    // Finished, all of the text is there once.
    line.set(text, text.size());
    terminal.send(draw_line(line.state, 4, true, true));
    terminal.send(draw_finished_line(line.state, 4));
    EXPECT_EQ(terminal.text(), (Rows{"above", "le > 0", "1", "2", "3", "4", "5", "6", "7", "8", "9"}));
}

TEST(LineDisplay, FinishingMovesBelowTheWholeLine)
{
    Terminal terminal(20, 10);
    EditedLine line(20);
    line.set("one\ntwo\nthree", 0);
    terminal.send(draw_line(line.state, 10, true, true));
    EXPECT_EQ(terminal.row, 0u);
    terminal.send(draw_finished_line(line.state, 10));
    EXPECT_EQ(terminal.row, 2u);
    EXPECT_EQ(terminal.text(), (Rows{"le > one", "two", "three"}));
    // Nothing to do when the cursor is there already.
    EXPECT_EQ(draw_finished_line(line.state, 10), "");
}

TEST(LineDisplay, HidingThenShowing)
{
    Terminal terminal(20, 10);
    EditedLine line(20);
    line.set("one\ntwo\nthree", 5);
    terminal.send(draw_line(line.state, 10, true, true));
    terminal.send(draw_line(line.state, 10, true, false));
    EXPECT_EQ(terminal.text(), Rows{});
    EXPECT_EQ(terminal.row, 0u);
    terminal.send("queued output\r\n");
    terminal.send(draw_line(line.state, 10, false, true));
    EXPECT_EQ(terminal.text(), (Rows{"queued output", "le > one", "two", "three"}));
    EXPECT_EQ(terminal.row, 2u);
    EXPECT_EQ(terminal.column, 1u);
}
